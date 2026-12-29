#include "SignalMapping.h"

#include <algorithm>

namespace {

using Color = std::array<float, 3>;

Color multiplied(const VideoSignal::Matrix& m, const Color& v) {
    return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2], m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}

// BT.2390: light above the knee rolls off to `target`, all below stays (1.0 = 100 nits).
float rolledOff(float light, float source, float target) {
    const float top = VideoSignal::encode(SignalTransfer::Pq, source);
    const float limit = VideoSignal::encode(SignalTransfer::Pq, target) / top;
    const float knee = 1.5F * limit - 0.5F;
    const float value = std::min(VideoSignal::encode(SignalTransfer::Pq, light) / top, 1.0F);
    if (value <= knee) {
        return light;
    }
    const float t = (value - knee) / (1.0F - knee);
    const float t2 = t * t;
    const float t3 = t2 * t;
    const float rolled = (2.0F * t3 - 3.0F * t2 + 1.0F) * knee + (t3 - 2.0F * t2 + t) * (1.0F - knee) + (3.0F * t2 - 2.0F * t3) * limit;
    return VideoSignal::decode(SignalTransfer::Pq, rolled * top);
}

} // namespace

SignalMapping SignalMapping::between(const VideoSignal& from, float sourcePeakNits, const VideoSignal& to) {
    SignalMapping mapping;
    mapping.from = from;
    mapping.to = to;
    mapping.converts = from != to && (from.isHdr() || to.isHdr());
    mapping.sourcePeakNits = from.isHdr() ? sourcePeakNits : SdrPeakNits;
    mapping.targetPeakNits = to.isHdr() ? std::max(mapping.sourcePeakNits, SdrPeakNits) : SdrPeakNits;
    mapping.primaries = VideoSignal::between(from.primaries, to.primaries);
    return mapping;
}

std::array<float, 3> SignalMapping::apply(std::array<float, 3> code) const {
    if (!converts) {
        return code;
    }
    for (float& value : code) {
        value = from.toLight(value);
    }
    Color light = multiplied(primaries, code);
    // A colour the screen does not have goes towards its grey, until it has it.
    const float least = std::min({light[0], light[1], light[2]});
    if (least < 0.0F) {
        const float grey = std::max(to.weights().luma(light.data()), 0.0F);
        const float share = grey / std::max(grey - least, 1.0e-9F);
        for (float& value : light) {
            value = std::max(grey + (value - grey) * share, 0.0F);
        }
    }
    const float most = std::max({light[0], light[1], light[2]});
    if (targetPeakNits < sourcePeakNits && most > 0.0F) {
        const float gain = rolledOff(most, sourcePeakNits / VideoSignal::WhiteNits, targetPeakNits / VideoSignal::WhiteNits) / most;
        for (float& value : light) {
            value *= gain;
        }
    }
    for (float& value : light) {
        value = to.fromLight(value);
    }
    return light;
}

std::array<float, 3> SignalMapping::interfaceColor(std::array<float, 3> srgb) const {
    if (!to.isHdr()) {
        return srgb;
    }
    for (float& value : srgb) {
        value = VideoSignal::decode(SignalTransfer::Srgb, value) * InterfaceNits / VideoSignal::WhiteNits;
    }
    Color light = multiplied(VideoSignal::between(SignalPrimaries::Rec709, to.primaries), srgb);
    for (float& value : light) {
        value = to.fromLight(value);
    }
    return light;
}
