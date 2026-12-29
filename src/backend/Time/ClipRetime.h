#pragma once

#include "RationalTime.h"

#include <optional>

// How fast and which way a clip runs through its source. A clip is always cut
// out of the *retimed* source: its in-point, its length, its keys and markers
// count frames of that. So trimming, splitting and slipping know nothing of
// speed; only what looks into the file goes through the two functions here.
//
//   retimed time t, step d (one timeline frame), source length L, speed s:
//   forwards   source = t * s
//   backwards  source = L - (t + d) * s     (the first frame shows the last)
struct ClipRetime {
    static constexpr int Normal = 1000;
    static constexpr int Slowest = 10;      // 1 %
    static constexpr int Fastest = 100'000; // 10000 %

    int speedPermille = Normal;
    bool reverse = false;
    // Between the frames of the source; none: as the timeline is set.
    std::optional<FrameRateConversion> sampling;

    bool isNeutral() const noexcept { return speedPermille == Normal && !reverse && !sampling; }
    // Times real time, below 0 backwards.
    double factor() const noexcept { return (reverse ? -1.0 : 1.0) * speedPermille / Normal; }

    RationalTime sourceTime(const RationalTime& time, const RationalTime& step, const RationalTime& length) const {
        return reverse ? length - scaled(time + step, speedPermille, Normal) : scaled(time, speedPermille, Normal);
    }
    // And back: the retimed time at which `source` shows.
    RationalTime retimedTime(const RationalTime& source, const RationalTime& step, const RationalTime& length) const {
        return reverse ? scaled(length - source, Normal, speedPermille) - step : scaled(source, Normal, speedPermille);
    }
    RationalTime retimedLength(const RationalTime& length) const { return scaled(length, Normal, speedPermille); }

    bool operator==(const ClipRetime& other) const noexcept {
        return speedPermille == other.speedPermille && reverse == other.reverse && sampling == other.sampling;
    }
    bool operator!=(const ClipRetime& other) const noexcept { return !(*this == other); }

private:
    static RationalTime scaled(const RationalTime& time, int factor, int divisor) {
        const RationalTime product = time * factor;
        return {product.num, product.den * divisor};
    }
};
