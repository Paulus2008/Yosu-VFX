#pragma once

#include "backend/VideoOutput/VideoOutputDevice.h"

#include <atomic>
#include <thread>

// A device without a clock: a thread of it takes a frame whenever one is due
// (FramePacer) and gives it to deliver().
class PacedDevice : public VideoOutputDevice {
public:
    void stop() override;

protected:
    // The derived class calls stop() in its destructor.
    void run(const OutputFormat& format, Callbacks callbacks);
    virtual void deliver(const Frame& frame) = 0;

private:
    std::thread thread_;
    std::atomic<bool> running_{false};
};
