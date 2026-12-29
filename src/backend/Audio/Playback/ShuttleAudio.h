#pragma once

#include "GrainStretcher.h"
#include "backend/Audio/Mix/AudioMixdown.h"
#include "backend/Audio/Spatial/BinauralRenderer.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

// The mix of the timeline at any speed but 1: J-K-L shuttle and scrubbing.
//
// A worker thread renders the mix (OfflineMix, as the listener hears it) in
// chunks around the playhead, with the peaks of its speakers, and hands them to
// the audio thread; that one plays them through a GrainStretcher. Chunks travel through two lock-free
// single-producer queues (new ones over, used ones back), so the audio thread
// neither waits, allocates nor frees. At most SlotCount chunks exist, about
// 4 MB. A place whose chunk is not there yet is silent; after a change of the
// mix the chunk of the old one sounds until the new one is there, so dragging a
// track is heard without gaps.
class ShuttleAudio final {
public:
    // Speeds that sound; anything faster or slower is silent.
    static constexpr double MinimumSpeed = 0.25;
    static constexpr double MaximumSpeed = 4.0;
    // How long a place sounds after scrub().
    static constexpr int ScrubHoldMs = 120;

    ShuttleAudio();
    ~ShuttleAudio();
    ShuttleAudio(const ShuttleAudio&) = delete;
    ShuttleAudio& operator=(const ShuttleAudio&) = delete;

    // --- Control (one thread) ---
    // How the bus is heard: with `ears` (of the plan's layout and rate) on
    // headphones, else as its stereo downmix; without the speakers of `silent`
    // (AudioMixer::setSilentSpeakers).
    struct Listening {
        std::shared_ptr<const BinauralFilters> ears;
        std::uint32_t silent = 0;
    };
    // What is mixed from now on. While the audio thread runs only with the
    // sample rate it had.
    void setPlan(AudioMixPlan plan, Listening listening);
    void setPlan(AudioMixPlan plan) { setPlan(std::move(plan), Listening()); }
    // Travels from `timelineSample` at `speed`. While no audio runs.
    void start(qint64 timelineSample, double speed);
    // The place to hear; each call lets it sound for ScrubHoldMs.
    void scrub(qint64 timelineSample);
    // The worker rests until the next start() or scrub().
    void stop();

    // --- Audio thread ---
    void render(float* stereo, int frames) noexcept;
    // Of the speakers of the project layout, for what render() played since the
    // last call.
    std::array<float, MaxSpeakers> takePeaks() noexcept { return std::exchange(peaks_, {}); }

    // Diagnostics: grains that were silent because their chunk was missing.
    int missedGrains() const noexcept { return missed_.load(std::memory_order_relaxed); }

private:
    static constexpr int ChunkFrames = 16384;
    static constexpr std::size_t SlotCount = 32;
    static constexpr int ChunksAhead = 14;
    static constexpr int ChunksBehind = 2;
    static constexpr int PeakFrames = 1024; // one set of peaks for so many samples

    using Peaks = std::array<float, MaxSpeakers>;

    struct Chunk {
        qint64 index = -1;
        unsigned plan = 0;
        std::array<float, static_cast<std::size_t>(ChunkFrames) * 2> samples{};
        std::array<Peaks, ChunkFrames / PeakFrames> peaks{};
    };

    // One producer, one consumer; holds every chunk there is.
    class ChunkQueue {
    public:
        bool push(Chunk* chunk) noexcept {
            const std::size_t end = end_.load(std::memory_order_relaxed);
            if (end - begin_.load(std::memory_order_acquire) == entries_.size()) {
                return false;
            }
            entries_[end % entries_.size()] = chunk;
            end_.store(end + 1, std::memory_order_release);
            return true;
        }
        Chunk* pop() noexcept {
            const std::size_t begin = begin_.load(std::memory_order_relaxed);
            if (begin == end_.load(std::memory_order_acquire)) {
                return nullptr;
            }
            Chunk* chunk = entries_[begin % entries_.size()];
            begin_.store(begin + 1, std::memory_order_release);
            return chunk;
        }

    private:
        std::array<Chunk*, SlotCount * 2> entries_{};
        std::atomic<std::size_t> begin_{0};
        std::atomic<std::size_t> end_{0};
    };

    // Audio thread: the chunks it holds, by index modulo SlotCount.
    class Table final : public StereoSource {
    public:
        explicit Table(ShuttleAudio& owner) : owner_(owner) {}
        void collect() noexcept;
        bool read(qint64 firstSample, int frames, float* output) noexcept override;
        // Raises `peaks` by those of the samples it has.
        void raise(qint64 firstSample, int frames, Peaks& peaks) const noexcept;

    private:
        ShuttleAudio& owner_;
        std::array<Chunk*, SlotCount> slots_{};
    };

    class Renderer;
    void work();
    void wake(); // the worker; what it rendered for a plan before this one is not played any more
    // The nearest missing chunk around the playhead, or -1.
    qint64 nextChunk() const;

    // Control -> worker.
    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<AudioMixPlan> newPlan_;
    Listening newListening_; // with newPlan_
    bool active_ = false;
    bool stopping_ = false;

    // Shared, lock-free.
    std::atomic<unsigned> planSerial_{0};
    std::atomic<unsigned> firstPlan_{0}; // the oldest that may still sound
    std::atomic<qint64> playhead_{0};
    std::atomic<double> speed_{1.0}; // 0 = scrubbing
    std::atomic<qint64> scrubSample_{0};
    std::atomic<unsigned> scrubSerial_{0};
    std::atomic<int> missed_{0};
    ChunkQueue filled_; // worker -> audio thread
    ChunkQueue used_;   // audio thread -> worker

    // Worker: every chunk, the free ones, and the indices handed over.
    std::vector<std::unique_ptr<Chunk>> chunks_;
    std::vector<Chunk*> free_;
    std::vector<qint64> handedOver_;

    // Audio thread (written by start() and setPlan() while none runs).
    Table table_{*this};
    GrainStretcher stretcher_;
    std::vector<float> grain_;
    int grainRead_ = 0; // frames of grain_ already played
    double position_ = 0.0;
    int holdFrames_ = 0;
    Peaks peaks_{};
    unsigned heardScrub_ = 0;
    int sampleRate_ = 0;

    std::thread thread_;
};
