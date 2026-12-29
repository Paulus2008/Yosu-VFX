#pragma once

#include "backend/Effects/Stack/EffectChain.h"

#include <QJsonObject>

#include <array>

// The HSL qualifier of a grade stage: which colours it changes. Hue, saturation
// and luma are those of Kernels/GradeKernels.h (0..1, on an even scale). The key
// is made from a denoised picture, cleaned and blurred.
struct GradeQualifier {
    struct Range {
        bool on = true;
        float low = 0.0F;
        float high = 1.0F;
        float soft = 0.05F;
        bool operator==(const Range& o) const { return on == o.on && low == o.low && high == o.high && soft == o.soft; }
    };

    bool enabled = false;
    // Hue: around the middle, half as wide as `hueWidth`.
    bool hueOn = true;
    float hue = 0.0F;
    float hueWidth = 0.15F;
    float hueSoft = 0.05F;
    Range saturation{true, 0.05F, 1.0F, 0.05F};
    Range luma{true, 0.0F, 1.0F, 0.05F};
    bool invert = false;
    float denoise = 0.0F;    // px of the picture the key is made of
    float cleanBlack = 0.0F; // 0..1: a key below becomes nothing
    float cleanWhite = 0.0F; // 0..1: a key above 1 - this becomes full
    float blur = 0.0F;       // px of the key

    // Whether a key says more than "everything".
    bool isActive() const { return enabled && (hueOn || saturation.on || luma.on); }

    // Current picture -> its key (a mask). `scale`: pixels per px of the timeline.
    void append(EffectChain* chain, bool linear, float scale) const;

    // Ranges around the colours that were picked (working space values): the
    // first one or, with `add`, wide enough for these as well.
    void pick(const std::vector<std::array<float, 3>>& colours, bool linear, bool add);

    // What a key holds: all that is a number. Hue is the first one.
    std::vector<float> values() const;
    void setValues(const std::vector<float>& values);

    QJsonObject toJson() const;
    static GradeQualifier fromJson(const QJsonObject& object);

    bool operator==(const GradeQualifier& o) const {
        return enabled == o.enabled && hueOn == o.hueOn && hue == o.hue && hueWidth == o.hueWidth && hueSoft == o.hueSoft &&
               saturation == o.saturation && luma == o.luma && invert == o.invert && denoise == o.denoise && cleanBlack == o.cleanBlack &&
               cleanWhite == o.cleanWhite && blur == o.blur;
    }
    bool operator!=(const GradeQualifier& o) const { return !(*this == o); }
};
