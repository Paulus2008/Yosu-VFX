#pragma once

#include "KernelFrame.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

// Kernels of the Color page (GLSL: Shaders/Effects/grade.glsl). The working space
// is unbounded, so curves and the qualifier work on an even scale ("code"
// values): scene-linear values as ACEScct, any other working space as it is.
// Nothing is clamped: a curve goes on above 1 with the slope of its end, and what lies
// below 0 (colours outside the gamut), where ACEScct runs away, is kept apart and
// added again.
//
// Hue, chroma and luma of code values: luma with the Rec.709 weights, hue as the
// angle around the grey axis (0 = red, 1/3 = green, 2/3 = blue), chroma as the
// distance from it.
namespace GradeProgram {

// GradeCurves: code (0 as it is, 1 ACEScct), bits of the curves that are there, then
// CurveSamples values of each of them, in the order of GradeCurveKind.
inline constexpr std::size_t CurvesHeader = 2;
inline constexpr int CurveSegments = 256;
inline constexpr std::size_t CurveSamples = CurveSegments + 1;
inline constexpr int CurveCount = 9;

// GradeQualify: code, then per range low, high, softness (hue: middle, half
// width, softness), whether each range counts, invert. Writes a mask.
inline constexpr std::size_t QualifyFloats = 14;

// GradeSum: none. Current = a parallel stage, held top = what all of them get,
// below it = the sum so far, to which the change of this stage is added.

// Lut: slot, points per axis (0 = a table per channel), slices per row, code of the
// table (LutCode), amount, points of a table per channel, lowest and highest value
// (r g b each).
inline constexpr std::size_t LutFloats = 12;

// Chroma below which a pixel has no hue to speak of.
inline constexpr float GreyChroma = 0.04F;

bool isValidCurves(const std::vector<float>& parameters);

} // namespace GradeProgram

// The values a table of numbers expects.
enum class LutCode : int { Working = 0, AcesCct = 1, Gamma24 = 2 };

namespace EffectKernels {

// Working value <-> code value.
inline float gradeEncode(float value, int code) {
    if (code == 1) {
        return value <= 0.0078125F ? 10.5402377416545F * value + 0.0729055341958355F : (std::log2(value) + 9.72F) / 17.52F;
    }
    if (code == 2) {
        return value < 0.0F ? -std::pow(-value, 1.0F / 2.4F) : value > 0.0F ? std::pow(value, 1.0F / 2.4F) : 0.0F;
    }
    return value;
}
// Code value for curves and keys: of what is not below 0.
inline float gradeCode(float value, int code) { return gradeEncode(value > 0.0F ? value : 0.0F, code); }
inline float gradeDecode(float value, int code) {
    if (code == 1) {
        return value <= 0.155251141552511F ? (value - 0.0729055341958355F) / 10.5402377416545F : std::exp2(value * 17.52F - 9.72F);
    }
    if (code == 2) {
        return value < 0.0F ? -std::pow(-value, 2.4F) : value > 0.0F ? std::pow(value, 2.4F) : 0.0F;
    }
    return value;
}

// Code values as hue 0..1, chroma 0..1 and luma.
struct GradeColor {
    float a = 0.0F; // the plane across the grey axis
    float b = 0.0F;
    float hue = 0.0F;
    float chroma = 0.0F;
    float luma = 0.0F;

    static GradeColor of(const float* code, bool aces);
    // 0 for grey, 1 where the hue counts.
    float hueWeight() const;
};

void gradeCurves(const std::vector<float>& p, float* rgb);
Pixel gradeQualify(const std::vector<float>& p, const Pixel& pixel);
Pixel gradeSum(const Pixel& stage, const Pixel& input, const Pixel& sum);
void gradeLut(const std::vector<float>& p, const QImage& table, float* rgb);

} // namespace EffectKernels
