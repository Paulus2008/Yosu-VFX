#pragma once

#include "OutputFormat.h"

#include <functional>
#include <memory>
#include <vector>

// A place pictures and sound go to once a frame: the network, or
// nowhere (LoopbackDevice). The device has the clock: from start() to stop()
// it asks for one frame after the other on a thread of its own.
//
// start(), stop() and the questions belong to one other thread.
class VideoOutputDevice {
public:
    static constexpr int SampleRate = 48000;

    struct Frame {
        std::shared_ptr<const OutputPicture> picture; // never null
        const std::int32_t* samples = nullptr;        // interleaved, valid until the next call
        int sampleFrames = 0;
        OutputTimecode timecode;
    };
    struct Callbacks {
        // The next frame; must not wait for anything.
        std::function<Frame()> next;
        // Frames that did not go out in time.
        std::function<void(std::int64_t frames)> late;
        // The device is gone; stop() is due.
        std::function<void(const QString& reason)> failed;
    };

    virtual ~VideoOutputDevice() = default;
    virtual QString id() const = 0;
    virtual QString name() const = 0;
    virtual std::vector<OutputFormat> formats() const = 0;
    // `channels` of sound: 2 or 8. False with `error` set.
    virtual bool start(const OutputFormat& format, int channels, Callbacks callbacks, QString* error) = 0;
    // No callback runs after it. Harmless when not started.
    virtual void stop() = 0;

    // Those of this machine: NDI if its software is installed, and the loopback.
    // May take a moment.
    static std::vector<std::shared_ptr<VideoOutputDevice>> all();
};
