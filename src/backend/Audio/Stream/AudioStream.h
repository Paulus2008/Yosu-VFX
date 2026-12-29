#pragma once

#include "backend/Audio/Decode/AudioSourceReader.h"
#include "backend/Concurrency/WakeSignal.h"

#include <QString>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

// Streamed audio of one source for one consumer (a clip on the timeline):
// a decode worker (AudioStreamWorker) keeps a bounded ring of decoded frames
// ahead of the consumer, the consumer (the audio thread) takes the frames of
// its current output step. Memory stays at the ring size however long the
// source is.
//
// The ring is addressed by source frame (the media timeline of
// AudioSourceReader, at the stream's fixed rate), not as a FIFO: the
// consumer asks for [frame, frame + frames). What is not buffered yet comes
// out as silence and the consumer moves on, so an underrun never shifts the
// source against the timeline; the worker skips what the consumer has
// passed. A request behind the buffer, or further ahead than JumpFrames,
// is a jump (playhead move, scrub, cut) and seeks the stream there.
//
// Seeking: seek() (any thread) or a jump publishes a new request epoch. The
// worker invalidates the ring, waits until no read() is in progress (a read
// takes microseconds), seeks the reader with pre-roll and fills from the
// target. read() delivers only frames of the epoch that was last requested.
//
// Threads: read() is for one consumer thread; it is lock-free, does no I/O
// and no allocation. service() is for one worker thread. seek(),
// bufferedFrom() and the status queries may be called from any thread.
class AudioStream final {
public:
    // `capacityFrames`: ring size (e.g. 2 s at `sampleRate`). The ring has
    // the channels of the source as `mode` delivers them; the worker sizes
    // it when it opens the file, so no other thread waits for the disk.
    AudioStream(const AudioSourceRef& source, int sampleRate, int capacityFrames,
                AudioSourceReader::ChannelMode mode = AudioSourceReader::ChannelMode::Stereo);
    // A source held in memory (interleaved stereo at `sampleRate`, frame 0
    // first) instead of a file: tests, generated audio.
    AudioStream(QString name, std::shared_ptr<const std::vector<float>> samples, int sampleRate,
                int capacityFrames);
    ~AudioStream();
    AudioStream(const AudioStream&) = delete;
    AudioStream& operator=(const AudioStream&) = delete;

    const QString& path() const noexcept { return path_; }
    int sampleRate() const noexcept { return sampleRate_; }
    int capacityFrames() const noexcept { return capacity_; }
    AudioSourceReader::ChannelMode channelMode() const noexcept { return mode_; }
    // Channels of the source: stereo until the worker has opened it, then
    // fixed. Any thread.
    SourceChannels channels() const noexcept {
        const SourceChannels* opened = channels_.load(std::memory_order_acquire);
        return opened ? *opened : SourceChannels();
    }
    // How far ahead of the buffer a request may be before it counts as a
    // jump (seek) rather than an underrun to catch up on by decoding.
    qint64 jumpFrames() const noexcept { return sampleRate_ / 2; }
    // The worker refills once fewer frames than this are buffered ahead of
    // the consumer, and then fills the ring completely.
    qint64 refillBelowFrames() const noexcept { return capacity_ / 2; }

    // Signal that wakes the worker serving this stream: notified on a seek,
    // a jump and when the consumer drains the ring below the refill mark.
    // Set by AudioStreamWorker::add(), before the stream is handed to the
    // consumer; the first one stays.
    void attachWakeSignal(std::shared_ptr<WakeSignal> signal);

    // --- any thread ------------------------------------------------------
    // Deliver from `frame` (>= 0) on; the buffered frames are dropped.
    void seek(qint64 frame) noexcept;
    // Frames buffered contiguously from `frame` on for the current request
    // (0 while a seek is being carried out or `frame` is not buffered).
    qint64 bufferedFrom(qint64 frame) const noexcept;
    // Ready to play from `frame`: `minimumFrames` buffered, or the source
    // ends (or failed) before that.
    bool isReady(qint64 frame, qint64 minimumFrames) const noexcept;
    // The next read() from `frame` on is served from the current buffer (or
    // the seek pending for exactly `frame`): no seek is needed to get there.
    // False when the consumer has passed `frame` or the buffer lies elsewhere.
    bool covers(qint64 frame) const noexcept;
    // The source has no more frames after the buffered ones.
    bool hasEnded() const noexcept;
    // The source could not be opened or decoded; read() gives silence.
    bool hasFailed() const noexcept;
    QString error() const;
    // Frames the consumer asked for while the source had them but they were
    // not decoded yet (they came out as silence).
    qint64 underrunFrames() const noexcept;
    // Seeks carried out by the worker.
    int seekCount() const noexcept;

    // --- consumer thread ---------------------------------------------------
    // Writes [frame, frame + frames) into `output` (overwritten), interleaved
    // in `channels` (set by the call; room for MaxSourceChannels is always enough).
    // The source frames come first and contiguously: the first n frames,
    // n being the return value; the rest is silence.
    int read(qint64 frame, int frames, float* output, SourceChannels& channels) noexcept;

    // --- worker thread -----------------------------------------------------
    // Carries out a pending seek, then decodes up to `maximumFrames` into
    // the free part of the ring. Returns true if it did any work.
    bool service(int maximumFrames);
    // Scheduling hint for the worker: a seek is pending, or the ring is
    // below its refill mark (or filling up to full after it).
    bool needsService() const noexcept;
    // A seek has been requested that service() has not carried out yet.
    bool seekPending() const noexcept;
    // Frames buffered ahead of the consumer (smaller = more urgent).
    qint64 bufferedAhead() const noexcept;

private:
    static constexpr std::uint64_t PositionMask = (std::uint64_t{1} << 48) - 1;
    static constexpr std::uint32_t NoEpoch = 0xFFFFFFFFU;

    static std::uint64_t pack(std::uint32_t epoch, qint64 frame) noexcept {
        return (static_cast<std::uint64_t>(epoch & 0xFFFFU) << 48) |
               (static_cast<std::uint64_t>(frame) & PositionMask);
    }
    static std::uint32_t epochOf(std::uint64_t packed) noexcept {
        return static_cast<std::uint32_t>(packed >> 48);
    }
    static qint64 frameOf(std::uint64_t packed) noexcept {
        return static_cast<qint64>(packed & PositionMask);
    }
    // Consumer position of the current epoch (its start when the consumer
    // has not read in it yet).
    qint64 consumerFrame(std::uint32_t epoch) const noexcept;
    void copyOut(qint64 from, qint64 to, float* output, std::size_t width) const noexcept;
    void copyIn(qint64 from, const float* input, int frames) noexcept;
    void fail(const QString& message);

    const QString path_;
    const int choice_; // AudioSourceRef::stream
    const int sampleRate_;
    const int capacity_;
    const AudioSourceReader::ChannelMode mode_;
    // capacity_ frames of channels_; slot of frame f is f % capacity_. Made
    // by the worker before channels_ is published (once), so whoever sees
    // the channels sees the ring.
    std::unique_ptr<float[]> ring_;
    std::atomic<const SourceChannels*> channels_{nullptr};

    // Requested epoch and target frame (16 + 48 bits).
    std::atomic<std::uint64_t> request_;
    // Epoch the ring holds frames of, NoEpoch while the worker resets it.
    std::atomic<std::uint32_t> dataEpoch_{NoEpoch};
    // Buffered frames: [validStart_, writeEnd_) of dataEpoch_.
    std::atomic<qint64> validStart_{0};
    std::atomic<qint64> writeEnd_{0};
    std::atomic<bool> ended_{false};
    // Consumer progress: epoch and one past the last frame asked for.
    std::atomic<std::uint64_t> consumed_;
    // A read() is in progress (the worker waits before reusing the ring).
    std::atomic<bool> reading_{false};
    std::atomic<bool> failed_{false};
    std::atomic<qint64> underrunFrames_{0};
    std::atomic<int> seekCount_{0};
    // Set once (attachWakeSignal); the shared owner keeps it alive.
    std::shared_ptr<WakeSignal> wakeOwner_;
    std::atomic<WakeSignal*> wake_{nullptr};
    void notifyWorker() const noexcept {
        if (WakeSignal* wake = wake_.load(std::memory_order_acquire)) {
            wake->notify();
        }
    }

    // Worker thread only.
    AudioSourceReader reader_;
    // Memory source instead of the reader (null: the file at path_).
    std::shared_ptr<const std::vector<float>> memory_;
    SourceChannels openedChannels_; // what channels_ points to
    qint64 memoryPosition_ = 0;
    bool openSource();
    bool seekSource(qint64 frame);
    int readSource(float* output, int frames);
    QString sourceError() const;
    std::uint32_t workerEpoch_ = NoEpoch;
    bool filling_ = true;
    std::vector<float> scratch_;
    // Guarded by the worker writing it before failed_ is set (release).
    QString error_;

    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::atomic<qint64>::is_always_lock_free);
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
};
