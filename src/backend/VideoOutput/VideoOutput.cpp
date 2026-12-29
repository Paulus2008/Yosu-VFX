#include "VideoOutput.h"

#include "VulkanOutputPacker.h"

#include <chrono>

namespace {

// Samples up to the start of frame `frame`: 29.97 frames a second get 1601 or 1602.
std::int64_t samplesBefore(std::int64_t frame, const FrameRate& rate) {
    return frame * rate.den / rate.num * VideoOutputDevice::SampleRate + frame * rate.den % rate.num * VideoOutputDevice::SampleRate / rate.num;
}

} // namespace

void VideoOutput::Inbox::put(std::shared_ptr<const GpuVideoFrame> frame, const OutputTimecode& timecode) {
    {
        const std::lock_guard<std::mutex> lock(mutex);
        std::swap(shown.frame, frame);
        shown.timecode = timecode;
        ++shown.serial;
    }
    wake.notify();
}

VideoOutput::VideoOutput(std::shared_ptr<VulkanFrameUploader> uploader, std::shared_ptr<AudioTap> sound)
    : uploader_(std::move(uploader)), sound_(std::move(sound)) {}

VideoOutput::~VideoOutput() { stop(); }

bool VideoOutput::start(std::shared_ptr<VideoOutputDevice> device, const OutputFormat& format, int channels, FailureHandler failed, QString* error) {
    stop();
    if (!uploader_) {
        *error = QStringLiteral("The video output needs a Vulkan device.");
        return false;
    }
    if (!format.rate.isValid() || format.size.isEmpty() || format.size.width() % 2 != 0) {
        *error = QStringLiteral("Not a video format: %1").arg(format.label());
        return false;
    }
    format_ = format;
    channels_ = channels;
    failed_ = std::move(failed);
    // Black, until something is shown. Before the device: it asks at once.
    VulkanOutputPacker first(uploader_->context());
    current_ = newest_ = first.pack(nullptr, nullptr, format_, {}, error);
    if (!current_) {
        return false;
    }
    frame_ = 0;
    sounding_ = false;
    samples_.assign(static_cast<std::size_t>(samplesBefore(1, format.rate) + 1) * static_cast<std::size_t>(channels), 0);
    frames_ = pictures_ = late_ = silent_ = 0;
    {
        const std::lock_guard<std::mutex> lock(inbox_->mutex);
        inbox_->shown = {};
    }
    requester_ = uploader_->registerRequester([this](const QString& reason) { failed_(reason); });
    inbox_->running = true;
    worker_ = std::thread([this] { work(); });
    sound_->setChannels(channels);
    device_ = std::move(device);
    VideoOutputDevice::Callbacks callbacks;
    callbacks.next = [this] { return next(); };
    callbacks.late = [this](std::int64_t frames) { late_.fetch_add(frames, std::memory_order_relaxed); };
    callbacks.failed = failed_;
    if (!device_->start(format_, channels_, std::move(callbacks), error)) {
        stop();
        return false;
    }
    return true;
}

void VideoOutput::stop() {
    if (!device_) {
        return;
    }
    device_->stop();
    device_.reset();
    sound_->setChannels(0);
    uploader_->unregisterRequester(requester_);
    inbox_->running = false;
    inbox_->wake.notify();
    worker_.join();
    current_.reset();
    newest_.reset();
}

void VideoOutput::show(std::shared_ptr<const VideoFrameDescriptor> frame, const OutputTimecode& timecode) {
    if (!device_) {
        return;
    }
    if (!frame || !frame->hasGpuData()) {
        inbox_->put(nullptr, timecode);
        return;
    }
    // The descriptor stays alive with its conversion: its address is its name.
    uploader_->request(requester_, frame, [inbox = inbox_, frame, timecode](std::shared_ptr<const GpuVideoFrame> converted) {
        if (inbox->running) {
            inbox->put(std::move(converted), timecode);
        }
    });
}

void VideoOutput::work() {
    VulkanOutputPacker packer(uploader_->context());
    quint64 packedSerial = 0;
    std::shared_ptr<const GpuColorPipeline> packedWith;
    while (inbox_->running) {
        inbox_->wake.wait(1000);
        Shown shown;
        {
            const std::lock_guard<std::mutex> lock(inbox_->mutex);
            shown = inbox_->shown;
        }
        std::shared_ptr<const GpuColorPipeline> colors = uploader_->colorPipeline();
        if (!inbox_->running || shown.serial == 0 || (shown.serial == packedSerial && colors == packedWith)) {
            continue;
        }
        const auto began = std::chrono::steady_clock::now();
        QString error;
        std::shared_ptr<const OutputPicture> picture = packer.pack(shown.frame, colors, format_, shown.timecode, &error);
        if (!picture) {
            if (!error.isEmpty()) {
                failed_(error);
                return;
            }
            // The device holds all of them; its next frame gives one back and wakes this thread.
            continue;
        }
        packMs_.store(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(), std::memory_order_relaxed);
        packedSerial = shown.serial;
        packedWith = std::move(colors);
        const std::lock_guard<std::mutex> lock(newestMutex_);
        newest_.swap(picture);
    }
}

VideoOutputDevice::Frame VideoOutput::next() {
    if (const std::unique_lock<std::mutex> lock(newestMutex_, std::try_to_lock); lock.owns_lock() && newest_ && newest_ != current_) {
        current_ = newest_;
        pictures_.fetch_add(1, std::memory_order_relaxed);
    }
    inbox_->wake.notify(); // it looks whether the frame or the colours are others
    const auto count = static_cast<int>(samplesBefore(frame_ + 1, format_.rate) - samplesBefore(frame_, format_.rate));
    ++frame_;
    const int there = sound_->read(samples_.data(), count);
    if (sounding_ && there < count) {
        silent_.fetch_add(count - there, std::memory_order_relaxed);
    }
    sounding_ = there == count;
    frames_.fetch_add(1, std::memory_order_relaxed);
    return {current_, samples_.data(), count, current_->timecode};
}

VideoOutput::Statistics VideoOutput::statistics() const noexcept {
    return {frames_.load(std::memory_order_relaxed), pictures_.load(std::memory_order_relaxed), late_.load(std::memory_order_relaxed),
            silent_.load(std::memory_order_relaxed), packMs_.load(std::memory_order_relaxed)};
}
