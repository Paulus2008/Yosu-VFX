#pragma once

#include "VideoOutputDevice.h"
#include "backend/Audio/Playback/AudioTap.h"
#include "backend/Concurrency/WakeSignal.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"

#include <atomic>
#include <mutex>
#include <thread>

class VulkanOutputPacker;

// Sends what the viewer shows to a VideoOutputDevice, with timecode and sound.
//
//   show()        the frame of the viewer (its conversion is shared with it)
//   worker        packs it on the GPU, also when the colours change
//   device clock  takes the newest picture and its share of the sound
//
// Nobody waits for anybody: the device repeats a picture until there is a new one.
// start(), stop() and show() belong to one thread.
class VideoOutput final {
public:
    struct Statistics {
        std::int64_t frames = 0;    // went to the device
        std::int64_t pictures = 0;  // different ones
        std::int64_t late = 0;      // did not go out in time
        std::int64_t silent = 0;    // samples that were not there, while sound was running
        double packMs = 0.0;        // the last picture, with the wait for the GPU
    };
    using FailureHandler = std::function<void(const QString&)>; // any thread

    VideoOutput(std::shared_ptr<VulkanFrameUploader> uploader, std::shared_ptr<AudioTap> sound);
    ~VideoOutput();
    VideoOutput(const VideoOutput&) = delete;
    VideoOutput& operator=(const VideoOutput&) = delete;

    bool start(std::shared_ptr<VideoOutputDevice> device, const OutputFormat& format, int channels, FailureHandler failed, QString* error);
    void stop();
    bool isRunning() const noexcept { return device_ != nullptr; }
    const VideoOutputDevice* device() const noexcept { return device_.get(); }
    const std::shared_ptr<VideoOutputDevice>& sharedDevice() const noexcept { return device_; }
    const OutputFormat& format() const noexcept { return format_; }
    // Null: black.
    void show(std::shared_ptr<const VideoFrameDescriptor> frame, const OutputTimecode& timecode);
    Statistics statistics() const noexcept;

private:
    struct Shown {
        std::shared_ptr<const GpuVideoFrame> frame;
        OutputTimecode timecode;
        quint64 serial = 0;
    };
    // Outlives the output for conversions that are still under way.
    struct Inbox {
        std::mutex mutex;
        Shown shown; // guarded by mutex
        WakeSignal wake;
        std::atomic<bool> running{false};

        void put(std::shared_ptr<const GpuVideoFrame> frame, const OutputTimecode& timecode);
    };

    void work();
    VideoOutputDevice::Frame next();

    std::shared_ptr<VulkanFrameUploader> uploader_; // of the device there is
    std::shared_ptr<AudioTap> sound_;
    std::shared_ptr<Inbox> inbox_ = std::make_shared<Inbox>();
    FailureHandler failed_;
    int requester_ = -1;
    std::shared_ptr<VideoOutputDevice> device_;
    OutputFormat format_;
    int channels_ = 2;
    std::thread worker_;

    std::mutex newestMutex_; // held for the exchange of a pointer; the device only tries
    std::shared_ptr<const OutputPicture> newest_;

    // Of the thread of the device.
    std::shared_ptr<const OutputPicture> current_;
    std::vector<std::int32_t> samples_;
    std::int64_t frame_ = 0;
    bool sounding_ = false;

    std::atomic<std::int64_t> frames_{0};
    std::atomic<std::int64_t> pictures_{0};
    std::atomic<std::int64_t> late_{0};
    std::atomic<std::int64_t> silent_{0};
    std::atomic<double> packMs_{0.0};
};
