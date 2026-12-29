#include "GradeKernels.h"

#include <algorithm>

namespace GradeProgram {

bool isValidCurves(const std::vector<float>& p) {
    if (p.size() < CurvesHeader) {
        return false;
    }
    const int bits = static_cast<int>(p[1]);
    std::size_t curves = 0;
    for (int curve = 0; curve < CurveCount; ++curve) {
        curves += static_cast<std::size_t>((bits >> curve) & 1);
    }
    return bits >= 0 && bits < (1 << CurveCount) && p.size() == CurvesHeader + curves * CurveSamples;
}

} // namespace GradeProgram

namespace EffectKernels {

namespace {

constexpr float Pi = 3.14159265358979F;
constexpr std::array<float, 3> Luma{0.2126F, 0.7152F, 0.0722F};

float lumaOf(const float* c) { return c[0] * Luma[0] + c[1] * Luma[1] + c[2] * Luma[2]; }

float smooth(float low, float high, float x) {
    const float t = std::clamp((x - low) / (high - low), 0.0F, 1.0F);
    return t * t * (3.0F - 2.0F * t);
}

// The curves of a pass, found once per pixel.
struct Curves {
    const std::vector<float>& p;
    std::array<std::size_t, GradeProgram::CurveCount> first{};

    explicit Curves(const std::vector<float>& parameters) : p(parameters) {
        const int bits = static_cast<int>(p[1]);
        std::size_t next = GradeProgram::CurvesHeader;
        for (int curve = 0; curve < GradeProgram::CurveCount; ++curve) {
            if ((bits >> curve) & 1) {
                first[static_cast<std::size_t>(curve)] = next;
                next += GradeProgram::CurveSamples;
            }
        }
    }
    bool has(std::size_t curve) const { return first[curve] != 0; }

    // On beyond 0..1 with the slope of the end.
    float tone(std::size_t curve, float x) const {
        const float at = x * static_cast<float>(GradeProgram::CurveSegments);
        const int left = at > 0.0F ? static_cast<int>(std::min(at, static_cast<float>(GradeProgram::CurveSegments - 1))) : 0;
        const std::size_t i = first[curve] + static_cast<std::size_t>(left);
        return p[i] + (p[i + 1] - p[i]) * (at - static_cast<float>(left));
    }
    // `neutral` where the curve is not there; the value of the end beyond 0..1.
    float value(std::size_t curve, float x, float neutral) const {
        return has(curve) ? tone(curve, std::clamp(x, 0.0F, 1.0F)) : neutral;
    }
};

float inRange(float x, float low, float high, float soft) {
    // The ends of the scale are open: there is more above 1 and below 0.
    const float rise = low <= 0.0F ? 1.0F : soft > 0.0F ? smooth(low - soft, low, x) : x >= low ? 1.0F : 0.0F;
    const float fall = high >= 1.0F ? 1.0F : soft > 0.0F ? 1.0F - smooth(high, high + soft, x) : x <= high ? 1.0F : 0.0F;
    return rise * fall;
}

} // namespace

GradeColor GradeColor::of(const float* c, bool aces) {
    GradeColor result;
    result.luma = lumaOf(c);
    result.a = c[0] - 0.5F * (c[1] + c[2]);
    result.b = 0.866025404F * (c[1] - c[2]);
    const float turn = result.a == 0.0F && result.b == 0.0F ? 0.0F : std::atan2(result.b, result.a) / (2.0F * Pi);
    result.hue = turn - std::floor(turn);
    result.chroma = std::clamp(std::sqrt(result.a * result.a + result.b * result.b) * (aces ? 2.0F : 1.0F), 0.0F, 1.0F);
    return result;
}

float GradeColor::hueWeight() const { return smooth(0.0F, GradeProgram::GreyChroma, chroma); }

void gradeCurves(const std::vector<float>& p, float* rgb) {
    const int code = static_cast<int>(p[0]);
    const Curves curves(p);
    float c[3] = {gradeCode(rgb[0], code), gradeCode(rgb[1], code), gradeCode(rgb[2], code)};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        if (curves.has(1 + channel)) {
            c[channel] = curves.tone(1 + channel, c[channel]);
        }
    }
    if (curves.has(0)) { // the same step on every channel: in ACEScct a gain
        const float luma = lumaOf(c);
        const float step = curves.tone(0, luma) - luma;
        for (float& channel : c) {
            channel += step;
        }
    }
    if (static_cast<int>(p[1]) >= 16) {
        const GradeColor color = GradeColor::of(c, code == 1);
        const float weight = color.hueWeight();
        const float turn = (curves.value(4, color.hue, 0.5F) - 0.5F) * 2.0F * Pi * weight;
        const float gain = (1.0F + (2.0F * curves.value(5, color.hue, 0.5F) - 1.0F) * weight) *
                           2.0F * curves.value(7, color.luma, 0.5F) * 2.0F * curves.value(8, color.chroma, 0.5F);
        const float luma = color.luma + (curves.value(6, color.hue, 0.5F) - 0.5F) * 0.5F * weight;
        const float cosine = std::cos(turn) * gain;
        const float sine = std::sin(turn) * gain;
        const float a = (color.a * cosine - color.b * sine) / 3.0F;
        const float b = (color.a * sine + color.b * cosine) * 0.577350269F;
        const float plane[3] = {2.0F * a, b - a, -a - b};
        const float base = luma - lumaOf(plane);
        for (std::size_t channel = 0; channel < 3; ++channel) {
            c[channel] = base + plane[channel];
        }
    }
    for (std::size_t channel = 0; channel < 3; ++channel) {
        rgb[channel] = gradeDecode(c[channel], code) + std::min(rgb[channel], 0.0F);
    }
}

Pixel gradeQualify(const std::vector<float>& p, const Pixel& pixel) {
    const int code = static_cast<int>(p[0]);
    const float c[3] = {gradeCode(pixel[0], code), gradeCode(pixel[1], code), gradeCode(pixel[2], code)};
    const GradeColor color = GradeColor::of(c, code == 1);
    float mask = 1.0F;
    if (p[10] > 0.5F) {
        const float away = color.hue - p[1] + 0.5F;
        const float distance = std::abs(away - std::floor(away) - 0.5F);
        const float near = p[3] > 0.0F ? 1.0F - smooth(p[2], p[2] + p[3], distance) : distance <= p[2] ? 1.0F : 0.0F;
        mask *= near * color.hueWeight();
    }
    if (p[11] > 0.5F) {
        mask *= inRange(color.chroma, p[4], p[5], p[6]);
    }
    if (p[12] > 0.5F) {
        mask *= inRange(color.luma, p[7], p[8], p[9]);
    }
    if (p[13] > 0.5F) {
        mask = 1.0F - mask;
    }
    return {mask, mask, mask, mask};
}

Pixel gradeSum(const Pixel& stage, const Pixel& input, const Pixel& sum) {
    return {sum[0] + (stage[0] - input[0]), sum[1] + (stage[1] - input[1]), sum[2] + (stage[2] - input[2]), sum[3]};
}

void gradeLut(const std::vector<float>& p, const QImage& table, float* rgb) {
    const int points = static_cast<int>(p[1]);
    const int columns = static_cast<int>(p[2]);
    const int code = static_cast<int>(p[3]);
    const int size = points > 0 ? points : static_cast<int>(p[5]);
    const auto entry = [&](int x, int y) { return reinterpret_cast<const float*>(table.constScanLine(y)) + x * 4; };
    int cell[3];
    float t[3];
    for (std::size_t c = 0; c < 3; ++c) {
        const float value = (gradeEncode(rgb[c], code) - p[6 + c]) / (p[9 + c] - p[6 + c]);
        const float at = (value > 0.0F ? std::min(value, 1.0F) : 0.0F) /* also of no number */ * static_cast<float>(size - 1);
        cell[c] = std::min(static_cast<int>(at), size - 2);
        t[c] = at - static_cast<float>(cell[c]);
    }
    float out[3];
    if (points == 0) {
        for (std::size_t c = 0; c < 3; ++c) {
            const float left = entry(cell[c], 0)[c];
            out[c] = left + (entry(cell[c] + 1, 0)[c] - left) * t[c];
        }
    } else {
        // Tetrahedral: along the axes from the largest share to the smallest.
        const auto at = [&](const int* step) {
            const int blue = cell[2] + step[2];
            return entry((blue % columns) * points + cell[0] + step[0], blue / columns * points + cell[1] + step[1]);
        };
        int order[3] = {0, 1, 2};
        std::stable_sort(std::begin(order), std::end(order), [&](int left, int right) { return t[left] > t[right]; });
        int step[3] = {0, 0, 0};
        const float* corner = at(step);
        std::copy(corner, corner + 3, out);
        for (const int axis : order) {
            step[axis] = 1;
            const float* next = at(step);
            for (std::size_t c = 0; c < 3; ++c) {
                out[c] += (next[c] - corner[c]) * t[axis];
            }
            corner = next;
        }
    }
    for (std::size_t c = 0; c < 3; ++c) {
        rgb[c] += (gradeDecode(out[c], code) - rgb[c]) * p[4];
    }
}

} // namespace EffectKernels
