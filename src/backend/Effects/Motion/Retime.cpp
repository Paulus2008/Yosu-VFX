#include "Retime.h"

#include "backend/Effects/Stack/EffectStack.h"

#include <algorithm>
#include <cmath>

OpticalFlow::Settings MotionValues::flowSettings(const float* values) {
    OpticalFlow::Settings settings;
    settings.level = static_cast<int>(std::lround(values[Resolution]));
    settings.smoothness = values[Smoothness];
    settings.warps = static_cast<int>(std::lround(values[Warps]));
    return settings;
}

double Retime::positionAt(const EffectInstance& node, std::int64_t frame) {
    using namespace MotionValues;
    const std::vector<float> values = node.valuesAt(frame);
    if (static_cast<int>(std::lround(values[Timing])) == static_cast<int>(RetimeTiming::Frame)) {
        return std::max(static_cast<double>(values[Source]), 0.0);
    }
    const auto start = static_cast<std::int64_t>(std::lround(values[Start]));
    if (frame <= start) {
        return static_cast<double>(frame);
    }
    const auto from = static_cast<double>(start);
    const auto to = static_cast<double>(frame);
    const KeyframeTrack* track = node.animation.track(Speed);
    if (!track || track->isEmpty()) {
        return from + 0.01 * static_cast<double>(values[Speed]) * (to - from);
    }
    // Constant before the first key and after the last; between them the speed of
    // the middle of every frame.
    const auto speed = [track](double at) { return 0.01 * std::max(static_cast<double>(track->sample(at)), 0.0); };
    const auto first = std::clamp(static_cast<double>(track->keys().front().frame), from, to);
    const auto last = std::clamp(static_cast<double>(track->keys().back().frame), first, to);
    double position = from + speed(first) * (first - from) + speed(last) * (to - last);
    for (double at = first; at < last; at += 1.0) {
        position += speed(at + 0.5);
    }
    return position;
}

std::int64_t Retime::heldFrame(const float* values, std::int64_t frame) {
    const std::int64_t held = std::llround(values[MotionValues::HeldFrame]);
    const std::int64_t every = std::llround(values[MotionValues::Every]);
    return every <= 0 || frame <= held ? held : frame - (frame - held) % every;
}

Retime::Moment Retime::momentAt(double position, double footageRate, double timelineRate) {
    constexpr double Exact = 1e-3; // of a frame: no picture of its own
    if (!std::isfinite(position) || position <= 0.0) {
        return {};
    }
    position = std::min(position, 1e9);
    const double frames = footageRate > 0.0 && footageRate < timelineRate ? timelineRate / footageRate : 1.0; // per picture
    const double picture = position / frames;
    double whole = std::floor(picture);
    double part = picture - whole;
    if (part > 1.0 - Exact) {
        whole += 1.0;
        part = 0.0;
    }
    const auto frameOf = [frames](double index) { return static_cast<std::int64_t>(std::ceil(index * frames - 1e-6)); };
    return {frameOf(whole), frameOf(whole + 1.0), part < Exact ? 0.0F : static_cast<float>(part)};
}
