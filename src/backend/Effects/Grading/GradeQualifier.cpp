#include "GradeQualifier.h"

#include "backend/Effects/Kernels/GradeKernels.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float MaximumPixels = 200.0F;

float limited(const QJsonObject& object, const char* id, float fallback, float low, float high) {
    const auto value = static_cast<float>(object.value(QLatin1String(id)).toDouble(static_cast<double>(fallback)));
    return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
}

QJsonObject rangeToJson(const GradeQualifier::Range& range) {
    return {{QStringLiteral("on"), range.on}, {QStringLiteral("low"), static_cast<double>(range.low)},
            {QStringLiteral("high"), static_cast<double>(range.high)}, {QStringLiteral("soft"), static_cast<double>(range.soft)}};
}

GradeQualifier::Range rangeFromJson(const QJsonObject& object, const GradeQualifier::Range& fallback) {
    GradeQualifier::Range range{object.value(QStringLiteral("on")).toBool(fallback.on), limited(object, "low", fallback.low, 0.0F, 1.0F),
                                limited(object, "high", fallback.high, 0.0F, 1.0F), limited(object, "soft", fallback.soft, 0.0F, 1.0F)};
    range.high = std::max(range.high, range.low);
    return range;
}

// Hue `value` as the nearest to `middle`, -0.5 .. 0.5 away.
float away(float value, float middle) {
    const float distance = value - middle + 0.5F;
    return distance - std::floor(distance) - 0.5F;
}

} // namespace

void GradeQualifier::append(EffectChain* chain, bool linear, float scale) const {
    chain->appendGaussian(denoise * scale);
    const auto flag = [](bool on) { return on ? 1.0F : 0.0F; };
    chain->append({EffectKernel::GradeQualify,
                   {flag(linear), hue, 0.5F * hueWidth, hueSoft, saturation.low, saturation.high, saturation.soft, luma.low, luma.high,
                    luma.soft, flag(hueOn), flag(saturation.on), flag(luma.on), flag(invert)}});
    if (cleanBlack > 0.0F || cleanWhite > 0.0F) {
        const float low = std::min(cleanBlack, 0.99F);
        chain->append({EffectKernel::MatteLevels, {low, std::max(1.0F - cleanWhite, low + 0.01F)}});
    }
    chain->appendGaussian(blur * scale);
}

void GradeQualifier::pick(const std::vector<std::array<float, 3>>& colours, bool linear, bool add) {
    if (colours.empty()) {
        return;
    }
    // A single spot is widened a little: what is meant is the surface around it.
    constexpr float HueMargin = 0.03F;
    constexpr float Margin = 0.08F;
    const auto measured = [linear](const std::array<float, 3>& rgb) {
        const int scale = linear ? 1 : 0;
        const float code[3] = {EffectKernels::gradeCode(rgb[0], scale), EffectKernels::gradeCode(rgb[1], scale),
                               EffectKernels::gradeCode(rgb[2], scale)};
        return EffectKernels::GradeColor::of(code, linear);
    };
    if (!add || !enabled) {
        const EffectKernels::GradeColor first = measured(colours.front());
        const float chroma = first.chroma;
        const float level = std::clamp(first.luma, 0.0F, 1.0F);
        hue = first.hue;
        hueWidth = 2.0F * HueMargin;
        // A grey has no hue: the key is one of brightness.
        hueOn = chroma > GradeProgram::GreyChroma;
        saturation = {true, std::max(0.0F, chroma - Margin), std::min(1.0F, chroma + Margin), saturation.soft};
        luma = {true, std::max(0.0F, level - 2.0F * Margin), std::min(1.0F, level + 2.0F * Margin), luma.soft};
        enabled = true;
    }
    for (const std::array<float, 3>& rgb : colours) {
        const EffectKernels::GradeColor color = measured(rgb);
        if (color.chroma > GradeProgram::GreyChroma && hueOn) {
            const float distance = away(color.hue, hue);
            const float low = std::min(-0.5F * hueWidth, distance - HueMargin);
            const float high = std::max(0.5F * hueWidth, distance + HueMargin);
            const float middle = hue + 0.5F * (low + high);
            hue = middle - std::floor(middle);
            hueWidth = std::min(1.0F, high - low);
        }
        const auto widen = [](Range* range, float value) {
            range->low = std::max(0.0F, std::min(range->low, value - 0.5F * Margin));
            range->high = std::min(1.0F, std::max(range->high, value + 0.5F * Margin));
        };
        widen(&saturation, color.chroma);
        widen(&luma, std::clamp(color.luma, 0.0F, 1.0F));
    }
}

std::vector<float> GradeQualifier::values() const {
    return {hue, hueWidth, hueSoft, saturation.low, saturation.high, saturation.soft, luma.low, luma.high, luma.soft, denoise, cleanBlack, cleanWhite, blur};
}

void GradeQualifier::setValues(const std::vector<float>& values) {
    std::size_t at = 0;
    for (float* number : {&hue, &hueWidth, &hueSoft, &saturation.low, &saturation.high, &saturation.soft, &luma.low, &luma.high, &luma.soft, &denoise, &cleanBlack,
                          &cleanWhite, &blur}) {
        const bool pixels = number == &denoise || number == &blur;
        *number = at < values.size() ? std::clamp(values[at], 0.0F, pixels ? MaximumPixels : 1.0F) : *number;
        ++at;
    }
}

QJsonObject GradeQualifier::toJson() const {
    const auto number = [](float value) { return static_cast<double>(value); };
    return {{QStringLiteral("enabled"), enabled}, {QStringLiteral("hueOn"), hueOn}, {QStringLiteral("hue"), number(hue)},
            {QStringLiteral("hueWidth"), number(hueWidth)}, {QStringLiteral("hueSoft"), number(hueSoft)},
            {QStringLiteral("saturation"), rangeToJson(saturation)}, {QStringLiteral("luma"), rangeToJson(luma)},
            {QStringLiteral("invert"), invert}, {QStringLiteral("denoise"), number(denoise)},
            {QStringLiteral("cleanBlack"), number(cleanBlack)}, {QStringLiteral("cleanWhite"), number(cleanWhite)},
            {QStringLiteral("blur"), number(blur)}};
}

GradeQualifier GradeQualifier::fromJson(const QJsonObject& object) {
    GradeQualifier q;
    q.enabled = object.value(QStringLiteral("enabled")).toBool();
    q.hueOn = object.value(QStringLiteral("hueOn")).toBool(q.hueOn);
    q.hue = limited(object, "hue", q.hue, 0.0F, 1.0F);
    q.hueWidth = limited(object, "hueWidth", q.hueWidth, 0.0F, 1.0F);
    q.hueSoft = limited(object, "hueSoft", q.hueSoft, 0.0F, 0.5F);
    q.saturation = rangeFromJson(object.value(QStringLiteral("saturation")).toObject(), q.saturation);
    q.luma = rangeFromJson(object.value(QStringLiteral("luma")).toObject(), q.luma);
    q.invert = object.value(QStringLiteral("invert")).toBool();
    q.denoise = limited(object, "denoise", 0.0F, 0.0F, MaximumPixels);
    q.cleanBlack = limited(object, "cleanBlack", 0.0F, 0.0F, 1.0F);
    q.cleanWhite = limited(object, "cleanWhite", 0.0F, 0.0F, 1.0F);
    q.blur = limited(object, "blur", 0.0F, 0.0F, MaximumPixels);
    return q;
}
