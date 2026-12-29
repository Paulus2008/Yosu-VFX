#include "AudioStreamWorker.h"

#include <algorithm>
#include <limits>
#include <utility>

AudioStreamWorker::AudioStreamWorker()
    : signal_(std::make_shared<WakeSignal>()), thread_([this] { run(); }) {}

AudioStreamWorker::~AudioStreamWorker() {
    stopping_.store(true, std::memory_order_release);
    signal_->notify();
    thread_.join();
}

void AudioStreamWorker::add(std::shared_ptr<AudioStream> stream) {
    if (!stream) {
        return;
    }
    stream->attachWakeSignal(signal_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (std::find(streams_.begin(), streams_.end(), stream) != streams_.end()) {
            return;
        }
        streams_.push_back(std::move(stream));
        generation_.fetch_add(1, std::memory_order_release);
    }
    signal_->notify();
}

void AudioStreamWorker::remove(const AudioStream* stream) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto removed = std::remove_if(
        streams_.begin(), streams_.end(),
        [stream](const std::shared_ptr<AudioStream>& entry) { return entry.get() == stream; });
    if (removed != streams_.end()) {
        streams_.erase(removed, streams_.end());
        generation_.fetch_add(1, std::memory_order_release);
    }
}

void AudioStreamWorker::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    streams_.clear();
    generation_.fetch_add(1, std::memory_order_release);
}

void AudioStreamWorker::wake() noexcept {
    signal_->notify();
}

void AudioStreamWorker::run() {
    std::vector<std::shared_ptr<AudioStream>> streams;
    std::uint64_t seen = std::numeric_limits<std::uint64_t>::max();
    while (!stopping_.load(std::memory_order_acquire)) {
        if (seen != generation_.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lock(mutex_);
            streams = streams_;
            seen = generation_.load(std::memory_order_relaxed);
        }
        AudioStream* urgent = nullptr;
        qint64 urgency = std::numeric_limits<qint64>::max();
        for (const std::shared_ptr<AudioStream>& stream : streams) {
            if (!stream->needsService()) {
                continue;
            }
            const qint64 ahead = stream->seekPending() ? -1 : stream->bufferedAhead();
            if (ahead < urgency) {
                urgency = ahead;
                urgent = stream.get();
            }
        }
        if (urgent) {
            urgent->service(ChunkFrames);
            continue;
        }
        signal_->wait(HeartbeatMs);
    }
}
