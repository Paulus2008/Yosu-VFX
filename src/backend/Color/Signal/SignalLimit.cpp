#include "SignalLimit.h"

#include <QCoreApplication>

#include <algorithm>
#include <cmath>

namespace {

constexpr float KneeShare = 0.9F;
constexpr const char* Ids[SignalLimits] = {"off", "rec709-100ire", "rec2020-100ire", "rec709-1000nits", "rec2020-1000nits"};

void transform(const VideoSignal::Matrix& m, float* v) {
    const float r = v[0];
    const float g = v[1];
    const float b = v[2];
    v[0] = m[0] * r + m[1] * g + m[2] * b;
    v[1] = m[3] * r + m[4] * g + m[5] * b;
    v[2] = m[6] * r + m[7] * g + m[8] * b;
}

// Up to `knee` as it is, then towards 1 (of `limit`) and never beyond.
float rolledOff(float value, float knee, float limit) {
    return value <= knee ? value : knee + (limit - knee) * (1.0F - std::exp(-(value - knee) / (limit - knee)));
}

// Towards the grey of its light until no channel is below 0. Only what is above 0 counts for the grey:
// a pure bright red has so much less than no green that it would come out black.
void insideGamut(float* v, const VideoSignal::Weights& weights) {
    const float light[3] = {std::max(v[0], 0.0F), std::max(v[1], 0.0F), std::max(v[2], 0.0F)};
    const float grey = weights.luma(light);
    const float lowest = std::min({v[0], v[1], v[2]});
    if (grey <= 0.0F) {
        v[0] = v[1] = v[2] = 0.0F;
        return;
    }
    const float distance = (grey - lowest) / grey; // 1 = on the edge
    if (distance > KneeShare) {
        const float scale = rolledOff(distance, KneeShare, 1.0F) / distance;
        for (int c = 0; c < 3; ++c) {
            v[c] = grey + (v[c] - grey) * scale;
        }
    }
}

} // namespace

SignalLimiter SignalLimiter::of(SignalLimit limit, const VideoSignal& output) {
    SignalLimiter result;
    if (limit == SignalLimit::Off) {
        return result;
    }
    const bool narrow = limit == SignalLimit::Rec709Ire100 || limit == SignalLimit::Rec709Nits1000;
    const bool nits = limit == SignalLimit::Rec709Nits1000 || limit == SignalLimit::Rec2020Nits1000;
    result.mode = narrow && output.primaries == SignalPrimaries::Rec2020 ? Rec709OfRec2020
                  : narrow && output.primaries == SignalPrimaries::P3D65 ? Rec709OfP3
                                                                         : Own;
    if (output.isWide()) {
        result.mode += WideWeights;
    }
    result.transfer = static_cast<std::int32_t>(output.transfer);
    // 1000 nits are more than an SDR signal can say: its white then.
    result.ceiling = nits ? std::min(1.0F, output.fromLight(1000.0F / VideoSignal::WhiteNits)) : 1.0F;
    result.knee = KneeShare * result.ceiling;
    return result;
}

void SignalLimiter::apply(float* rgb) const {
    if (mode == None) {
        return;
    }
    static const VideoSignal::Matrix fromWide = VideoSignal::between(SignalPrimaries::Rec2020, SignalPrimaries::Rec709);
    static const VideoSignal::Matrix toWide = VideoSignal::between(SignalPrimaries::Rec709, SignalPrimaries::Rec2020);
    static const VideoSignal::Matrix fromP3 = VideoSignal::between(SignalPrimaries::P3D65, SignalPrimaries::Rec709);
    static const VideoSignal::Matrix toP3 = VideoSignal::between(SignalPrimaries::Rec709, SignalPrimaries::P3D65);
    for (int c = 0; c < 3; ++c) {
        rgb[c] = std::isnan(rgb[c]) ? 0.0F : std::clamp(rgb[c], -65504.0F, 65504.0F); // infinitely bright is white, not black
    }
    const int gamut = mode % WideWeights;
    if (gamut == Own) {
        insideGamut(rgb, mode >= WideWeights ? VideoSignal::Weights{0.2627F, 0.0593F} : VideoSignal::Weights());
    } else {
        const auto kind = static_cast<SignalTransfer>(transfer);
        for (int c = 0; c < 3; ++c) {
            rgb[c] = VideoSignal::decode(kind, rgb[c]);
        }
        transform(gamut == Rec709OfRec2020 ? fromWide : fromP3, rgb);
        insideGamut(rgb, VideoSignal::Weights());
        transform(gamut == Rec709OfRec2020 ? toWide : toP3, rgb);
        for (int c = 0; c < 3; ++c) {
            rgb[c] = VideoSignal::encode(kind, std::max(rgb[c], 0.0F));
        }
    }
    const float highest = std::max({rgb[0], rgb[1], rgb[2]});
    const float scale = highest > knee ? rolledOff(highest, knee, ceiling) / highest : 1.0F;
    for (int c = 0; c < 3; ++c) {
        rgb[c] = std::clamp(rgb[c] * scale, 0.0F, ceiling);
    }
}

QString signalLimitId(SignalLimit limit) { return QLatin1String(Ids[static_cast<int>(limit)]); }

SignalLimit signalLimitFromId(const QString& id) {
    for (int i = 0; i < SignalLimits; ++i) {
        if (id == QLatin1String(Ids[i])) {
            return static_cast<SignalLimit>(i);
        }
    }
    return SignalLimit::Off;
}

QString signalLimitLabel(SignalLimit limit) {
    const auto text = [](const char* source) { return QCoreApplication::translate("SignalLimit", source); };
    switch (limit) {
    case SignalLimit::Off: return text("Legalizer off");
    case SignalLimit::Rec709Ire100: return text("Rec.709, 100 IRE");
    case SignalLimit::Rec2020Ire100: return text("Rec.2020, 100 IRE");
    case SignalLimit::Rec709Nits1000: return text("Rec.709 gamut, 1000 nits");
    case SignalLimit::Rec2020Nits1000: return text("Rec.2020, 1000 nits");
    }
    return {};
}
