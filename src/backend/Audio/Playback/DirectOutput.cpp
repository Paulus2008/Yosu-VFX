#include "DirectOutput.h"

#include "DirectBackends.h"

#include <QObject>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

namespace {

template<typename Integer, int Bytes, int Shift = 0>
void writeInteger(float value, double scale, std::byte* output) noexcept {
    const auto sample =
        static_cast<Integer>(std::llround(static_cast<double>(value) * scale) * (1LL << Shift));
    std::memcpy(output, &sample, Bytes); // little endian: the low bytes first
}

} // namespace

int DirectOutput::sampleBytes(SampleType type) noexcept {
    return type == SampleType::Int16 ? 2 : type == SampleType::Int24 ? 3 : type == SampleType::Float64 ? 8 : 4;
}

std::vector<DirectOutput::Format> DirectOutput::candidates(int channels, std::uint32_t speakerMask) {
    std::vector<Format> formats;
    std::vector<int> counts{channels};
    for (const int more : {2, 6, 8, 10, 12, 16, 18, 24, 32, 64}) {
        if (more > channels) {
            counts.push_back(more);
        }
    }
    for (const int rate : {48000, 44100, 96000}) {
        for (const int count : counts) {
            for (const SampleType type : {SampleType::Float32, SampleType::Int32, SampleType::Int24In32,
                                          SampleType::Int24, SampleType::Int16}) {
                if (count == channels && speakerMask != 0) {
                    formats.push_back({rate, count, type, speakerMask});
                }
                formats.push_back({rate, count, type, 0});
            }
        }
    }
    return formats;
}

void DirectOutput::writeChannel(const float* samples, int stride, int frames, SampleType type,
                                std::byte* output, int step) noexcept {
    // One loop per type.
    const auto each = [&](const auto& write) {
        for (int frame = 0; frame < frames; ++frame) {
            write(std::clamp(samples[static_cast<std::ptrdiff_t>(frame) * stride], -1.0F, 1.0F),
                  output + static_cast<std::ptrdiff_t>(frame) * step);
        }
    };
    switch (type) {
    case SampleType::Float32:
        each([](float value, std::byte* target) { std::memcpy(target, &value, sizeof(value)); });
        break;
    case SampleType::Float64:
        each([](float value, std::byte* target) {
            const double wide = static_cast<double>(value);
            std::memcpy(target, &wide, sizeof(wide));
        });
        break;
    case SampleType::Int32:
        each([](float value, std::byte* target) { writeInteger<std::int32_t, 4>(value, 2147483647.0, target); });
        break;
    case SampleType::Int24In32:
        each([](float value, std::byte* target) { writeInteger<std::int32_t, 4, 8>(value, 8388607.0, target); });
        break;
    case SampleType::Int24Low32:
        each([](float value, std::byte* target) { writeInteger<std::int32_t, 4>(value, 8388607.0, target); });
        break;
    case SampleType::Int24:
        each([](float value, std::byte* target) { writeInteger<std::int32_t, 3>(value, 8388607.0, target); });
        break;
    case SampleType::Int16:
        each([](float value, std::byte* target) { writeInteger<std::int16_t, 2>(value, 32767.0, target); });
        break;
    }
}

void DirectOutput::readChannel(const std::byte* input, int step, int frames, SampleType type, float* samples,
                               int stride) noexcept {
    const auto each = [&](auto sample, double scale, auto unpack) {
        for (int frame = 0; frame < frames; ++frame) {
            std::memcpy(&sample, input + static_cast<std::ptrdiff_t>(frame) * step, static_cast<std::size_t>(sampleBytes(type)));
            samples[static_cast<std::ptrdiff_t>(frame) * stride] = static_cast<float>(static_cast<double>(unpack(sample)) * scale);
        }
    };
    const auto asIs = [](auto value) { return value; };
    // 24 bits in the lower part: to the top, with the sign.
    const auto low24 = [](std::uint32_t value) { return static_cast<std::int32_t>(value << 8); };
    switch (type) {
    case SampleType::Float32: each(0.0F, 1.0, asIs); break;
    case SampleType::Float64: each(0.0, 1.0, asIs); break;
    case SampleType::Int32:
    case SampleType::Int24In32: each(std::int32_t{0}, 1.0 / 2147483648.0, asIs); break;
    case SampleType::Int24Low32:
    case SampleType::Int24: each(std::uint32_t{0}, 1.0 / 2147483648.0, low24); break;
    case SampleType::Int16: each(std::int16_t{0}, 1.0 / 32768.0, asIs); break;
    }
}

void DirectOutput::writeSamples(const float* interleaved, const std::vector<int>& routing, int frames,
                                const Format& format, std::byte* output) noexcept {
    const int bytes = sampleBytes(format.type);
    const int step = format.channels * bytes;
    std::memset(output, 0, static_cast<std::size_t>(frames) * static_cast<std::size_t>(step));
    for (std::size_t channel = 0; channel < routing.size(); ++channel) {
        const int to = routing[channel];
        if (to >= 0 && to < format.channels) {
            writeChannel(interleaved + channel, static_cast<int>(routing.size()), frames, format.type,
                         output + static_cast<std::ptrdiff_t>(to) * bytes, step);
        }
    }
}

namespace {

// All kinds of direct output as one. A device id begins with the number of its
// kind.
class DirectOutputs final : public DirectOutput {
public:
    explicit DirectOutputs(std::vector<std::unique_ptr<DirectOutput>> kinds) : kinds_(std::move(kinds)) {}

    std::vector<Device> devices() const override {
        std::vector<Device> result;
        for (std::size_t kind = 0; kind < kinds_.size(); ++kind) {
            for (const Device& device : kinds_[kind]->devices()) {
                result.push_back({QStringLiteral("%1:%2").arg(kind).arg(device.id), device.name});
            }
        }
        return result;
    }
    std::vector<QString> outputs(const QString& device) const override {
        const DirectOutput* const kind = kindOf(device);
        return kind ? kind->outputs(device.section(QLatin1Char(':'), 1)) : std::vector<QString>();
    }
    std::optional<Format> findFormat(const QString& device, int channels, std::uint32_t mask) const override {
        const DirectOutput* const kind = kindOf(device);
        return kind ? kind->findFormat(device.section(QLatin1Char(':'), 1), channels, mask) : std::nullopt;
    }
    bool start(const QString& device, const Format& format, const std::vector<int>& routing, Callbacks callbacks,
               QString* error) override {
        stop();
        DirectOutput* const kind = kindOf(device);
        if (!kind) {
            *error = QObject::tr("the device is not there");
            return false;
        }
        return kind->start(device.section(QLatin1Char(':'), 1), format, routing, std::move(callbacks), error);
    }
    void stop() override {
        for (const std::unique_ptr<DirectOutput>& kind : kinds_) {
            kind->stop();
        }
    }

private:
    DirectOutput* kindOf(const QString& device) const {
        bool ok = false;
        const std::size_t kind = device.section(QLatin1Char(':'), 0, 0).toUInt(&ok);
        return ok && kind < kinds_.size() ? kinds_[kind].get() : nullptr;
    }

    std::vector<std::unique_ptr<DirectOutput>> kinds_;
};

} // namespace

std::unique_ptr<DirectOutput> DirectOutput::create() {
    std::vector<std::unique_ptr<DirectOutput>> kinds;
#ifdef Q_OS_WIN
    kinds.push_back(createWasapiOutput());
    kinds.push_back(createAsioOutput());
#elif defined(Q_OS_MACOS)
    kinds.push_back(createCoreAudioOutput());
#endif
    return std::make_unique<DirectOutputs>(std::move(kinds));
}
