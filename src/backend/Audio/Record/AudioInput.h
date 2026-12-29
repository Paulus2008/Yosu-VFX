#pragma once

#include <QString>

#include <functional>
#include <memory>
#include <vector>

// Where a recording comes from: the microphones and interfaces of the system
// (Windows: WASAPI, macOS: Core Audio, through Qt) and, on Windows, the inputs
// of ASIO interfaces. An ASIO device that also plays the timeline records and
// plays in one stream.
//
// The methods belong to the GUI thread. The callbacks run on a thread of the
// device, which must not wait for anything.
class AudioInput {
public:
    struct Device {
        QString id;
        QString name;
    };
    struct Callbacks {
        // The chosen inputs, interleaved.
        std::function<void(const float* interleaved, int frames)> captured;
        // The device is gone; nothing is called any more but stop() is due.
        std::function<void(const QString& reason)> failed;
    };

    virtual ~AudioInput() = default;
    virtual std::vector<Device> devices() const = 0;
    // The names of its inputs; empty: the device is not there.
    virtual std::vector<QString> inputs(const QString& device) const = 0;
    // Opens the device with these inputs (counted from 0) and returns its
    // sample rate; 0 with `error` set if it does not work.
    virtual int start(const QString& device, const std::vector<int>& inputs, Callbacks callbacks, QString* error) = 0;
    // No callback runs after it. Harmless when not started.
    virtual void stop() = 0;

    // All kinds of this system as one.
    static std::unique_ptr<AudioInput> create();
};

std::unique_ptr<AudioInput> createSystemInput();
