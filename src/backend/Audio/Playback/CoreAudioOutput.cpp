// DirectOutput through the hardware layer of Core Audio (macOS): the device is
// taken for this process alone (hog mode) and asks for its samples on a thread
// of its own, as 32-bit float in one buffer per stream. Compiled on macOS only.

#include "DirectBackends.h"

#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

#include <QObject>

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <utility>

namespace {

using Selector = AudioObjectPropertySelector;

AudioObjectPropertyAddress address(Selector selector, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal,
                                   AudioObjectPropertyElement element = 0) {
    return {selector, scope, element};
}

template<typename Value>
std::optional<Value> read(AudioObjectID object, const AudioObjectPropertyAddress& where) {
    Value value{};
    UInt32 bytes = sizeof(value);
    return AudioObjectGetPropertyData(object, &where, 0, nullptr, &bytes, &value) == noErr ? std::optional(value)
                                                                                          : std::nullopt;
}

template<typename Value>
bool write(AudioObjectID object, const AudioObjectPropertyAddress& where, Value value) {
    return AudioObjectSetPropertyData(object, &where, 0, nullptr, sizeof(value), &value) == noErr;
}

std::vector<std::byte> readBytes(AudioObjectID object, const AudioObjectPropertyAddress& where) {
    UInt32 bytes = 0;
    if (AudioObjectGetPropertyDataSize(object, &where, 0, nullptr, &bytes) != noErr) {
        return {};
    }
    std::vector<std::byte> data(bytes);
    if (bytes == 0 || AudioObjectGetPropertyData(object, &where, 0, nullptr, &bytes, data.data()) != noErr) {
        return {};
    }
    data.resize(bytes);
    return data;
}

QString readText(AudioObjectID object, const AudioObjectPropertyAddress& where) {
    const auto text = read<CFStringRef>(object, where);
    if (!text || !*text) {
        return {};
    }
    const QString result = QString::fromCFString(*text);
    CFRelease(*text);
    return result;
}

int outputCount(AudioObjectID device) {
    const auto data = readBytes(device, address(kAudioDevicePropertyStreamConfiguration, kAudioDevicePropertyScopeOutput));
    if (data.size() < offsetof(AudioBufferList, mBuffers)) {
        return 0;
    }
    const auto* const list = reinterpret_cast<const AudioBufferList*>(data.data());
    int count = 0;
    for (UInt32 stream = 0; stream < list->mNumberBuffers; ++stream) {
        count += static_cast<int>(list->mBuffers[stream].mNumberChannels);
    }
    return count;
}

std::vector<AudioObjectID> allDevices() {
    const auto data = readBytes(kAudioObjectSystemObject, address(kAudioHardwarePropertyDevices));
    std::vector<AudioObjectID> devices(data.size() / sizeof(AudioObjectID));
    std::copy_n(data.data(), devices.size() * sizeof(AudioObjectID), reinterpret_cast<std::byte*>(devices.data()));
    return devices;
}

AudioObjectID deviceOf(const QString& id) {
    for (const AudioObjectID device : allDevices()) {
        if (readText(device, address(kAudioDevicePropertyDeviceUID)) == id) {
            return device;
        }
    }
    return kAudioObjectUnknown;
}

class CoreAudioOutput final : public DirectOutput {
public:
    ~CoreAudioOutput() override { CoreAudioOutput::stop(); }

    std::vector<Device> devices() const override {
        std::vector<Device> result;
        for (const AudioObjectID device : allDevices()) {
            if (outputCount(device) > 0) {
                result.push_back({readText(device, address(kAudioDevicePropertyDeviceUID)),
                                  readText(device, address(kAudioObjectPropertyName))});
            }
        }
        return result;
    }

    std::vector<QString> outputs(const QString& id) const override {
        const AudioObjectID device = deviceOf(id);
        std::vector<QString> names;
        const int count = device == kAudioObjectUnknown ? 0 : outputCount(device);
        for (int output = 1; output <= count; ++output) {
            names.push_back(readText(device, address(kAudioObjectPropertyElementName, kAudioDevicePropertyScopeOutput,
                                                     static_cast<AudioObjectPropertyElement>(output))));
        }
        return names;
    }

    std::optional<Format> findFormat(const QString& id, int channels, std::uint32_t) const override {
        const AudioObjectID device = deviceOf(id);
        const int count = device == kAudioObjectUnknown ? 0 : outputCount(device);
        if (count < channels) {
            return std::nullopt;
        }
        const auto data = readBytes(device, address(kAudioDevicePropertyAvailableNominalSampleRates));
        const auto* const ranges = reinterpret_cast<const AudioValueRange*>(data.data());
        for (const int rate : {48000, 44100, 96000}) {
            for (std::size_t range = 0; range < data.size() / sizeof(AudioValueRange); ++range) {
                if (ranges[range].mMinimum <= rate && rate <= ranges[range].mMaximum) {
                    return Format{rate, count, SampleType::Float32, 0};
                }
            }
        }
        return std::nullopt;
    }

    bool start(const QString& id, const Format& format, const std::vector<int>& routing, Callbacks callbacks,
               QString* error) override {
        stop();
        device_ = deviceOf(id);
        rate_ = format.sampleRate;
        routing_ = routing;
        callbacks_ = std::move(callbacks);
        written_ = 0;
        failed_ = false;
        *error = open();
        if (!error->isEmpty()) {
            stop();
        }
        return error->isEmpty();
    }

    void stop() override {
        if (device_ == kAudioObjectUnknown) {
            return;
        }
        for (const AudioObjectPropertyAddress& where : watched_) {
            AudioObjectRemovePropertyListener(device_, &where, &CoreAudioOutput::changed, this);
        }
        watched_.clear();
        if (procedure_) {
            AudioDeviceStop(device_, procedure_);
            AudioDeviceDestroyIOProcID(device_, procedure_); // returns when it runs no more
            procedure_ = nullptr;
        }
        if (hogged_) {
            write<pid_t>(device_, address(kAudioDevicePropertyHogMode), -1);
            hogged_ = false;
        }
        device_ = kAudioObjectUnknown;
    }

private:
    QString open() {
        if (device_ == kAudioObjectUnknown) {
            return QObject::tr("the device is not there");
        }
        const pid_t self = getpid();
        const AudioObjectPropertyAddress hog = address(kAudioDevicePropertyHogMode);
        const pid_t owner = read<pid_t>(device_, hog).value_or(-1);
        if (owner != -1 && owner != self) {
            return QObject::tr("another program has the device");
        }
        // Writing takes it, or gives it back when it is ours already. A device
        // without this mode is shared.
        hogged_ = owner == self || (write(device_, hog, self) && read<pid_t>(device_, hog) == self);

        // The rate changes some time after it was asked for.
        const AudioObjectPropertyAddress nominal = address(kAudioDevicePropertyNominalSampleRate);
        const auto runsAtRate = [&] { return std::abs(read<Float64>(device_, nominal).value_or(0.0) - rate_) < 1.0; };
        if (!runsAtRate()) {
            write<Float64>(device_, nominal, rate_);
            for (int wait = 0; wait < 100 && !runsAtRate(); ++wait) {
                usleep(10000);
            }
        }
        if (!runsAtRate()) {
            return QObject::tr("the device does not run at %1 Hz").arg(rate_);
        }
        const auto frames = [&](Selector selector) {
            return static_cast<qint64>(
                read<UInt32>(device_, address(selector, kAudioDevicePropertyScopeOutput)).value_or(0));
        };
        const auto range = read<AudioValueRange>(
            device_, address(kAudioDevicePropertyBufferFrameSizeRange, kAudioDevicePropertyScopeOutput));
        const qint64 period = frames(kAudioDevicePropertyBufferFrameSize);
        largest_ = std::max({static_cast<int>(period), 512, range ? static_cast<int>(range->mMaximum) : 0});
        mix_.assign(static_cast<std::size_t>(largest_) * routing_.size(), 0.0F);
        latency_ = frames(kAudioDevicePropertyLatency) + frames(kAudioDevicePropertySafetyOffset) + period;

        for (const Selector selector : {kAudioDevicePropertyDeviceIsAlive, kAudioDevicePropertyNominalSampleRate}) {
            const AudioObjectPropertyAddress where = address(selector);
            if (AudioObjectAddPropertyListener(device_, &where, &CoreAudioOutput::changed, this) == noErr) {
                watched_.push_back(where);
            }
        }
        if (AudioDeviceCreateIOProcID(device_, &CoreAudioOutput::fill, this, &procedure_) != noErr ||
            AudioDeviceStart(device_, procedure_) != noErr) {
            return QObject::tr("the device does not start");
        }
        return {};
    }

    // Thread of the hardware layer: the device is gone or was set differently.
    static OSStatus changed(AudioObjectID device, UInt32, const AudioObjectPropertyAddress*, void* self) {
        auto* const output = static_cast<CoreAudioOutput*>(self);
        const bool alive = read<UInt32>(device, address(kAudioDevicePropertyDeviceIsAlive)).value_or(0) != 0;
        const double rate = read<Float64>(device, address(kAudioDevicePropertyNominalSampleRate)).value_or(0.0);
        if ((!alive || std::abs(rate - output->rate_) > 1.0) && !output->failed_.exchange(true)) {
            output->callbacks_.failed(alive ? QObject::tr("the device changed to %1 Hz").arg(rate)
                                            : QObject::tr("the device is gone"));
        }
        return noErr;
    }

    // Audio thread.
    static OSStatus fill(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                         AudioBufferList* list, const AudioTimeStamp*, void* self) {
        static_cast<CoreAudioOutput*>(self)->fill(*list);
        return noErr;
    }

    void fill(AudioBufferList& list) {
        int frames = 0;
        for (UInt32 stream = 0; stream < list.mNumberBuffers; ++stream) {
            const AudioBuffer& buffer = list.mBuffers[stream];
            if (buffer.mData && buffer.mNumberChannels > 0) {
                frames = static_cast<int>(buffer.mDataByteSize / (buffer.mNumberChannels * sizeof(float)));
                std::fill_n(static_cast<std::byte*>(buffer.mData), buffer.mDataByteSize, std::byte{0});
            }
        }
        frames = std::min(frames, largest_);
        if (frames == 0 || failed_.load(std::memory_order_relaxed)) {
            return;
        }
        callbacks_.render(mix_.data(), frames);
        int firstOutput = 0; // of the stream
        for (UInt32 stream = 0; stream < list.mNumberBuffers; ++stream) {
            const AudioBuffer& buffer = list.mBuffers[stream];
            const int channels = static_cast<int>(buffer.mNumberChannels);
            for (std::size_t channel = 0; buffer.mData && channel < routing_.size(); ++channel) {
                const int to = routing_[channel] - firstOutput;
                if (to >= 0 && to < channels) {
                    writeChannel(mix_.data() + channel, static_cast<int>(routing_.size()), frames, SampleType::Float32,
                                 static_cast<std::byte*>(buffer.mData) + static_cast<std::size_t>(to) * sizeof(float),
                                 channels * static_cast<int>(sizeof(float)));
                }
            }
            firstOutput += channels;
        }
        const qint64 heard = std::max<qint64>(0, written_ - latency_);
        written_ += frames;
        callbacks_.position(heard * 1000000 / rate_, written_ - heard);
    }

    AudioObjectID device_ = kAudioObjectUnknown;
    AudioDeviceIOProcID procedure_ = nullptr;
    bool hogged_ = false;
    std::vector<AudioObjectPropertyAddress> watched_;
    int rate_ = 0;
    std::vector<int> routing_;
    Callbacks callbacks_;
    std::vector<float> mix_;
    int largest_ = 0; // frames of a period
    qint64 latency_ = 0;
    qint64 written_ = 0;
    std::atomic<bool> failed_{false};
};

} // namespace

std::unique_ptr<DirectOutput> createCoreAudioOutput() {
    return std::make_unique<CoreAudioOutput>();
}
