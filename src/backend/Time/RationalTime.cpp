#include "RationalTime.h"

#include <cmath>
#include <limits>
#include <numeric>
#include <string>

namespace {

using Wide = __int128;

std::int64_t clampToInt64(Wide value) {
    constexpr Wide maximum = std::numeric_limits<std::int64_t>::max();
    constexpr Wide minimum = std::numeric_limits<std::int64_t>::min();
    return static_cast<std::int64_t>(value > maximum ? maximum : value < minimum ? minimum : value);
}

Wide gcdWide(Wide a, Wide b) {
    a = a < 0 ? -a : a;
    b = b < 0 ? -b : b;
    while (b != 0) {
        const Wide t = a % b;
        a = b;
        b = t;
    }
    return a == 0 ? 1 : a;
}

RationalTime reduced(Wide num, Wide den) {
    if (den == 0) {
        return {};
    }
    if (den < 0) {
        num = -num;
        den = -den;
    }
    const Wide divisor = gcdWide(num, den);
    num /= divisor;
    den /= divisor;
    // Keep within 64 bit; timeline values are far below this bound.
    while (num > std::numeric_limits<std::int64_t>::max() ||
           num < std::numeric_limits<std::int64_t>::min() ||
           den > std::numeric_limits<std::int64_t>::max()) {
        num /= 2;
        den /= 2;
    }
    RationalTime result;
    result.num = static_cast<std::int64_t>(num);
    result.den = static_cast<std::int64_t>(den == 0 ? 1 : den);
    return result;
}

Wide floorDivide(Wide numerator, Wide denominator) {
    Wide quotient = numerator / denominator;
    if ((numerator % denominator != 0) && ((numerator < 0) != (denominator < 0))) {
        --quotient;
    }
    return quotient;
}

} // namespace

RationalTime::RationalTime(std::int64_t numerator, std::int64_t denominator) {
    *this = reduced(numerator, denominator);
}

RationalTime RationalTime::fromMicroseconds(std::int64_t microseconds) {
    return RationalTime(microseconds, 1000000);
}

RationalTime RationalTime::operator+(const RationalTime& other) const {
    return reduced(static_cast<Wide>(num) * other.den + static_cast<Wide>(other.num) * den,
                   static_cast<Wide>(den) * other.den);
}

RationalTime RationalTime::operator-(const RationalTime& other) const {
    return reduced(static_cast<Wide>(num) * other.den - static_cast<Wide>(other.num) * den,
                   static_cast<Wide>(den) * other.den);
}

RationalTime RationalTime::operator*(std::int64_t factor) const {
    return reduced(static_cast<Wide>(num) * factor, den);
}

bool RationalTime::operator==(const RationalTime& other) const {
    return static_cast<Wide>(num) * other.den == static_cast<Wide>(other.num) * den;
}

bool RationalTime::operator<(const RationalTime& other) const {
    return static_cast<Wide>(num) * other.den < static_cast<Wide>(other.num) * den;
}

std::int64_t RationalTime::floorScaled(std::int64_t scaleNum, std::int64_t scaleDen) const {
    return clampToInt64(floorDivide(static_cast<Wide>(num) * scaleNum,
                                    static_cast<Wide>(den) * scaleDen));
}

std::int64_t RationalTime::roundScaled(std::int64_t scaleNum, std::int64_t scaleDen) const {
    const Wide denominator = static_cast<Wide>(den) * scaleDen;
    return clampToInt64(
        floorDivide(static_cast<Wide>(num) * scaleNum * 2 + denominator, denominator * 2));
}

std::int64_t RationalTime::toMicroseconds() const {
    return roundScaled(1000000);
}

bool FrameRate::operator==(const FrameRate& other) const {
    return static_cast<Wide>(num) * other.den == static_cast<Wide>(other.num) * den;
}

RationalTime FrameRate::timeOfFrame(std::int64_t frame) const {
    if (!isValid()) {
        return {};
    }
    return reduced(static_cast<Wide>(frame) * den, num);
}

std::int64_t FrameRate::frameAt(const RationalTime& time) const {
    return isValid() ? time.floorScaled(num, den) : 0;
}

std::int64_t FrameRate::nearestFrame(const RationalTime& time) const {
    return isValid() ? time.roundScaled(num, den) : 0;
}

std::int64_t FrameRate::rescaleFrames(std::int64_t frames, const FrameRate& target) const {
    if (*this == target) {
        return frames;
    }
    return target.nearestFrame(timeOfFrame(frames));
}

int FrameRate::nominalFramesPerSecond() const {
    if (!isValid()) {
        return 24;
    }
    return std::max<int>(1, static_cast<int>((num + den - 1) / den));
}

double FrameRate::framesPerSecond() const {
    return isValid() ? static_cast<double>(num) / static_cast<double>(den) : 0.0;
}

std::string FrameRate::id() const {
    return std::to_string(num) + "/" + std::to_string(den);
}

FrameRate FrameRate::fromId(const std::string& id, const FrameRate& fallback) {
    const std::size_t slash = id.find('/');
    long long numerator = 0;
    long long denominator = 1;
    try {
        std::size_t used = 0;
        numerator = std::stoll(id.substr(0, slash), &used);
        if (used != (slash == std::string::npos ? id.size() : slash)) {
            return fallback;
        }
        if (slash != std::string::npos) {
            const std::string rest = id.substr(slash + 1);
            denominator = std::stoll(rest, &used);
            if (used != rest.size()) {
                return fallback;
            }
        }
    } catch (...) {
        return fallback;
    }
    if (numerator <= 0 || denominator <= 0) {
        return fallback;
    }
    const RationalTime reducedRate(numerator, denominator);
    return FrameRate(reducedRate.num, reducedRate.den);
}

FrameRate FrameRate::fromDouble(double framesPerSecond) {
    if (!(framesPerSecond > 0.0) || !std::isfinite(framesPerSecond)) {
        return {};
    }
    for (const FrameRate& preset : timelinePresets()) {
        if (std::abs(preset.framesPerSecond() - framesPerSecond) < 0.01) {
            return preset;
        }
    }
    for (int whole : {48, 72, 96, 100, 120, 144, 240}) {
        if (std::abs(framesPerSecond - whole) < 0.01) {
            return FrameRate(whole, 1);
        }
        if (std::abs(framesPerSecond - whole * 1000.0 / 1001.0) < 0.01) {
            return FrameRate(whole * 1000, 1001);
        }
    }
    const RationalTime approximate(std::llround(framesPerSecond * 1000.0), 1000);
    return FrameRate(approximate.num, approximate.den);
}

const std::vector<FrameRate>& FrameRate::timelinePresets() {
    static const std::vector<FrameRate> presets = {
        {24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1},
        {48, 1}, {50, 1}, {60000, 1001}, {60, 1}};
    return presets;
}

std::string frameRateConversionId(FrameRateConversion conversion) {
    switch (conversion) {
    case FrameRateConversion::Nearest: return "nearest";
    case FrameRateConversion::Blend: return "blend";
    case FrameRateConversion::Hold: break;
    }
    return "hold";
}

FrameRateConversion frameRateConversionFromId(const std::string& id) {
    if (id == "nearest") {
        return FrameRateConversion::Nearest;
    }
    if (id == "blend") {
        return FrameRateConversion::Blend;
    }
    return FrameRateConversion::Hold;
}

SourceFrameMapping mapToSourceFrame(const RationalTime& sourceTime, const FrameRate& sourceRate,
                                    FrameRateConversion conversion, std::int64_t frameCount) {
    SourceFrameMapping mapping;
    if (!sourceRate.isValid()) {
        return mapping;
    }
    const RationalTime time = sourceTime < RationalTime() ? RationalTime() : sourceTime;
    const std::int64_t lastFrame = frameCount > 0 ? frameCount - 1
                                                  : std::numeric_limits<std::int64_t>::max();
    std::int64_t frame = sourceRate.frameAt(time);
    if (conversion == FrameRateConversion::Nearest) {
        frame = sourceRate.nearestFrame(time);
    }
    frame = std::min(frame, lastFrame);
    mapping.frame = frame;
    mapping.nextFrame = frame;
    if (conversion == FrameRateConversion::Blend && frame < lastFrame) {
        // Fraction of the way from `frame` to the next source frame.
        const RationalTime offset = time - sourceRate.timeOfFrame(frame);
        // Exact until here; the weight itself is a blend factor, not a time.
        const double weight = static_cast<double>(offset.num) * sourceRate.num /
                              (static_cast<double>(offset.den) * sourceRate.den);
        if (weight > 1e-9) {
            mapping.nextFrame = frame + 1;
            mapping.blend = std::min(weight, 1.0);
        }
    }
    mapping.frameTime = sourceRate.timeOfFrame(frame);
    return mapping;
}
