#pragma once

#include "VideoSignal.h"

#include <QStringList>

// The broadcast legalizer: the last step on the code values of the output. Colours
// outside the gamut lose saturation until they are in it, highlights roll off below
// the ceiling and keep their hue; what is legal already stays as it is, up to a
// soft knee.
enum class SignalLimit {
    Off,
    Rec709Ire100,
    Rec2020Ire100,
    Rec709Nits1000,
    Rec2020Nits1000
};

struct SignalLimiter {
    // Which gamut, as the shader (video_export.comp) knows it.
    enum Gamut { None = 0, Own = 1, Rec709OfRec2020 = 2, Rec709OfP3 = 3 };
    static constexpr int WideWeights = 4; // added: Y' of Rec.2020

    std::int32_t mode = None; // None: nothing to do
    std::int32_t transfer = 0;
    float ceiling = 1.0F; // code value nothing passes
    float knee = 0.9F;    // where the roll-off begins

    static SignalLimiter of(SignalLimit limit, const VideoSignal& output);
    bool isActive() const { return mode != None; }
    void apply(float* rgb) const;

    bool operator==(const SignalLimiter& o) const { return mode == o.mode && transfer == o.transfer && ceiling == o.ceiling && knee == o.knee; }
};

// Order of the enum; for menus and files.
QString signalLimitId(SignalLimit limit);
SignalLimit signalLimitFromId(const QString& id);
QString signalLimitLabel(SignalLimit limit);
constexpr int SignalLimits = 5;
