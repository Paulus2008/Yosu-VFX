#include "AudioRecorder.h"

#include "WaveFileWriter.h"

extern "C" {
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
}

#include <QAudioDevice>
#include <QAudioSink>
#include <QIODevice>
#include <QMediaDevices>
#include <QObject>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <utility>

namespace {

std::int64_t nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void raise(std::atomic<float>& peak, float value) noexcept {
    float current = peak.load(std::memory_order_relaxed);
    while (value > current && !peak.compare_exchange_weak(current, value, std::memory_order_relaxed)) {
    }
}

// From the rate of the device to that of the file; nothing at the same rate.
class Resampler {
public:
    Resampler(int channels, int from, int to) : channels_(channels) {
        if (from != to) {
            AVChannelLayout layout;
            av_channel_layout_default(&layout, channels);
            swr_alloc_set_opts2(&context_, &layout, AV_SAMPLE_FMT_FLT, to, &layout, AV_SAMPLE_FMT_FLT, from, 0, nullptr);
            ready_ = context_ && swr_init(context_) >= 0;
        }
    }
    ~Resampler() { swr_free(&context_); }
    Resampler(const Resampler&) = delete;
    Resampler& operator=(const Resampler&) = delete;

    bool isReady() const noexcept { return ready_; }
    // `input` null: what is still inside. The result holds until the next call.
    std::pair<const float*, int> convert(const float* input, int frames) {
        if (!context_) {
            return {input, input ? frames : 0};
        }
        const int room = std::max(1, swr_get_out_samples(context_, frames));
        output_.resize(static_cast<std::size_t>(room) * static_cast<std::size_t>(channels_));
        auto* out = reinterpret_cast<std::uint8_t*>(output_.data());
        const auto* in = reinterpret_cast<const std::uint8_t*>(input);
        return {output_.data(), std::max(0, swr_convert(context_, &out, room, input ? &in : nullptr, frames))};
    }

private:
    int channels_;
    SwrContext* context_ = nullptr;
    bool ready_ = true;
    std::vector<float> output_;
};

} // namespace

struct AudioRecorder::Failure {
    std::mutex mutex; // not taken by the device while it delivers samples
    QString reason;
};

// The input on the system output, from a short ring. What the clocks of the two
// devices drift apart is skipped or filled with silence.
class AudioRecorder::Monitor final {
public:
    Monitor(int channels, int sampleRate) : ring_(static_cast<std::size_t>(sampleRate / 4 * channels)) {
        const QAudioDevice device = QMediaDevices::defaultAudioOutput();
        QAudioFormat format;
        format.setSampleRate(sampleRate);
        format.setChannelCount(2);
        format.setSampleFormat(QAudioFormat::Float);
        if (device.isNull() || !device.isFormatSupported(format)) {
            return;
        }
        thread_.setObjectName(QStringLiteral("FX input monitor"));
        context_ = new QObject;
        context_->moveToThread(&thread_);
        thread_.start(QThread::TimeCriticalPriority);
        QMetaObject::invokeMethod(context_, [&] {
            auto* source = new Source(ring_, channels, sampleRate);
            source->setParent(context_);
            auto* sink = new QAudioSink(device, format, context_);
            sink->setBufferSize(format.bytesForDuration(40000));
            sink->start(source);
        }, Qt::BlockingQueuedConnection);
    }
    ~Monitor() {
        if (context_) {
            QMetaObject::invokeMethod(context_, [this] {
                for (QAudioSink* sink : context_->findChildren<QAudioSink*>()) {
                    sink->stop();
                }
                delete context_;
            }, Qt::BlockingQueuedConnection);
            thread_.quit();
            thread_.wait();
        }
    }
    // Device thread.
    void add(const float* samples, std::size_t count) noexcept {
        if (ring_.capacity() - ring_.size() >= count) { // whole frames only
            ring_.write(samples, count);
        }
    }

private:
    class Source final : public QIODevice {
    public:
        Source(SpscRing<float>& ring, int channels, int sampleRate)
            : ring_(ring), channels_(static_cast<std::size_t>(channels)),
              most_(static_cast<std::size_t>(sampleRate / 20 * channels)) {
            open(QIODevice::ReadOnly);
        }
        bool isSequential() const override { return true; }
        qint64 bytesAvailable() const override { return std::numeric_limits<int>::max() / 2; }

    protected:
        qint64 readData(char* data, qint64 bytes) override {
            auto* out = reinterpret_cast<float*>(data);
            const auto frames = static_cast<std::size_t>(bytes) / (2 * sizeof(float));
            const std::size_t there = ring_.size();
            const std::size_t wanted = frames * channels_;
            if (there > wanted + most_) { // too late: catch up
                ring_.skip((there - wanted) / channels_ * channels_);
            }
            for (std::size_t frame = 0; frame < frames; ++frame) {
                std::array<float, 2> samples{0.0F, 0.0F};
                ring_.read(samples.data(), channels_);
                out[frame * 2] = std::clamp(samples[0], -1.0F, 1.0F);
                out[frame * 2 + 1] = channels_ == 2 ? std::clamp(samples[1], -1.0F, 1.0F) : out[frame * 2];
            }
            return static_cast<qint64>(frames * 2 * sizeof(float));
        }
        qint64 writeData(const char*, qint64) override { return -1; }

    private:
        SpscRing<float>& ring_;
        std::size_t channels_;
        std::size_t most_; // may wait: 50 ms
    };

    SpscRing<float> ring_;
    QThread thread_;
    QObject* context_ = nullptr;
};

AudioRecorder::AudioRecorder(std::unique_ptr<AudioInput> input)
    : input_(std::move(input)), failure_(std::make_shared<Failure>()) {}

AudioRecorder::~AudioRecorder() {
    disarm();
}

bool AudioRecorder::arm(const QString& device, const std::vector<int>& inputs, QString* error) {
    disarm();
    if (inputs.empty() || inputs.size() > 2) {
        *error = QObject::tr("choose one or two inputs");
        return false;
    }
    channels_ = static_cast<int>(inputs.size()); // before the first callback
    failure_ = std::make_shared<Failure>();
    AudioInput::Callbacks callbacks;
    callbacks.captured = [this](const float* samples, int frames) { captured(samples, frames); };
    callbacks.failed = [failure = failure_](const QString& reason) {
        const std::lock_guard<std::mutex> lock(failure->mutex);
        failure->reason = reason;
    };
    sampleRate_ = input_->start(device, inputs, std::move(callbacks), error);
    if (sampleRate_ <= 0) {
        channels_ = 0;
        return false;
    }
    return true;
}

void AudioRecorder::disarm() {
    end();
    if (channels_ > 0) {
        input_->stop(); // no callback after this
        channels_ = 0;
    }
    monitoring_.store(false, std::memory_order_relaxed);
    monitor_.reset();
    ring_.reset();
    takeLevels();
}

QString AudioRecorder::failure() const {
    const std::lock_guard<std::mutex> lock(failure_->mutex);
    return failure_->reason;
}

std::array<float, 2> AudioRecorder::takeLevels() noexcept {
    return {levels_[0].exchange(0.0F, std::memory_order_relaxed), levels_[1].exchange(0.0F, std::memory_order_relaxed)};
}

void AudioRecorder::setMonitoring(bool on) {
    if (on == isMonitoring() || (on && !isArmed())) {
        return;
    }
    if (on) {
        if (!monitor_) {
            monitor_ = std::make_unique<Monitor>(channels_, sampleRate_);
        }
        monitoring_.store(true, std::memory_order_release);
        return;
    }
    monitoring_.store(false, std::memory_order_seq_cst);
    while (inCallback_.load(std::memory_order_seq_cst) > 0) {
        std::this_thread::yield();
    }
    monitor_.reset();
}

void AudioRecorder::captured(const float* interleaved, int frames) noexcept {
    inCallback_.fetch_add(1, std::memory_order_seq_cst);
    const auto channels = static_cast<std::size_t>(channels_);
    const std::size_t count = static_cast<std::size_t>(frames) * channels;
    float loudest = 0.0F;
    for (std::size_t channel = 0; channel < channels; ++channel) {
        float peak = 0.0F;
        for (std::size_t index = channel; index < count; index += channels) {
            peak = std::max(peak, std::abs(interleaved[index]));
        }
        raise(levels_[channel], peak);
        if (channels == 1) {
            raise(levels_[1], peak);
        }
        loudest = std::max(loudest, peak);
    }
    if (taking_.load(std::memory_order_seq_cst)) {
        // A block can arrive late, never early: the earliest start that any of
        // the first second speaks for.
        offered_ += frames;
        if (offered_ - frames < rate_) {
            const std::int64_t started = nowNs() - offered_ * 1000000000 / std::max(1, rate_);
            if (const std::int64_t known = startedNs_.load(std::memory_order_relaxed); known == 0 || started < known) {
                startedNs_.store(started, std::memory_order_release);
            }
        }
        SpscRing<float>& ring = *ring_;
        const std::size_t room = (ring.capacity() - ring.size()) / channels;
        // The gap goes first: whoever reads the samples behind it knows of it.
        if (room < static_cast<std::size_t>(frames) || (gap_ > 0 && !gaps_.push({ringed_, gap_}))) {
            gap_ += frames;
            lost_.fetch_add(frames, std::memory_order_relaxed);
        } else {
            gap_ = 0;
            ring.write(interleaved, count);
            ringed_ += frames;
        }
        wake_.notify();
    }
    if (monitoring_.load(std::memory_order_seq_cst)) {
        howling_ = loudest >= 0.98F ? howling_ + frames : 0;
        if (howling_ > 24000) {
            monitoring_.store(false, std::memory_order_relaxed);
            howling_ = 0;
        } else {
            monitor_->add(interleaved, count);
        }
    }
    inCallback_.fetch_sub(1, std::memory_order_seq_cst);
}

bool AudioRecorder::begin(const QString& path, QString* error) {
    if (!isArmed() || isRecording()) {
        *error = isArmed() ? QObject::tr("a recording is running") : QObject::tr("no input is armed");
        return false;
    }
    if (const QString reason = failure(); !reason.isEmpty()) {
        *error = reason;
        return false;
    }
    file_ = std::make_unique<WaveFileWriter>();
    if (!file_->open(path, channels_, FileRate, error)) {
        file_.reset();
        return false;
    }
    // Nobody writes to the ring now.
    ring_ = std::make_unique<SpscRing<float>>(static_cast<std::size_t>(RingSeconds * sampleRate_ * channels_));
    peaks_.skip(peaks_.capacity());
    gaps_.skip(gaps_.capacity());
    gap_ = 0;
    ringed_ = 0;
    offered_ = 0;
    rate_ = sampleRate_;
    startedNs_.store(0, std::memory_order_relaxed);
    lost_.store(0, std::memory_order_relaxed);
    finish_.store(false, std::memory_order_relaxed);
    take_ = {path, 0, channels_, 0, {}};
    writer_ = std::thread([this] { write(rate_); });
    taking_.store(true, std::memory_order_seq_cst);
    return true;
}

std::optional<std::chrono::steady_clock::time_point> AudioRecorder::startedAt() const noexcept {
    const std::int64_t started = startedNs_.load(std::memory_order_acquire);
    return started == 0 ? std::nullopt
                        : std::optional(std::chrono::steady_clock::time_point(
                              std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(started))));
}

AudioRecorder::Take AudioRecorder::end(qint64 drop) {
    if (!isRecording()) {
        return {};
    }
    taking_.store(false, std::memory_order_seq_cst);
    while (inCallback_.load(std::memory_order_seq_cst) > 0) {
        std::this_thread::yield();
    }
    // The device is out of it: what it lost at the very end.
    while (gap_ > 0 && !gaps_.push({ringed_, gap_})) {
        std::this_thread::yield();
    }
    drop_ = drop;
    finish_.store(true, std::memory_order_release);
    wake_.notify();
    writer_.join();
    file_.reset();
    take_.lostFrames = lost_.load(std::memory_order_relaxed);
    return std::exchange(take_, {});
}

void AudioRecorder::write(int sampleRate) {
    const auto channels = static_cast<std::size_t>(take_.channels);
    constexpr int BlockFrames = 4096;
    std::vector<float> block(BlockFrames * channels);
    Resampler resampler(take_.channels, sampleRate, FileRate);
    if (!resampler.isReady()) {
        take_.error = QObject::tr("The input at %1 Hz cannot be converted.").arg(sampleRate);
    }
    Peak peak;
    int inPeak = 0;
    const auto store = [&](std::pair<const float*, int> samples) {
        if (samples.second == 0 || !take_.error.isEmpty()) {
            return; // the ring is emptied all the same
        }
        if (!file_->write(samples.first, samples.second, &take_.error)) {
            return;
        }
        for (int frame = 0; frame < samples.second; ++frame) {
            for (std::size_t channel = 0; channel < channels; ++channel) {
                const float value = samples.first[static_cast<std::size_t>(frame) * channels + channel];
                peak.low = std::min(peak.low, value);
                peak.high = std::max(peak.high, value);
            }
            if (++inPeak == PeakFrames) {
                peaks_.push(peak);
                peak = {};
                inPeak = 0;
            }
        }
    };
    const std::vector<float> silence(block.size());
    std::int64_t done = 0; // frames taken from the ring
    Gap gap;
    bool hasGap = false;
    while (true) {
        const bool last = finish_.load(std::memory_order_acquire); // before the look at the ring
        const std::size_t there = std::min(ring_->size(), block.size()) / channels * channels;
        hasGap = hasGap || gaps_.pop(&gap); // told before the samples behind it
        if (hasGap && gap.at == done) {
            for (; gap.frames > 0; gap.frames -= BlockFrames) {
                store(resampler.convert(silence.data(), static_cast<int>(std::min<std::int64_t>(gap.frames, BlockFrames))));
            }
            hasGap = false;
        } else if (there > 0) {
            const std::size_t count = hasGap ? std::min(there, static_cast<std::size_t>(gap.at - done) * channels) : there;
            ring_->read(block.data(), count);
            done += static_cast<std::int64_t>(count / channels);
            store(resampler.convert(block.data(), static_cast<int>(count / channels)));
        } else if (last) {
            break;
        } else {
            wake_.wait(100);
        }
    }
    store(resampler.convert(nullptr, 0));
    file_->dropFront(drop_);
    QString error;
    if (!file_->close(&error) && take_.error.isEmpty()) {
        take_.error = error;
    }
    take_.frames = file_->frames();
}

void AudioRecorder::takePeaks(std::vector<Peak>* peaks) {
    Peak peak;
    while (peaks_.pop(&peak)) {
        peaks->push_back(peak);
    }
}
