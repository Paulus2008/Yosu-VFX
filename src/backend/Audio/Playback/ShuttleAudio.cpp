#include "ShuttleAudio.h"

#include "backend/Audio/Stream/OfflineMix.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace {

// The worker follows the playhead this often while something plays.
constexpr std::chrono::milliseconds FollowInterval(5);

qint64 chunkOf(qint64 sample, int chunkFrames) {
    return sample >= 0 ? sample / chunkFrames : -1;
}

} // namespace

// Worker: the mix of one plan as it is heard, in any order of chunks.
class ShuttleAudio::Renderer {
public:
    // The limiter works on the bus, as it does in playback.
    Renderer(AudioMixPlan plan, Listening listening)
        : listening_(std::move(listening)), layout_(plan.layout), mix_(std::move(plan), layout_) {
        const auto size = static_cast<std::size_t>(speakerCount(layout_)) * OfflineMix::BlockFrames;
        interleaved_.resize(size);
        planar_.resize(size);
        project_.resize(size);
    }

    // Sources that cannot be read are silent here; playback reports them.
    void render(qint64 first, Chunk& chunk) {
        qint64 start = first;
        if (listening_.ears) {
            // The renderer is a block late: mixed that far ahead, a place sounds where it is.
            start += BinauralFilters::BlockFrames;
            if (start != next_) {
                // Not the chunk after the last one: what still rings from before it first.
                binaural_.reset();
                std::array<float, static_cast<std::size_t>(OfflineMix::BlockFrames) * 2> before;
                Peaks ignored;
                for (int blocks = PrerollBlocks; blocks > 0; --blocks) {
                    const qint64 at = start - static_cast<qint64>(blocks) * OfflineMix::BlockFrames;
                    if (at >= 0) {
                        block(at, OfflineMix::BlockFrames, before.data(), ignored);
                    }
                }
                if (first == 0) { // the samples before the start of a block line
                    block(0, BinauralFilters::BlockFrames, before.data(), ignored);
                }
            }
        }
        static_assert(PeakFrames == OfflineMix::BlockFrames);
        for (std::size_t index = 0; index < chunk.peaks.size(); ++index) {
            const auto done = static_cast<std::ptrdiff_t>(index) * OfflineMix::BlockFrames;
            block(start + done, OfflineMix::BlockFrames, chunk.samples.data() + done * 2, chunk.peaks[index]);
        }
        next_ = start + ChunkFrames;
    }

private:
    static constexpr int PrerollBlocks = BinauralFilters::MaximumFrames / OfflineMix::BlockFrames;

    void block(qint64 first, int frames, float* stereo, Peaks& peaks) {
        mix_.render(first, frames, interleaved_.data());
        const AudioBusView bus{planar_.data(), speakerCount(layout_), OfflineMix::BlockFrames};
        for (int channel = 0; channel < bus.channels; ++channel) {
            float* const samples = bus.channel(channel);
            for (int frame = 0; frame < frames; ++frame) {
                samples[frame] = interleaved_[static_cast<std::size_t>(frame * bus.channels + channel)];
            }
        }
        // As in AudioMixer::render(): the meters show the project, whose L and R
        // are the two ears in a virtual room, and go on for silent speakers.
        const bool virtualRoom = layout_ == SpeakerLayout::Headphones;
        AudioBusView metered = bus;
        if (virtualRoom) {
            metered.data = project_.data();
            std::copy(planar_.begin(), planar_.end(), project_.begin());
            foldToStereo(metered, layout_, frames);
        }
        peaks = {};
        for (int channel = 0; channel < metered.channels; ++channel) {
            const float* const samples = metered.channel(channel);
            for (int frame = 0; frame < frames; ++frame) {
                peaks[static_cast<std::size_t>(channel)] = std::max(peaks[static_cast<std::size_t>(channel)], std::abs(samples[frame]));
            }
        }
        const auto isSilent = [this](int channel) { return (listening_.silent >> channel & 1U) != 0; };
        for (int channel = 0; channel < bus.channels && !virtualRoom; ++channel) {
            if (isSilent(channel)) {
                std::fill_n(bus.channel(channel), frames, 0.0F);
            }
        }
        if (listening_.ears) {
            binaural_.process(*listening_.ears, bus, frames, stereo);
        } else {
            writeInterleaved(bus, layout_, frames, SpeakerLayout::Stereo, stereo);
        }
        for (int side = 0; side < 2 && virtualRoom; ++side) {
            for (int frame = 0; frame < frames && isSilent(side); ++frame) {
                stereo[frame * 2 + side] = 0.0F;
            }
        }
    }

    Listening listening_;
    SpeakerLayout layout_;
    OfflineMix mix_;
    BinauralRenderer binaural_;
    std::vector<float> interleaved_;
    std::vector<float> planar_;
    std::vector<float> project_;
    qint64 next_ = -1;
};

ShuttleAudio::ShuttleAudio() {
    chunks_.reserve(SlotCount);
    free_.reserve(SlotCount);
    handedOver_.reserve(SlotCount);
    thread_ = std::thread([this] { work(); });
}

ShuttleAudio::~ShuttleAudio() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    thread_.join();
}

void ShuttleAudio::setPlan(AudioMixPlan plan, Listening listening) {
    const bool otherRate = plan.sampleRate != sampleRate_;
    if (otherRate) {
        sampleRate_ = plan.sampleRate;
        stretcher_.configure(sampleRate_);
        grain_.assign(static_cast<std::size_t>(stretcher_.hop()) * 2, 0.0F);
        grainRead_ = stretcher_.hop();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        newPlan_ = std::move(plan);
        newListening_ = std::move(listening);
        const unsigned serial = planSerial_.fetch_add(1, std::memory_order_release) + 1;
        if (otherRate) {
            firstPlan_.store(serial, std::memory_order_release); // the old chunks count other samples
        }
    }
    wake_.notify_one();
}

void ShuttleAudio::start(qint64 timelineSample, double speed) {
    position_ = static_cast<double>(timelineSample);
    stretcher_.reset();
    grainRead_ = stretcher_.hop();
    playhead_.store(timelineSample, std::memory_order_relaxed);
    speed_.store(speed, std::memory_order_relaxed);
    wake();
}

void ShuttleAudio::wake() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!active_) { // what is left from last time may be of quite another timeline
            firstPlan_.store(planSerial_.load(std::memory_order_relaxed), std::memory_order_release);
        }
        active_ = true;
    }
    wake_.notify_one();
}

void ShuttleAudio::scrub(qint64 timelineSample) {
    speed_.store(0.0, std::memory_order_relaxed);
    playhead_.store(timelineSample, std::memory_order_relaxed);
    scrubSample_.store(timelineSample, std::memory_order_relaxed);
    scrubSerial_.fetch_add(1, std::memory_order_release);
    wake();
}

void ShuttleAudio::stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    active_ = false;
}

void ShuttleAudio::render(float* stereo, int frames) noexcept {
    const int hop = stretcher_.hop();
    if (hop <= 0) {
        std::fill_n(stereo, static_cast<std::size_t>(frames) * 2, 0.0F);
        return;
    }
    const double speed = speed_.load(std::memory_order_relaxed);
    const unsigned scrubbed = scrubSerial_.load(std::memory_order_acquire);
    if (scrubbed != heardScrub_) {
        heardScrub_ = scrubbed;
        holdFrames_ = sampleRate_ * ScrubHoldMs / 1000;
    }
    for (int done = 0; done < frames;) {
        if (grainRead_ == hop) {
            table_.collect();
            const bool scrubbing = speed == 0.0;
            if (scrubbing) {
                position_ = static_cast<double>(scrubSample_.load(std::memory_order_relaxed));
            }
            const double magnitude = std::abs(speed);
            const bool sounding = scrubbing ? holdFrames_ > 0
                                            : magnitude >= MinimumSpeed && magnitude <= MaximumSpeed;
            const bool sounds = sounding && position_ >= 0.0;
            stretcher_.process(table_, std::llround(position_), sounds, grain_.data());
            if (sounds) {
                table_.raise(std::llround(position_), hop, peaks_);
            }
            position_ += speed * hop;
            holdFrames_ = std::max(0, holdFrames_ - hop);
            if (!scrubbing) {
                playhead_.store(std::max<qint64>(0, std::llround(position_)), std::memory_order_relaxed);
            }
            grainRead_ = 0;
        }
        const int count = std::min(frames - done, hop - grainRead_);
        std::copy_n(grain_.data() + static_cast<std::ptrdiff_t>(grainRead_) * 2, static_cast<std::size_t>(count) * 2,
                    stereo + static_cast<std::ptrdiff_t>(done) * 2);
        grainRead_ += count;
        done += count;
    }
}

void ShuttleAudio::Table::collect() noexcept {
    while (Chunk* chunk = owner_.filled_.pop()) {
        Chunk*& slot = slots_[static_cast<std::size_t>(chunk->index) % SlotCount];
        if (slot) {
            owner_.used_.push(slot);
        }
        slot = chunk;
    }
    // What the playhead has left goes back. A chunk of an older plan stays until
    // the one that replaces it has come.
    const qint64 centre = owner_.playhead_.load(std::memory_order_relaxed) / ChunkFrames;
    const unsigned first = owner_.firstPlan_.load(std::memory_order_acquire);
    for (Chunk*& slot : slots_) {
        if (slot && (slot->plan < first || std::abs(slot->index - centre) > ChunksAhead + 1)) {
            owner_.used_.push(slot);
            slot = nullptr;
        }
    }
}

bool ShuttleAudio::Table::read(qint64 firstSample, int frames, float* output) noexcept {
    for (int done = 0; done < frames;) {
        const qint64 sample = firstSample + done;
        if (sample < 0) { // before the timeline
            const int count = static_cast<int>(std::min<qint64>(frames - done, -sample));
            std::fill_n(output + static_cast<std::ptrdiff_t>(done) * 2, static_cast<std::size_t>(count) * 2, 0.0F);
            done += count;
            continue;
        }
        const qint64 index = sample / ChunkFrames;
        const int offset = static_cast<int>(sample % ChunkFrames);
        const Chunk* chunk = slots_[static_cast<std::size_t>(index) % SlotCount];
        if (!chunk || chunk->index != index) {
            owner_.missed_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const int count = std::min(frames - done, ChunkFrames - offset);
        std::copy_n(chunk->samples.data() + static_cast<std::ptrdiff_t>(offset) * 2,
                    static_cast<std::size_t>(count) * 2, output + static_cast<std::ptrdiff_t>(done) * 2);
        done += count;
    }
    return true;
}

void ShuttleAudio::Table::raise(qint64 firstSample, int frames, Peaks& peaks) const noexcept {
    const qint64 last = (firstSample + frames - 1) / PeakFrames;
    for (qint64 block = std::max<qint64>(0, firstSample) / PeakFrames; block <= last; ++block) {
        const qint64 index = block * PeakFrames / ChunkFrames;
        const Chunk* const chunk = slots_[static_cast<std::size_t>(index) % SlotCount];
        if (chunk && chunk->index == index) {
            const Peaks& heard = chunk->peaks[static_cast<std::size_t>(block % (ChunkFrames / PeakFrames))];
            std::transform(peaks.begin(), peaks.end(), heard.begin(), peaks.begin(), [](float a, float b) { return std::max(a, b); });
        }
    }
}

qint64 ShuttleAudio::nextChunk() const {
    const qint64 centre = chunkOf(playhead_.load(std::memory_order_relaxed), ChunkFrames);
    const double speed = speed_.load(std::memory_order_relaxed);
    const int step = speed < 0.0 ? -1 : 1;
    // Scrubbing goes either way: the same reach on both sides.
    const int ahead = speed == 0.0 ? ChunksBehind : ChunksAhead;
    const auto missing = [this](qint64 index) {
        return index >= 0 && std::find(handedOver_.begin(), handedOver_.end(), index) == handedOver_.end();
    };
    for (int distance = 0; distance <= ahead; ++distance) {
        if (missing(centre + static_cast<qint64>(distance) * step)) {
            return centre + static_cast<qint64>(distance) * step;
        }
        if (distance <= ChunksBehind && missing(centre - static_cast<qint64>(distance) * step)) {
            return centre - static_cast<qint64>(distance) * step;
        }
    }
    return -1;
}

void ShuttleAudio::work() {
    std::unique_ptr<Renderer> mix;
    unsigned serial = 0;
    bool worked = false; // in the last round
    for (;;) {
        std::optional<AudioMixPlan> plan;
        Listening listening;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (!active_ && !stopping_) {
                wake_.wait(lock, [this] { return active_ || stopping_; });
            } else if (!worked && !newPlan_ && !stopping_) {
                wake_.wait_for(lock, FollowInterval);
            }
            if (stopping_) {
                return;
            }
            plan.swap(newPlan_);
            if (plan) {
                listening = std::exchange(newListening_, {});
            }
            serial = planSerial_.load(std::memory_order_acquire);
        }
        worked = false;
        if (plan) {
            mix = std::make_unique<Renderer>(std::move(*plan), std::move(listening));
            handedOver_.clear();
        }
        while (Chunk* chunk = used_.pop()) {
            if (chunk->plan == serial) {
                handedOver_.erase(std::remove(handedOver_.begin(), handedOver_.end(), chunk->index),
                                  handedOver_.end());
            }
            free_.push_back(chunk);
        }
        const qint64 index = mix ? nextChunk() : -1;
        if (index < 0) {
            continue;
        }
        if (free_.empty()) {
            if (chunks_.size() == SlotCount) {
                continue; // the audio thread returns some as it moves on
            }
            chunks_.push_back(std::make_unique<Chunk>());
            free_.push_back(chunks_.back().get());
        }
        Chunk* chunk = free_.back();
        chunk->index = index;
        chunk->plan = serial;
        mix->render(index * ChunkFrames, *chunk);
        if (filled_.push(chunk)) {
            free_.pop_back();
            handedOver_.push_back(index);
            worked = true;
        }
    }
}
