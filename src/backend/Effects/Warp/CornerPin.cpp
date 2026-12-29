#include "CornerPin.h"

#include "WarpParameters.h"
#include "WarpProgram.h"
#include "backend/Effects/Kernels/SamplingKernels.h"

#include <algorithm>
#include <cmath>

namespace CornerPin {

namespace {

Corners cornersAt(const std::vector<float>& values, int first) {
    Corners result{};
    std::copy_n(values.begin() + first, result.size(), result.begin());
    return result;
}

// The curve through three frames, `t` in -1 .. 1.
Corners between(const Corners& before, const Corners& at, const Corners& after, float t) {
    Corners result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        const float slope = 0.5F * (after[i] - before[i]);
        const float bend = 0.5F * (after[i] + before[i]) - at[i];
        result[i] = at[i] + t * (slope + t * bend);
    }
    return result;
}

// The most texels a step of the output spans inside the picture, so far as they
// show anything: how coarse a level the kernel needs.
double longestStep(const MotionMatrix& sampling, double aspect) {
    constexpr int Steps = 16;
    const std::array<double, 9>& m = sampling.m;
    double longest = 1.0;
    for (int row = 0; row <= Steps; ++row) {
        for (int column = 0; column <= Steps; ++column) {
            const double x = (static_cast<double>(column) / Steps - 0.5) * aspect;
            const double y = static_cast<double>(row) / Steps - 0.5;
            const double z = m[6] * x + m[7] * y + m[8];
            if (!(z > 1e-6)) {
                continue;
            }
            const double px = (m[0] * x + m[1] * y + m[2]) / z;
            const double py = (m[3] * x + m[4] * y + m[5]) / z;
            if (std::abs(px) > 0.6 * aspect || std::abs(py) > 0.6) {
                continue;
            }
            longest = std::max({longest, std::hypot((m[0] - px * m[6]) / z, (m[3] - py * m[6]) / z),
                                std::hypot((m[1] - px * m[7]) / z, (m[4] - py * m[7]) / z)});
        }
    }
    return longest;
}

} // namespace

std::optional<Corners> target(const std::vector<float>& values, const std::optional<MotionMatrix>& motion,
                              const std::optional<Corners>& tracked, double aspect) {
    const Corners own = cornersAt(values, CornerPinValues::To);
    if (tracked && values[CornerPinValues::Follow] < 0.5F) {
        return tracked;
    }
    return motion ? CornerGeometry::moved(own, *motion, aspect) : own;
}

bool append(EffectChain* chain, const std::vector<float>& values, const EffectContext& context, float filter) {
    using namespace CornerPinValues;
    const double aspect = context.pictureSize.isEmpty()
                              ? 16.0 / 9.0
                              : static_cast<double>(context.pictureSize.width()) / context.pictureSize.height();
    const std::optional<Corners> now = target(values, context.motion, context.corners, aspect);
    const auto clear = [chain] { return chain->append({EffectKernel::Fill, {0.0F, 0.0F, 0.0F, 0.0F}}); };
    if (!now) {
        return clear();
    }
    int moments = 1;
    std::optional<Corners> before;
    std::optional<Corners> after;
    if (values[MotionBlur] > 0.5F && values[Shutter] > 0.0F) {
        const EffectContext::Moment& earlier = context.neighbours[0];
        const EffectContext::Moment& later = context.neighbours[1];
        before = earlier.values.empty() ? now : target(earlier.values, earlier.motion, earlier.corners, aspect);
        after = later.values.empty() ? now : target(later.values, later.motion, later.corners, aspect);
        if (before && after && (*before != *now || *after != *now)) {
            moments = std::clamp(static_cast<int>(std::lround(values[Samples])), 1, PinProgram::MaximumMoments);
        }
    }
    const Corners from = cornersAt(values, From);
    std::vector<float> parameters{0.0F, filter, 0.0F};
    double longest = 1.0;
    bool still = true;
    for (int moment = 0; moment < moments; ++moment) {
        // The shutter is open around the frame, half before and half after it.
        const float t = moments == 1 ? 0.0F
                                     : ((static_cast<float>(moment) + 0.5F) / static_cast<float>(moments) - 0.5F) * values[Shutter] / 360.0F;
        const Corners to = moments == 1 ? *now : between(*before, *now, *after, t);
        const bool invert = values[Invert] > 0.5F;
        // Sampling goes from the output to the input.
        const std::optional<MotionMatrix> sampling = invert ? CornerGeometry::homography(from, to, aspect)
                                                            : CornerGeometry::homography(to, from, aspect);
        if (!sampling) {
            continue;
        }
        still = still && sampling->isIdentity();
        longest = std::max(longest, longestStep(*sampling, aspect));
        for (const double value : sampling->m) {
            parameters.push_back(static_cast<float>(value));
        }
    }
    const auto count = (parameters.size() - PinProgram::Matrices) / 9;
    if (count == 0) {
        return clear();
    }
    if (still) {
        return true; // nothing moves: no resampling
    }
    const double coarser = longest / EffectKernels::FootprintTaps;
    const int level = coarser <= 1.0 ? 0 : std::min(PinProgram::MaximumLevel, static_cast<int>(std::ceil(std::log2(coarser))));
    parameters[PinProgram::Moments] = static_cast<float>(count);
    parameters[PinProgram::Level] = static_cast<float>(level);
    bool added = chain->append({EffectKernel::Push, {}});
    for (int step = 0; step < level; ++step) {
        added = added && chain->append({EffectKernel::GlowDown, {}});
    }
    return added && chain->append({EffectKernel::CornerPin, std::move(parameters)});
}

} // namespace CornerPin
