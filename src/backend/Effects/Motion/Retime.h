#pragma once

#include "backend/Effects/Kernels/OpticalFlow.h"

#include <cstdint>

struct EffectInstance;

// The motion nodes of the catalog (Library/MotionEffects.cpp): their values, and
// which frames a Retime reads.
namespace MotionValues {

inline const QString Flow = QStringLiteral("motion.flow");
inline const QString RetimeNode = QStringLiteral("motion.retime");

inline const QString FrameHold = QStringLiteral("motion.framehold");
inline const QString TimeOffset = QStringLiteral("motion.timeoffset");

enum HoldIndex : int { HeldFrame = 0, Every = 1 };
enum FlowIndex : int { Resolution = 0, Smoothness = 1, Warps = 2, Occlusion = 3 };
enum RetimeIndex : int {
    Timing = 0, // RetimeTiming
    Speed = 1,  // percent
    Start = 2,  // the frame from which on the speed counts
    Source = 3, // the frame that is shown
    Rate = 4,   // pictures per second in the footage, 0 = one per frame
    FlowStart = 5, // the values of a Flow
    Suppression = 9,
    Fallback = 10
};
enum class RetimeTiming : int { Speed = 0, Frame = 1 };

OpticalFlow::Settings flowSettings(const float* values);

} // namespace MotionValues

namespace Retime {

// Between which two frames of its input a node is, and how far.
struct Moment {
    std::int64_t first = 0;
    std::int64_t second = 0;
    float part = 0.0F; // 0 = the first alone

    bool isFrame() const noexcept { return part <= 0.0F; }
    std::int64_t nearest() const noexcept { return part < 0.5F ? first : second; }
};

// The place in its input that `node` shows at `frame`: what its speed, keys
// included, adds up to since the start frame, or its Source Frame itself.
double positionAt(const EffectInstance& node, std::int64_t frame);

// The frame a Frame Hold (`values`) shows at `frame`: always the held one, or from
// there on every so many frames the next.
std::int64_t heldFrame(const float* values, std::int64_t frame);

// `position` in frames of a timeline of `timelineRate`. Footage with fewer pictures
// a second (`footageRate`; 0 = as many) repeats them: the moment lies between the
// frames where one and the next picture show first.
Moment momentAt(double position, double footageRate, double timelineRate);

} // namespace Retime
