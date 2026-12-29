#pragma once

#include <QString>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

// An audio device the program has for itself, without the system mixer: up to
// ten and more channels one to one, where Qt ends at eight, on whichever
// outputs of the device the user wants. Used by AudioMixer when the user picks
// such a device; on Windows WASAPI in exclusive mode and ASIO drivers, on
// macOS Core Audio.
//
//   findFormat()  asks the device what it takes (nothing is opened)
//   start()       opens it; from then on a thread of the output calls
//                 Callbacks once per device period, until stop()
//
// The callbacks run on that thread, which must not wait for anything. The
// methods belong to one other thread.
class DirectOutput {
public:
    struct Device {
        QString id;
        QString name;
    };

    // A device, and the output of each channel of the mix: counted from 0, -1
    // for none. Channels beyond the routing go to the output of their number.
    struct Target {
        Device device;
        std::vector<int> routing;
    };

    // Int24: three bytes; Int24In32: the upper three of four, as many studio
    // interfaces want it; Int24Low32: the lower three, with the sign above.
    enum class SampleType { Float32, Float64, Int32, Int24In32, Int24Low32, Int24, Int16 };
    struct Format {
        int sampleRate = 48000;
        int channels = 2; // of the device, may be more than are played
        SampleType type = SampleType::Float32;
        std::uint32_t speakerMask = 0; // as the device wants it named
    };

    struct Callbacks {
        // Fills `frames` frames of interleaved float, one value per channel of the routing.
        std::function<void(float* interleaved, int frames)> render;
        // What was heard since start(), and frames handed over but not heard.
        std::function<void(qint64 playedUs, qint64 queuedFrames)> position;
        // The device is gone; nothing is called any more but stop() is due.
        std::function<void(const QString& reason)> failed;
    };

    virtual ~DirectOutput() = default;
    virtual std::vector<Device> devices() const = 0;
    // The names of its outputs; empty: the device is not there.
    virtual std::vector<QString> outputs(const QString& device) const = 0;
    // The best format with `channels` channels or, silent beyond them, more;
    // `speakerMask` names the played ones (0: unnamed). Nullopt: none, or the
    // device is not there.
    virtual std::optional<Format> findFormat(const QString& device, int channels,
                                             std::uint32_t speakerMask) const = 0;
    // Waits until the device is open. `routing` has an entry for every channel
    // that is played. False with `error` set.
    virtual bool start(const QString& device, const Format& format, const std::vector<int>& routing,
                       Callbacks callbacks, QString* error) = 0;
    // No callback runs after it. Harmless when not started.
    virtual void stop() = 0;

    // The one of this system; on others than Windows it has no devices.
    static std::unique_ptr<DirectOutput> create();

    // --- What every implementation shares, without a device ---
    // Formats worth asking for, best first: 48 kHz before others, as few
    // channels as possible, float before integers, the speakers named before
    // unnamed.
    static std::vector<Format> candidates(int channels, std::uint32_t speakerMask);
    static int sampleBytes(SampleType type) noexcept;
    // One channel of float (-1 .. 1), every `stride`th value, to samples of
    // the device, `step` bytes apart. No allocation.
    static void writeChannel(const float* samples, int stride, int frames, SampleType type,
                             std::byte* output, int step) noexcept;
    // The other way: samples of the device, `step` bytes apart, to every
    // `stride`th value. No allocation.
    static void readChannel(const std::byte* input, int step, int frames, SampleType type, float* samples,
                            int stride) noexcept;
    // All channels of `routing` interleaved to the interleaved samples of the
    // device; its other outputs are silent. No allocation.
    static void writeSamples(const float* interleaved, const std::vector<int>& routing, int frames,
                             const Format& format, std::byte* output) noexcept;
};
