#include "AudioStream.h"

#include <algorithm>
#include <cstring>
#include <thread>
#include <utility>

AudioStream::AudioStream(const AudioSourceRef& source, int sampleRate, int capacityFrames,
                         AudioSourceReader::ChannelMode mode)
    : path_(source.path),
      choice_(source.stream),
      sampleRate_(std::max(1, sampleRate)),
      capacity_(std::max(1024, capacityFrames)),
      mode_(mode),
      request_(pack(0, 0)),
      consumed_(pack(0xFFFFU, 0)) {}

AudioStream::AudioStream(QString name, std::shared_ptr<const std::vector<float>> samples,
                         int sampleRate, int capacityFrames)
    : AudioStream(AudioSourceRef(std::move(name)), sampleRate, capacityFrames) {
    memory_ = samples ? std::move(samples) : std::make_shared<const std::vector<float>>();
}

AudioStream::~AudioStream() = default;

void AudioStream::seek(qint64 frame) noexcept {
    frame = std::clamp<qint64>(frame, 0, static_cast<qint64>(PositionMask));
    std::uint64_t current = request_.load(std::memory_order_relaxed);
    while (!request_.compare_exchange_weak(current, pack(epochOf(current) + 1, frame),
                                           std::memory_order_acq_rel,
                                           std::memory_order_relaxed)) {
    }
    notifyWorker();
}

qint64 AudioStream::consumerFrame(std::uint32_t epoch) const noexcept {
    const qint64 start = validStart_.load(std::memory_order_acquire);
    const std::uint64_t consumed = consumed_.load(std::memory_order_acquire);
    return epochOf(consumed) == (epoch & 0xFFFFU) ? std::max(frameOf(consumed), start) : start;
}

qint64 AudioStream::bufferedFrom(qint64 frame) const noexcept {
    const std::uint32_t requested = epochOf(request_.load(std::memory_order_acquire));
    if (dataEpoch_.load(std::memory_order_acquire) != requested) {
        return 0;
    }
    const qint64 start = validStart_.load(std::memory_order_acquire);
    const qint64 end = writeEnd_.load(std::memory_order_acquire);
    return frame >= start && frame < end ? end - frame : 0;
}

bool AudioStream::isReady(qint64 frame, qint64 minimumFrames) const noexcept {
    const std::uint32_t requested = epochOf(request_.load(std::memory_order_acquire));
    if (dataEpoch_.load(std::memory_order_acquire) != requested) {
        return false;
    }
    if (failed_.load(std::memory_order_acquire)) {
        return true;
    }
    if (bufferedFrom(frame) >= minimumFrames) {
        return true;
    }
    // Ends before `minimumFrames`: what there is, is there.
    return ended_.load(std::memory_order_acquire) &&
           frame >= validStart_.load(std::memory_order_acquire);
}

bool AudioStream::hasEnded() const noexcept {
    const std::uint32_t requested = epochOf(request_.load(std::memory_order_acquire));
    return dataEpoch_.load(std::memory_order_acquire) == requested &&
           ended_.load(std::memory_order_acquire);
}

bool AudioStream::hasFailed() const noexcept {
    return failed_.load(std::memory_order_acquire);
}

QString AudioStream::error() const {
    return failed_.load(std::memory_order_acquire) ? error_ : QString();
}

qint64 AudioStream::underrunFrames() const noexcept {
    return underrunFrames_.load(std::memory_order_relaxed);
}

int AudioStream::seekCount() const noexcept {
    return seekCount_.load(std::memory_order_relaxed);
}

void AudioStream::copyOut(qint64 from, qint64 to, float* output,
                          std::size_t width) const noexcept {
    qint64 frame = from;
    while (frame < to) {
        const qint64 slot = frame % capacity_;
        const qint64 count = std::min(to - frame, capacity_ - slot);
        std::memcpy(output + static_cast<std::size_t>(frame - from) * width,
                    ring_.get() + static_cast<std::size_t>(slot) * width,
                    static_cast<std::size_t>(count) * width * sizeof(float));
        frame += count;
    }
}

void AudioStream::copyIn(qint64 from, const float* input, int frames) noexcept {
    const auto width = static_cast<std::size_t>(openedChannels_.count);
    qint64 frame = from;
    const qint64 to = from + frames;
    while (frame < to) {
        const qint64 slot = frame % capacity_;
        const qint64 count = std::min(to - frame, capacity_ - slot);
        std::memcpy(ring_.get() + static_cast<std::size_t>(slot) * width,
                    input + static_cast<std::size_t>(frame - from) * width,
                    static_cast<std::size_t>(count) * width * sizeof(float));
        frame += count;
    }
}

int AudioStream::read(qint64 frame, int frames, float* output, SourceChannels& channels) noexcept {
    // One look at the channels for the whole call: the worker may open the
    // source meanwhile, its frames then count as not there yet.
    const SourceChannels* const opened = channels_.load(std::memory_order_acquire);
    channels = opened ? *opened : SourceChannels();
    if (frames <= 0) {
        return 0;
    }
    const auto width = static_cast<std::size_t>(channels.count);
    std::fill_n(output, static_cast<std::size_t>(frames) * width, 0.0F);
    frame = std::max<qint64>(0, frame);

    // Dekker handshake with service(): either the worker sees this read in
    // progress and waits, or this read sees the ring invalidated.
    reading_.store(true, std::memory_order_seq_cst);
    const std::uint32_t data = dataEpoch_.load(std::memory_order_seq_cst);
    const std::uint64_t request = request_.load(std::memory_order_acquire);
    const std::uint32_t requested = epochOf(request);
    int delivered = 0;
    bool jump = false;
    bool refill = false;
    if (data == requested) {
        const qint64 end = writeEnd_.load(std::memory_order_acquire);
        const bool ended = ended_.load(std::memory_order_acquire);
        // Never below the consumer position: the worker may already reuse
        // the slots of frames before it.
        if (frame < consumerFrame(requested)) {
            jump = true;
        } else if (!ended && frame > end + jumpFrames()) {
            jump = true;
        } else {
            const qint64 to = std::min(frame + frames, end);
            if (to > frame && opened) {
                copyOut(frame, to, output, width);
                delivered = static_cast<int>(to - frame);
            }
            // Below the refill mark after this step: wake the worker now
            // rather than at its next heartbeat.
            refill = !ended && end - (frame + frames) < refillBelowFrames();
            if (!ended && delivered < frames) {
                underrunFrames_.fetch_add(frames - delivered, std::memory_order_relaxed);
            }
        }
    } else {
        // The worker is carrying out the requested seek.
        const qint64 target = frameOf(request);
        if (frame < target || frame > target + jumpFrames()) {
            jump = true;
        } else {
            underrunFrames_.fetch_add(frames, std::memory_order_relaxed);
        }
    }
    reading_.store(false, std::memory_order_release);

    std::uint32_t epoch = requested;
    if (jump) {
        seek(frame);
        epoch = epochOf(request_.load(std::memory_order_acquire));
    }
    consumed_.store(pack(epoch, frame + frames), std::memory_order_release);
    if (refill) {
        notifyWorker();
    }
    return delivered;
}

void AudioStream::fail(const QString& message) {
    if (!failed_.load(std::memory_order_relaxed)) {
        error_ = message.isEmpty() ? QStringLiteral("Could not decode %1.").arg(path_) : message;
        failed_.store(true, std::memory_order_release);
    }
}

bool AudioStream::seekPending() const noexcept {
    return epochOf(request_.load(std::memory_order_acquire)) != workerEpoch_;
}

bool AudioStream::needsService() const noexcept {
    if (epochOf(request_.load(std::memory_order_acquire)) != workerEpoch_) {
        return true;
    }
    if (failed_.load(std::memory_order_relaxed) || ended_.load(std::memory_order_relaxed)) {
        return false;
    }
    return filling_ || bufferedAhead() < refillBelowFrames();
}

qint64 AudioStream::bufferedAhead() const noexcept {
    const std::uint32_t data = dataEpoch_.load(std::memory_order_acquire);
    if (data == NoEpoch) {
        return 0;
    }
    return std::max<qint64>(0, writeEnd_.load(std::memory_order_acquire) - consumerFrame(data));
}

bool AudioStream::service(int maximumFrames) {
    const std::uint64_t request = request_.load(std::memory_order_acquire);
    const std::uint32_t requested = epochOf(request);
    bool worked = false;
    if (requested != workerEpoch_) {
        // Invalidate the ring, then wait for a read() that started before.
        dataEpoch_.store(NoEpoch, std::memory_order_seq_cst);
        while (reading_.load(std::memory_order_seq_cst)) {
            std::this_thread::yield();
        }
        const qint64 target = frameOf(request);
        if (!failed_.load(std::memory_order_relaxed)) {
            const bool ok = openSource() &&
                            seekSource(target);
            if (!ok) {
                fail(sourceError());
            }
        }
        validStart_.store(target, std::memory_order_relaxed);
        writeEnd_.store(target, std::memory_order_relaxed);
        ended_.store(failed_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        workerEpoch_ = requested;
        filling_ = true;
        seekCount_.fetch_add(1, std::memory_order_relaxed);
        dataEpoch_.store(requested, std::memory_order_release);
        worked = true;
    }
    if (failed_.load(std::memory_order_relaxed) || ended_.load(std::memory_order_relaxed)) {
        return worked;
    }

    const qint64 consumer = consumerFrame(workerEpoch_);
    qint64 end = writeEnd_.load(std::memory_order_relaxed);
    if (consumer > end) {
        // Underrun: the consumer has passed what was buffered. Continue
        // where it is now (it heard silence for the frames in between).
        seekSource(consumer);
        validStart_.store(consumer, std::memory_order_release);
        writeEnd_.store(consumer, std::memory_order_release);
        end = consumer;
        worked = true;
    }
    if (!filling_ && end - consumer >= refillBelowFrames()) {
        return worked;
    }
    filling_ = true;
    const qint64 room = consumer + capacity_ - end;
    if (room <= 0) {
        filling_ = false;
        return worked;
    }
    const int count = static_cast<int>(std::min<qint64>(room, std::max(1, maximumFrames)));
    scratch_.resize(static_cast<std::size_t>(count) * static_cast<std::size_t>(openedChannels_.count));
    const int produced = readSource(scratch_.data(), count);
    if (produced > 0) {
        // The oldest frames are overwritten: they are no longer buffered.
        validStart_.store(std::max(validStart_.load(std::memory_order_relaxed),
                                   end + produced - capacity_),
                          std::memory_order_release);
        copyIn(end, scratch_.data(), produced);
        writeEnd_.store(end + produced, std::memory_order_release);
    }
    if (produced < count) {
        if (!sourceError().isEmpty()) {
            fail(sourceError());
        }
        ended_.store(true, std::memory_order_release);
    }
    if (end + produced - consumer >= capacity_) {
        filling_ = false;
    }
    return true;
}

void AudioStream::attachWakeSignal(std::shared_ptr<WakeSignal> signal) {
    if (!signal || wake_.load(std::memory_order_acquire) != nullptr) {
        return;
    }
    wakeOwner_ = std::move(signal);
    wake_.store(wakeOwner_.get(), std::memory_order_release);
}

bool AudioStream::covers(qint64 frame) const noexcept {
    const std::uint64_t request = request_.load(std::memory_order_acquire);
    const std::uint32_t requested = epochOf(request);
    if (dataEpoch_.load(std::memory_order_acquire) != requested) {
        return frameOf(request) == frame; // that seek is under way
    }
    const qint64 end = writeEnd_.load(std::memory_order_acquire);
    return frame >= consumerFrame(requested) &&
           (frame <= end || ended_.load(std::memory_order_acquire));
}

bool AudioStream::openSource() {
    if (!memory_ && !reader_.isOpen() && !reader_.open({path_, choice_}, sampleRate_, mode_)) {
        return false;
    }
    if (!ring_) {
        openedChannels_ = memory_ ? SourceChannels() : reader_.channels();
        ring_ = std::make_unique<float[]>(static_cast<std::size_t>(capacity_) *
                                          static_cast<std::size_t>(openedChannels_.count));
        channels_.store(&openedChannels_, std::memory_order_release);
    }
    return true;
}

bool AudioStream::seekSource(qint64 frame) {
    if (memory_) {
        memoryPosition_ = std::max<qint64>(0, frame);
        return true;
    }
    return reader_.seek(frame);
}

int AudioStream::readSource(float* output, int frames) {
    if (!memory_) {
        return reader_.read(output, frames);
    }
    const qint64 total = static_cast<qint64>(memory_->size() / 2); // stereo
    const int count = static_cast<int>(
        std::clamp<qint64>(total - memoryPosition_, 0, frames));
    std::memcpy(output, memory_->data() + memoryPosition_ * 2,
                static_cast<std::size_t>(count) * 2 * sizeof(float));
    memoryPosition_ += count;
    return count;
}

QString AudioStream::sourceError() const {
    return memory_ ? QString() : reader_.error();
}
