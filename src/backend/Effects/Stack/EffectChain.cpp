#include "EffectChain.h"

#include "backend/Effects/Grading/WorkingEffectOps.h"
#include "backend/Effects/Kernels/DefocusKernels.h"
#include "backend/Effects/Kernels/PaintKernel.h"
#include "backend/Effects/Roto/PaintProgram.h"
#include "backend/Effects/Kernels/GlowKernels.h"
#include "backend/Effects/Kernels/GradeKernels.h"
#include "backend/Effects/Kernels/KeyingKernels.h"
#include "backend/Effects/Kernels/MaskKernels.h"
#include "backend/Effects/Kernels/MaskOffset.h"
#include "backend/Effects/Kernels/MaskPathProgram.h"
#include "backend/Effects/Kernels/MergeKernel.h"
#include "backend/Effects/Kernels/OpticalFlow.h"
#include "backend/Effects/Kernels/PixelMathKernel.h"
#include "backend/Effects/Kernels/SamplingKernels.h"
#include "backend/Deep/DeepRecipe.h"
#include "backend/OpenFx/OfxRecipe.h"
#include "backend/Effects/Kernels/WarpKernels.h"
#include "backend/Effects/Warp/WarpProgram.h"
#include "MathCurve.h"
#include "MatteRequest.h"
#include "PlateRequest.h"
#include "backend/Scene3D/Graph/SceneLayers.h"
#include "backend/Scene3D/Model/Hash64.h"
#include "backend/Text/TextProgram.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

// CPU reference of Shaders/working_effects.comp; merge, glow, mask and pixel
// math kernels are in Effects/Kernels. Every kernel mirrors the
// shader line by line (same order of operations, float math), so the tests
// can compare both within float rounding.

namespace {

using namespace EffectKernels;

float signedPow(float value, float power) {
    const float magnitude = std::pow(std::abs(value), power);
    return value < 0.0F ? -magnitude : (value > 0.0F ? magnitude : 0.0F);
}

void colorOps(const std::vector<float>& p, float* rgb) {
    const int count = static_cast<int>(p.empty() ? 0.0F : p[0]);
    for (int op = 0; op < count; ++op) {
        const std::size_t base = 1 + static_cast<std::size_t>(op) * WorkingEffectOps::FloatsPerOp;
        if (base + WorkingEffectOps::FloatsPerOp > p.size()) {
            return;
        }
        const int type = static_cast<int>(p[base]);
        if (type == 1) {
            const float gain = std::exp2(p[base + 1]);
            for (int c = 0; c < 3; ++c) {
                rgb[c] *= gain;
            }
        } else if (type == 2) {
            const float pivot = p[base + 2];
            for (int c = 0; c < 3; ++c) {
                rgb[c] = pivot * signedPow(rgb[c] / pivot, p[base + 1]);
            }
        } else if (type == 3) {
            const float luma = rgb[0] * p[base + 2] + rgb[1] * p[base + 3] + rgb[2] * p[base + 4];
            for (int c = 0; c < 3; ++c) {
                rgb[c] = luma + (rgb[c] - luma) * p[base + 1];
            }
        } else if (type == 4) {
            for (int c = 0; c < 3; ++c) {
                const auto i = static_cast<std::size_t>(c);
                rgb[c] = signedPow(rgb[c] * p[base + 1 + i] + p[base + 4 + i], p[base + 7 + i]);
            }
        } else if (type == 5) { // soft clip: knee, ceiling
            const float knee = p[base + 1];
            const float range = std::max(p[base + 2] - knee, 1e-6F);
            for (int c = 0; c < 3; ++c) {
                if (rgb[c] > knee) {
                    rgb[c] = knee + range * (1.0F - std::exp(-(rgb[c] - knee) / range));
                }
            }
        }
    }
}

Pixel blur(const Frame& source, const std::vector<float>& p, int x, int y, int dx, int dy) {
    const float sigma = std::max(p[0], 1e-3F);
    const int step = std::max(1, static_cast<int>(p[2]));
    const int taps = (static_cast<int>(p[1]) + step - 1) / step;
    std::array<float, 4> sum{};
    float weightSum = 0.0F;
    for (int tap = -taps; tap <= taps; ++tap) {
        const int offset = tap * step;
        const float weight =
            std::exp(-static_cast<float>(offset * offset) / (2.0F * sigma * sigma));
        const Pixel texel = p[3] > 0.5F ? source.fetchBorder(x + dx * offset, y + dy * offset)
                                        : source.fetch(x + dx * offset, y + dy * offset);
        for (int c = 0; c < 3; ++c) {
            sum[static_cast<std::size_t>(c)] += weight * (texel[static_cast<std::size_t>(c)] * texel[3]);
        }
        sum[3] += weight * texel[3];
        weightSum += weight;
    }
    Pixel result{};
    for (int c = 0; c < 3; ++c) {
        result[static_cast<std::size_t>(c)] =
            sum[3] > 0.0F ? sum[static_cast<std::size_t>(c)] / sum[3] : 0.0F;
    }
    result[3] = sum[3] / weightSum;
    return result;
}

Pixel sharpen(const Frame& source, const std::vector<float>& p, int x, int y) {
    const int distance = std::max(1, static_cast<int>(p[1] + 0.5F));
    const Pixel& centre = source.fetch(x, y);
    Pixel result = centre;
    for (std::size_t c = 0; c < 3; ++c) {
        const float neighbours = (source.fetch(x + distance, y)[c] + source.fetch(x - distance, y)[c] +
                                  source.fetch(x, y + distance)[c] + source.fetch(x, y - distance)[c]) *
                                 0.25F;
        result[c] = centre[c] + p[0] * (centre[c] - neighbours);
    }
    return result;
}

void vignette(const std::vector<float>& p, int width, int height, int x, int y, float* rgb) {
    const float* format = p.data() + VignetteFormat;
    const float qx = ((static_cast<float>(x) + 0.5F) / static_cast<float>(width) - format[0]) / format[2] * 2.0F - 1.0F;
    const float qy = ((static_cast<float>(y) + 0.5F) / static_cast<float>(height) - format[1]) / format[3] * 2.0F - 1.0F;
    const float softness = std::max(p[2], 1e-3F);
    const float t = std::clamp((std::sqrt(qx * qx + qy * qy) - p[1]) / softness, 0.0F, 1.0F);
    const float falloff = t * t * (3.0F - 2.0F * t);
    for (int c = 0; c < 3; ++c) {
        rgb[c] *= 1.0F - p[0] * falloff;
    }
}

void overlay(const std::vector<float>& p, float* rgb) {
    const float opacity = p[3];
    const int mode = static_cast<int>(p[4] + 0.5F);
    for (int c = 0; c < 3; ++c) {
        const float color = p[static_cast<std::size_t>(c)];
        if (mode == 3) {
            rgb[c] = rgb[c] + color * opacity;
            continue;
        }
        float blended = color;
        if (mode == 1) {
            blended = rgb[c] * color;
        } else if (mode == 2) {
            blended = 1.0F - (1.0F - rgb[c]) * (1.0F - color);
        }
        rgb[c] = rgb[c] * (1.0F - opacity) + blended * opacity;
    }
}

std::uint32_t hash(std::uint32_t state) {
    const std::uint32_t value = state * 747796405U + 2891336453U;
    const std::uint32_t word = ((value >> ((value >> 28U) + 4U)) ^ value) * 277803737U;
    return (word >> 22U) ^ word;
}

void grain(const std::vector<float>& p, int x, int y, float* rgb) {
    const float cell = std::max(p[1], 1.0F);
    const auto ix = static_cast<std::uint32_t>(std::floor(static_cast<float>(x) / cell));
    const auto iy = static_cast<std::uint32_t>(std::floor(static_cast<float>(y) / cell));
    const auto seed = static_cast<std::uint32_t>(p[2]);
    const std::uint32_t value = hash((ix * 73856093U) ^ (iy * 19349663U) ^ (seed * 83492791U));
    const float noise = static_cast<float>(value >> 8U) * (1.0F / 16777216.0F);
    for (int c = 0; c < 3; ++c) {
        rgb[c] *= 1.0F + p[0] * (2.0F * noise - 1.0F);
    }
}

void monochrome(const std::vector<float>& p, float* rgb) {
    const float amount = p[0];
    const float luma = rgb[0] * p[1] + rgb[1] * p[2] + rgb[2] * p[3];
    for (int c = 0; c < 3; ++c) {
        rgb[c] = rgb[c] * (1.0F - amount) + luma * p[4 + static_cast<std::size_t>(c)] * amount;
    }
}

// Crop and opacity of a clip: a side at the edge of the picture stays sharp.
float layerMask(const std::vector<float>& p, int width, int height, int x, int y) {
    const auto w = static_cast<float>(width);
    const auto h = static_cast<float>(height);
    const float down = p[4] * h;
    const float across = down * p[6];
    const auto side = [](float inside, float soft, bool cut) {
        return !cut ? 1.0F : std::clamp(soft > 0.0F ? inside / soft + 0.5F : inside + 0.5F, 0.0F, 1.0F);
    };
    const float px = static_cast<float>(x) + 0.5F;
    const float py = static_cast<float>(y) + 0.5F;
    return side(px - p[0] * w, across, p[0] > 0.0F) * side(py - p[1] * h, down, p[1] > 0.0F) *
           side(p[2] * w - px, across, p[2] < 1.0F) * side(p[3] * h - py, down, p[3] < 1.0F) * p[5];
}

// Minimum parameter count per kernel; shorter passes are rejected.
std::size_t requiredFloats(EffectKernel kernel) {
    switch (kernel) {
    case EffectKernel::ColorOps: return 1;
    case EffectKernel::Sharpen: return 2;
    case EffectKernel::BlurHorizontal:
    case EffectKernel::BlurVertical:
    case EffectKernel::Vignette:
    case EffectKernel::Grain: return 3;
    case EffectKernel::Overlay: return 5;
    case EffectKernel::Monochrome: return 7;
    case EffectKernel::GlowExtract: return GlowKneeCurve + MathCurve::HeaderFloats;
    case EffectKernel::LayerMask: return 7;
    case EffectKernel::Text: return TextProgram::HeaderFloats;
    case EffectKernel::GlowComposite: return 7;
    case EffectKernel::GlowUp: return 2;
    case EffectKernel::PixelMath: return PixelMathCurve + MathCurve::HeaderFloats;
    case EffectKernel::MaskPath: return MaskPathProgram::Header + MathCurve::HeaderFloats;
    case EffectKernel::Keyer: return 9;
    case EffectKernel::Morphology: return 2;
    case EffectKernel::DistanceFlood: return 1;
    case EffectKernel::DistanceMask: return 3;
    case EffectKernel::FlowData:
    case EffectKernel::FlowRelax: return 1;
    case EffectKernel::FlowLayer:
    case EffectKernel::VelocitySpread: return 2;
    case EffectKernel::FlowBlend:
    case EffectKernel::VelocityTiles: return 4;
    case EffectKernel::VectorBlur: return 8;
    case EffectKernel::GradeCurves: return GradeProgram::CurvesHeader;
    case EffectKernel::GradeQualify: return GradeProgram::QualifyFloats;
    case EffectKernel::Lut: return GradeProgram::LutFloats;
    case EffectKernel::Displace: return DisplaceProgram::Floats;
    case EffectKernel::LightWrap: return 3;
    case EffectKernel::EdgeMix: return 1;
    case EffectKernel::FlareTiles: return 2;
    case EffectKernel::FlareLights: return 1;
    case EffectKernel::FlareDraw: return FlareProgram::Header;
    case EffectKernel::ImageKey:
    case EffectKernel::Despill: return 5;
    case EffectKernel::AdditiveKey: return 4;
    case EffectKernel::ScreenMatte:
    case EffectKernel::EdgeExtend:
    case EffectKernel::GuidedApply: return 3;
    case EffectKernel::MatteLevels:
    case EffectKernel::Unmix:
    case EffectKernel::GuidedSolve:
    case EffectKernel::MatteRange:
    case EffectKernel::MatteCombine:
    case EffectKernel::PlateJoin: return 2;
    case EffectKernel::FillDown:
    case EffectKernel::GuidedMean:
    case EffectKernel::Premultiply:
    case EffectKernel::PlateGrain:
    case EffectKernel::Recall:
    case EffectKernel::GlowAberration:
    case EffectKernel::Store:
    case EffectKernel::Load: return 1;
    case EffectKernel::Merge: return 2;
    case EffectKernel::MediaSource: return 2;
    case EffectKernel::MaskShape: return MaskShapeCurve + MathCurve::HeaderFloats;
    case EffectKernel::MaskSpline: return MaskSplineCurve + MathCurve::HeaderFloats;
    case EffectKernel::Fill: return 4;
    case EffectKernel::Transform: return TransformFloats;
    case EffectKernel::LensDistort: return LensProgram::Floats;
    case EffectKernel::GridWarp: return GridProgram::Header;
    case EffectKernel::CornerPin: return PinProgram::Matrices + 9;
    case EffectKernel::Shuffle: return 4;
    case EffectKernel::Paint: return PaintProgram::Header;
    case EffectKernel::DefocusCoc: return DefocusProgram::CocFloats;
    case EffectKernel::DefocusLevels: return DefocusProgram::LevelsFloats;
    case EffectKernel::DefocusGather: return DefocusProgram::GatherFloats;
    case EffectKernel::DefocusPack:
    case EffectKernel::Push:
    case EffectKernel::Source:
    case EffectKernel::MaskMix:
    case EffectKernel::MaskApply:
    case EffectKernel::GlowDown:
    case EffectKernel::FillUp:
    case EffectKernel::DistanceSeed:
    case EffectKernel::FlowPair:
    case EffectKernel::FlowDown:
    case EffectKernel::FlowFeatures:
    case EffectKernel::FlowUp:
    case EffectKernel::FlowMedian:
    case EffectKernel::GradeSum:
    case EffectKernel::FlareGather:
    case EffectKernel::MaskInvert: return 0;
    }
    return 0;
}

// Index of a pass's MathCurve program; 0 = the kernel has none here.
std::size_t curveOf(EffectKernel kernel) {
    switch (kernel) {
    case EffectKernel::MaskShape: return MaskShapeCurve;
    case EffectKernel::MaskSpline: return MaskSplineCurve;
    case EffectKernel::GlowExtract: return GlowKneeCurve;
    case EffectKernel::PixelMath: return PixelMathCurve;
    default: return 0;
    }
}

// Kernel Fit (working_effects.comp: fitTaps): bilinear when enlarging, an
// area filter when shrinking.
constexpr int MaximumFitTaps = 34;

// `at`: pixels from the edge of the fitted picture.
int fitTaps(float at, float scale, int* first, float* weights) {
    if (scale <= 1.0F) {
        const float position = (at + 0.5F) * scale - 0.5F;
        const float base = std::floor(position);
        const float fraction = position - base;
        *first = static_cast<int>(base);
        weights[0] = 1.0F - fraction;
        weights[1] = fraction;
        return 2;
    }
    const float start = at * scale;
    const float end = start + scale;
    *first = static_cast<int>(std::floor(start));
    const int count = std::min(static_cast<int>(std::ceil(end)) - *first, MaximumFitTaps);
    for (int tap = 0; tap < count; ++tap) {
        const float left = std::max(start, static_cast<float>(*first + tap));
        const float right = std::min(end, static_cast<float>(*first + tap + 1));
        weights[tap] = std::max(right - left, 0.0F);
    }
    return count;
}

// --- Kernel Transform (mirrors transformed() in the shader) -----------------

// Kernel MediaTransform (sampled() in the shader).
Pixel sampled(const PictureSampling& p, const Frame& picture, float dx, float dy) {
    const float x = p[0] * dx + p[1] * dy + p[2];
    const float y = p[3] * dx + p[4] * dy + p[5];
    if (p[6] == 0.0F && p[7] == 0.0F) {
        return p[8] > 0.0F ? footprint(picture, x, y, p[0], p[3], p[1], p[4], static_cast<int>(p[9]), p[10]) : Pixel{};
    }
    const float z = p[6] * dx + p[7] * dy + p[8];
    if (!(z > 1e-6F)) {
        return {}; // behind the projection centre
    }
    const float zz = z * z;
    return footprint(picture, x / z, y / z, (p[0] * z - x * p[6]) / zz, (p[3] * z - y * p[6]) / zz, (p[1] * z - x * p[7]) / zz,
                     (p[4] * z - y * p[7]) / zz, static_cast<int>(p[9]), p[10]);
}

// Kernel Transform: `p` are its floats, `frame` the picture it moves.
Pixel transformed(const float* p, const Frame& frame, int x, int y) {
    const auto w = static_cast<float>(frame.width());
    const auto h = static_cast<float>(frame.height());
    const float ox = (static_cast<float>(x) + 0.5F - 0.5F * w) / h;
    const float oy = (static_cast<float>(y) + 0.5F - 0.5F * h) / h;
    const float X = p[0] * ox + p[1] * oy + p[2];
    const float Y = p[3] * ox + p[4] * oy + p[5];
    const float Z = p[6] * ox + p[7] * oy + p[8];
    if (!(Z > 1e-6F)) {
        return {0.0F, 0.0F, 0.0F, 0.0F}; // behind the projection centre
    }
    // Texel index (centres at integers) and the Jacobian of the homography
    // (one output pixel step = 1 / h in o-space, times h).
    const float zz = Z * Z;
    return footprint(frame, X / Z * h + 0.5F * w - 0.5F + p[11], Y / Z * h + 0.5F * h - 0.5F + p[12], (p[0] * Z - X * p[6]) / zz,
                     (p[3] * Z - Y * p[6]) / zz, (p[1] * Z - X * p[7]) / zz, (p[4] * Z - Y * p[7]) / zz,
                     static_cast<int>(p[9] + 0.5F), p[10]);
}

// The format behind the parameters a pass was made with: all of the picture.
void completeFormat(std::vector<float>* parameters, std::size_t at) {
    if (parameters->size() < at + FormatFloats) {
        parameters->resize(at);
        parameters->insert(parameters->end(), {0.0F, 0.0F, 1.0F, 1.0F});
    }
}

std::size_t pixelMathFormat(const std::vector<float>& parameters) {
    return PixelMathCurve + MathCurve::HeaderFloats + static_cast<std::size_t>(parameters[PixelMathCurve]);
}

MediaFit mediaFitOf(float value) {
    const int index = static_cast<int>(std::lround(value));
    return index >= 0 && index <= static_cast<int>(MediaFit::InPlace) ? static_cast<MediaFit>(index) : MediaFit::Fit;
}

} // namespace

QImage EffectChain::fitReference(const QImage& sourceImage, const QSize& canvas,
                                 const QRectF& content) {
    QImage output(canvas, QImage::Format_RGBA32FPx4);
    output.fill(Qt::transparent);
    if (sourceImage.isNull() || canvas.isEmpty() || content.isEmpty()) {
        return output;
    }
    const QImage source = sourceImage.format() == QImage::Format_RGBA32FPx4
        ? sourceImage : sourceImage.convertToFormat(QImage::Format_RGBA32FPx4);
    const float scaleX = static_cast<float>(source.width()) / static_cast<float>(content.width());
    const float scaleY =
        static_cast<float>(source.height()) / static_cast<float>(content.height());
    float weightsX[MaximumFitTaps];
    float weightsY[MaximumFitTaps];
    const auto left = static_cast<float>(content.x());
    const auto top = static_cast<float>(content.y());
    for (int y = 0; y < canvas.height(); ++y) {
        auto* row = reinterpret_cast<float*>(output.scanLine(y));
        for (int x = 0; x < canvas.width(); ++x) {
            const float cx = static_cast<float>(x) - left;
            const float cy = static_cast<float>(y) - top;
            float* out = row + x * 4;
            if (cx < -0.5F || cy < -0.5F || cx >= static_cast<float>(content.width()) - 0.5F ||
                cy >= static_cast<float>(content.height()) - 0.5F) {
                continue; // transparent
            }
            int firstX = 0;
            int firstY = 0;
            const int countX = fitTaps(cx, scaleX, &firstX, weightsX);
            const int countY = fitTaps(cy, scaleY, &firstY, weightsY);
            // Right on a pixel: that pixel, also what lies under an alpha of 0.
            if (scaleX <= 1.0F && scaleY <= 1.0F && (weightsX[0] == 1.0F || weightsX[1] == 1.0F) && (weightsY[0] == 1.0F || weightsY[1] == 1.0F)) {
                const int sx = std::clamp(firstX + (weightsX[0] == 1.0F ? 0 : 1), 0, source.width() - 1);
                const int sy = std::clamp(firstY + (weightsY[0] == 1.0F ? 0 : 1), 0, source.height() - 1);
                std::copy_n(reinterpret_cast<const float*>(source.constScanLine(sy)) + sx * 4, 4, out);
                continue;
            }
            float sum[4]{};
            float weightSum = 0.0F;
            for (int ty = 0; ty < countY; ++ty) {
                const int sy = std::clamp(firstY + ty, 0, source.height() - 1);
                for (int tx = 0; tx < countX; ++tx) {
                    const float weight = weightsX[tx] * weightsY[ty];
                    if (weight <= 0.0F) {
                        continue;
                    }
                    const int sx = std::clamp(firstX + tx, 0, source.width() - 1);
                    const float* texel =
                        reinterpret_cast<const float*>(source.constScanLine(sy)) + sx * 4;
                    for (int c = 0; c < 3; ++c) {
                        sum[c] += weight * (texel[c] * texel[3]);
                    }
                    sum[3] += weight * texel[3];
                    weightSum += weight;
                }
            }
            if (weightSum <= 0.0F) {
                continue;
            }
            for (float& value : sum) {
                value /= weightSum;
            }
            for (int c = 0; c < 3; ++c) {
                out[c] = sum[3] > 0.0F ? sum[c] / sum[3] : 0.0F;
            }
            out[3] = sum[3];
        }
    }
    return output;
}

PictureSampling EffectChain::sampling(const std::array<double, 9>& matrix, int edge, int filter, const QSize& source) {
    PictureSampling result{};
    std::transform(matrix.begin(), matrix.end(), result.begin(), [](double value) { return static_cast<float>(value); });
    result[9] = static_cast<float>(edge);
    result[10] = static_cast<float>(filter);
    result[11] = static_cast<float>(source.width());
    result[12] = static_cast<float>(source.height());
    return result;
}

QRect EffectChain::contentOf(const EffectPass& media, const QSize& source, const QSize& canvas) {
    const float* p = media.parameters.data() + MediaFormat;
    const auto pixels = [](float share, int length) { return static_cast<int>(std::lround(share * static_cast<float>(length))); };
    const QRect format(pixels(p[0], canvas.width()), pixels(p[1], canvas.height()), pixels(p[2], canvas.width()),
                       pixels(p[3], canvas.height()));
    const MediaFit fit = mediaFitOf(media.parameters[1]);
    return fit == MediaFit::InPlace ? format : PictureWindow::onCanvas({source}, format.size(), fit).translated(format.topLeft());
}

PictureSampling EffectChain::sampling(const EffectPass& media, const QSize& source, const QSize& canvas) {
    const float* p = media.parameters.data() + MediaTransformStart;
    std::array<double, 9> matrix{};
    std::copy(p, p + matrix.size(), matrix.begin());
    const QRect content = contentOf(media, source, canvas);
    return sampling(PictureWindow::sourceMatrix(matrix, p[11], p[12], content, source, canvas), 0, static_cast<int>(p[10]), source);
}

QImage EffectChain::sampleReference(const QImage& source, const PictureSampling& sampling, const QSize& canvas) {
    const Frame picture(source.convertToFormat(QImage::Format_RGBA32FPx4));
    QImage output(canvas, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < canvas.height(); ++y) {
        auto* row = reinterpret_cast<float*>(output.scanLine(y));
        const float dy = static_cast<float>(y) + 0.5F - 0.5F * static_cast<float>(canvas.height());
        for (int x = 0; x < canvas.width(); ++x) {
            const float dx = static_cast<float>(x) + 0.5F - 0.5F * static_cast<float>(canvas.width());
            const Pixel pixel = sampled(sampling, picture, dx, dy);
            std::copy(pixel.begin(), pixel.end(), row + x * 4);
        }
    }
    return output;
}

bool EffectChain::appendMedia(const EffectMediaRequest& request, MediaFit fit) {
    auto slot = std::find(media_.begin(), media_.end(), request);
    const bool added = slot == media_.end();
    const auto index = static_cast<float>(added ? media_.size() : slot - media_.begin());
    if (!append({EffectKernel::MediaSource, {index, static_cast<float>(static_cast<int>(fit))}})) {
        return false;
    }
    if (added) {
        media_.push_back(request);
    }
    return true;
}

bool EffectChain::appendTable(EffectKernel kernel, const QString& name, std::shared_ptr<const QImage> table,
                              std::vector<float> parameters) {
    if (!table || table->isNull() || parameters.size() < requiredFloats(kernel)) {
        return false;
    }
    EffectMediaRequest request;
    request.media = name;
    request.table = std::move(table);
    parameters.front() = static_cast<float>(slotOf(request));
    return append({kernel, std::move(parameters)});
}

bool EffectChain::appendText(const TextLayout& layout, const TextProgram::Settings& settings) {
    static_assert(TextProgram::Slot == 0, "The slot of a table is the first parameter.");
    return appendTable(EffectKernel::Text, layout.name, layout.atlas, TextProgram::build(layout, settings));
}

int EffectChain::slotOf(const EffectMediaRequest& request) {
    const auto slot = std::find(media_.begin(), media_.end(), request);
    const auto index = static_cast<int>(slot - media_.begin());
    if (slot == media_.end()) {
        media_.push_back(request);
    }
    return index;
}

namespace {

EffectMediaRequest sceneRequest(std::shared_ptr<const SceneRecipe> scene, SceneLayer layer,
                                std::shared_ptr<const SceneRecipe> next) {
    const auto hex = [](std::uint64_t value) { return QStringLiteral("%1").arg(value, 16, 16, QLatin1Char('0')); };
    EffectMediaRequest request;
    request.media = QStringLiteral("scene3d");
    for (const SceneLayerInfo& info : SceneLayers) {
        if (info.layer == layer) {
            request.media += QLatin1Char('-') + QLatin1String(info.name);
        }
    }
    request.media += QLatin1Char(':') + hex(scene->hash);
    if (scene->moment != 0) {
        request.media += QLatin1Char('@') + hex(scene->moment);
    }
    if (next) {
        request.media += QLatin1Char('>') + hex(next->hash ^ (next->moment * 31));
    }
    request.frame = 0; // the recipe holds the values of its frame
    request.scene = std::move(scene);
    request.sceneLayer = layer;
    request.sceneLayers = sceneLayerBit(layer);
    request.sceneNext = std::move(next);
    return request;
}

// `layer`: Picture or Depth.
EffectMediaRequest deepRequest(std::shared_ptr<const DeepRecipe> deep, SceneLayer layer) {
    EffectMediaRequest request;
    request.media = QStringLiteral("deep%1:%2").arg(layer == SceneLayer::Depth ? QStringLiteral("-depth") : QString())
                        .arg(deep->hash, 16, 16, QLatin1Char('0'));
    request.deep = std::move(deep);
    request.sceneLayer = layer;
    request.sceneLayers = sceneLayerBit(layer);
    return request;
}

EffectMediaRequest pluginRequest(std::shared_ptr<const OfxRecipe> plugin) {
    EffectMediaRequest request;
    request.media = QStringLiteral("ofx:%1").arg(plugin->hash, 16, 16, QLatin1Char('0'));
    request.plugin = std::move(plugin);
    return request;
}

// `pictures` with other chains.
template <typename Change>
void changeChains(std::vector<ScenePictureSource>* pictures, Change change) {
    for (ScenePictureSource& picture : *pictures) {
        if (picture.chain) {
            auto chain = std::make_shared<EffectChain>(*picture.chain);
            change(*chain);
            picture.identity = chain->identity();
            picture.chain = std::move(chain);
        }
    }
}

} // namespace

const std::vector<ScenePictureSource>& EffectMediaRequest::worn() const noexcept {
    static const std::vector<ScenePictureSource> none;
    return scene ? scene->pictures : deep ? deep->pictures : plugin ? plugin->pictures : none;
}

bool EffectChain::appendPlugin(std::shared_ptr<const OfxRecipe> plugin) {
    return plugin && appendMedia(pluginRequest(std::move(plugin)), MediaFit::InPlace);
}

bool EffectChain::appendDeep(std::shared_ptr<const DeepRecipe> deep, SceneLayer layer, MediaFit fit) {
    return deep && !deep->nodes.empty() && appendMedia(deepRequest(std::move(deep), layer), fit);
}

bool EffectChain::appendScene(std::shared_ptr<const SceneRecipe> scene, SceneLayer layer,
                              std::shared_ptr<const SceneRecipe> next, MediaFit fit) {
    if (!scene || scene->isEmpty()) {
        return true; // nothing to render: the generator yields nothing
    }
    return appendMedia(sceneRequest(std::move(scene), layer, std::move(next)), fit);
}

void EffectChain::joinSceneLayers() {
    for (EffectMediaRequest& request : media_) {
        for (const EffectMediaRequest& other : media_) {
            if (request.deep && other.deep && other.deep->hash == request.deep->hash) {
                request.sceneLayers |= other.sceneLayers;
            }
            if (request.scene && other.scene && other.scene->hash == request.scene->hash &&
                other.scene->moment == request.scene->moment) {
                request.sceneLayers |= other.sceneLayers;
                if (!request.sceneNext) {
                    request.sceneNext = other.sceneNext;
                }
            }
        }
    }
}

void EffectChain::readAsData() {
    for (EffectMediaRequest& request : media_) {
        request.data = !request.isRendered() && !request.isTable() && !request.isAnalysis();
    }
}

std::uint64_t EffectChain::identity() const {
    Hasher64 hasher;
    for (const EffectPass& pass : passes_) {
        hasher.add(pass.kernel);
        hasher.addArray(pass.parameters);
    }
    for (const EffectMediaRequest& media : media_) {
        hasher.addString(media.media.toStdString());
        hasher.add(media.frame);
        hasher.add(media.data);
        hasher.add(media.ofClip);
    }
    return hasher.value();
}

bool EffectChain::appendMatte(const MatteRequest& request, std::shared_ptr<const MatteGuides> guides,
                              std::int64_t frame, MediaFit fit) {
    EffectMediaRequest media;
    media.media = QStringLiteral("matte:%1|%2|%3|%4")
                      .arg(request.model)
                      .arg(request.size)
                      .arg(static_cast<int>(request.range))
                      .arg(request.footage);
    if (guides && !guides->isEmpty()) {
        for (const EffectChain* chain : {guides->trimap.get(), guides->core.get(), guides->garbage.get()}) {
            media.media += QStringLiteral("|%1").arg(chain ? chain->identity() : 0, 16, 16, QLatin1Char('0'));
        }
        media.guides = std::move(guides);
    }
    media.frame = frame;
    media.matte = std::make_shared<const MatteRequest>(request);
    append({EffectKernel::Push, {}});
    return appendMedia(media, fit) &&
           append({EffectKernel::MatteCombine, {static_cast<float>(MatteInput::Model), 0.0F}});
}

bool EffectChain::appendPlate(const PlateRequest& request, std::int64_t frame, MediaFit fit) {
    constexpr float Tolerance = 0.05F; // screen share; below it is noise
    EffectMediaRequest media;
    media.media = QStringLiteral("plate:%1|%2|%3|%4|%5")
                      .arg(request.screen)
                      .arg(static_cast<double>(request.threshold))
                      .arg(static_cast<double>(request.softness))
                      .arg(request.range)
                      .arg(request.footage);
    media.frame = frame;
    media.plate = std::make_shared<const PlateRequest>(request);
    append({EffectKernel::Push, {}});
    return appendMedia(media, fit) &&
           append({EffectKernel::PlateJoin, {static_cast<float>(request.screen), Tolerance}});
}

bool EffectChain::appendTransform(const MotionMatrix& motion, int edge, int filter) {
    if (!motion.isFinite()) {
        return false;
    }
    if (motion.isIdentity(1e-9)) {
        return true; // nothing moves: no resampling
    }
    const std::optional<MotionMatrix> sampling = motion.inverse();
    if (!sampling) {
        return false;
    }
    std::vector<float> parameters(TransformFloats);
    for (std::size_t i = 0; i < 9; ++i) {
        parameters[i] = static_cast<float>(sampling->m[i]);
    }
    parameters[9] = static_cast<float>(std::clamp(edge, 0, 2));
    parameters[10] = filter > 0 ? 1.0F : 0.0F;
    return append({EffectKernel::Transform, std::move(parameters)});
}

bool EffectChain::appendSampling(const std::array<double, 9>& sampling, int edge, int filter) {
    std::vector<float> parameters(TransformFloats);
    for (std::size_t i = 0; i < 9; ++i) {
        if (!std::isfinite(sampling[i])) {
            return false;
        }
        parameters[i] = static_cast<float>(sampling[i]);
    }
    parameters[9] = static_cast<float>(std::clamp(edge, 0, 2));
    parameters[10] = filter > 0 ? 1.0F : 0.0F;
    return append({EffectKernel::Transform, std::move(parameters)});
}

bool EffectChain::appendPixelOffset(float dx, float dy, int edge, int filter) {
    if (!std::isfinite(dx) || !std::isfinite(dy)) {
        return false;
    }
    if (dx == 0.0F && dy == 0.0F) {
        return true;
    }
    return append({EffectKernel::Transform,
                   {1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F,
                    static_cast<float>(std::clamp(edge, 0, 2)), filter > 0 ? 1.0F : 0.0F, -dx, -dy}});
}

int EffectChain::slotCount() const noexcept {
    int count = 0;
    for (const EffectPass& pass : passes_) {
        if (pass.kernel == EffectKernel::Store) {
            count = std::max(count, static_cast<int>(pass.parameters[0]) + 1);
        }
    }
    return count;
}

void EffectChain::dropUnusedStores() {
    std::vector<bool> loaded(static_cast<std::size_t>(slotCount()), false);
    for (const EffectPass& pass : passes_) {
        if (pass.kernel == EffectKernel::Load && pass.parameters[0] < static_cast<float>(loaded.size())) {
            loaded[static_cast<std::size_t>(pass.parameters[0])] = true;
        }
    }
    passes_.erase(std::remove_if(passes_.begin(), passes_.end(),
                                 [&](const EffectPass& pass) {
                                     const bool unused =
                                         pass.kernel == EffectKernel::Store &&
                                         !loaded[static_cast<std::size_t>(pass.parameters[0])];
                                     parameterFloats_ -= unused ? 1 : 0;
                                     return unused;
                                 }),
                  passes_.end());
}

// The earlier transform reads at its matrix of the later one's position:
// M = M_earlier * M_later. The later pixel offset goes through the earlier
// linear part, which exists only without perspective.
bool EffectChain::concatenate(const std::vector<float>& transform) {
    if (passes_.empty()) {
        return false;
    }
    std::vector<float>& back = passes_.back().parameters;
    const bool media = passes_.back().kernel == EffectKernel::MediaSource;
    if (media && back.size() == MediaTransformStart) {
        if (transform[9] != 0.0F) {
            return false; // clamp / mirror refer to the clip picture's edge
        }
        back.insert(back.end(), transform.begin(), transform.end());
        parameterFloats_ += static_cast<int>(transform.size());
        return true;
    }
    if (!media && passes_.back().kernel != EffectKernel::Transform) {
        return false;
    }
    float* last = back.data() + (media ? MediaTransformStart : 0);
    const bool offset = transform[11] != 0.0F || transform[12] != 0.0F;
    if (last[9] != transform[9] || last[10] != transform[10] ||
        (offset && (last[6] != 0.0F || last[7] != 0.0F || !(last[8] > 0.0F)))) {
        return false;
    }
    MotionMatrix earlier;
    MotionMatrix later;
    for (std::size_t i = 0; i < 9; ++i) {
        earlier.m[i] = last[i];
        later.m[i] = transform[i];
    }
    if (offset) {
        last[11] += (last[0] * transform[11] + last[1] * transform[12]) / last[8];
        last[12] += (last[3] * transform[11] + last[4] * transform[12]) / last[8];
    }
    // Scaled by |m8|, not m8: the sign carries the Z > 0 test.
    MotionMatrix combined = earlier * later;
    if (std::abs(combined.m[8]) > 1e-14) {
        const double scale = 1.0 / std::abs(combined.m[8]);
        for (double& value : combined.m) {
            value *= scale;
        }
    }
    if (combined.isIdentity(1e-7) && std::abs(last[11]) < 1e-5F && std::abs(last[12]) < 1e-5F) {
        // The motions cancel: no resampling at all.
        parameterFloats_ -= static_cast<int>(TransformFloats);
        if (media) {
            back.resize(MediaTransformStart);
        } else {
            passes_.pop_back();
        }
        return true;
    }
    for (std::size_t i = 0; i < 9; ++i) {
        last[i] = static_cast<float>(combined.m[i]);
    }
    return true;
}

void EffectChain::appendStage(const EffectChain& stage) {
    if (passes_.empty() || !stage.usesSource()) {
        appendChain(stage);
        return;
    }
    const int input = slotCount();
    store(input);
    const std::size_t first = passes_.size();
    appendChain(stage);
    for (std::size_t pass = first; pass < passes_.size(); ++pass) {
        if (passes_[pass].kernel == EffectKernel::Source) {
            passes_[pass] = {EffectKernel::Load, {static_cast<float>(input)}};
        }
    }
}

void EffectChain::appendChain(const EffectChain& other) {
    const auto firstSlot = static_cast<float>(slotCount());
    for (EffectPass pass : other.passes_) {
        if (readsMedia(pass.kernel)) {
            const auto slot = static_cast<std::size_t>(std::max(0.0F, pass.parameters[0]));
            if (slot < other.media_.size()) {
                pass.parameters[0] = static_cast<float>(slotOf(other.media_[slot]));
            } else if (pass.kernel != EffectKernel::MediaSource) {
                continue; // its table is gone
            }
        } else if (pass.kernel == EffectKernel::Store || pass.kernel == EffectKernel::Load) {
            pass.parameters[0] += firstSlot;
        }
        append(std::move(pass));
    }
}

void EffectChain::nameFootage(const QString& source, const std::function<std::int64_t(std::int64_t)>& place) {
    for (EffectMediaRequest& request : media_) {
        if (request.matte && request.matte->footage.isEmpty()) {
            auto matte = std::make_shared<MatteRequest>(*request.matte);
            matte->footage = source;
            request.matte = std::move(matte);
        } else if (request.plate && request.plate->footage.isEmpty()) {
            auto plate = std::make_shared<PlateRequest>(*request.plate);
            plate->footage = source;
            request.plate = std::move(plate);
        } else if (request.ofClip) {
            request.frame = place(request.frame);
            continue;
        } else if (request.scene && !request.scene->pictures.empty()) {
            // The pictures the scene wears are of the same clip.
            auto scene = std::make_shared<SceneRecipe>(*request.scene);
            changeChains(&scene->pictures, [&](EffectChain& chain) { chain.nameFootage(source, place); });
            scene->finalize();
            const std::uint32_t layers = request.sceneLayers;
            request = sceneRequest(std::move(scene), request.sceneLayer, request.sceneNext);
            request.sceneLayers = layers;
            continue;
        } else if (request.deep) {
            auto deep = std::make_shared<DeepRecipe>(*request.deep);
            changeChains(&deep->pictures, [&](EffectChain& chain) { chain.nameFootage(source, place); });
            deep->finalize();
            const std::uint32_t layers = request.sceneLayers;
            request = deepRequest(std::move(deep), request.sceneLayer);
            request.sceneLayers = layers;
            continue;
        } else if (request.plugin) {
            auto plugin = std::make_shared<OfxRecipe>(*request.plugin);
            changeChains(&plugin->pictures, [&](EffectChain& chain) { chain.nameFootage(source, place); });
            plugin->finalize();
            request = pluginRequest(std::move(plugin));
            continue;
        } else {
            continue;
        }
        request.media += QLatin1Char('|') + source; // the name tells requests apart
        request.frame = place(request.frame);
    }
}

bool EffectChain::append(EffectPass pass) {
    if (pass.parameters.size() < requiredFloats(pass.kernel) ||
        (pass.kernel == EffectKernel::MaskPath && !MaskPathProgram::isValid(pass.parameters)) ||
        (pass.kernel == EffectKernel::Paint && !PaintProgram::isValid(pass.parameters)) ||
        (pass.kernel == EffectKernel::FlareDraw && !FlareProgram::isValid(pass.parameters)) ||
        (pass.kernel == EffectKernel::Text && !TextProgram::isValid(pass.parameters)) ||
        (pass.kernel == EffectKernel::GradeCurves && !GradeProgram::isValidCurves(pass.parameters)) ||
        (pass.kernel == EffectKernel::GridWarp && !GridProgram::isValid(pass.parameters))) {
        return false;
    }
    // A program must lie inside the pass (the GPU reads its length).
    if (const std::size_t curve = curveOf(pass.kernel); curve > 0) {
        const float length = pass.parameters[curve];
        if (length < 0.0F || length > static_cast<float>(MathCurve::MaximumProgramFloats) ||
            pass.parameters.size() <
                curve + MathCurve::HeaderFloats + static_cast<std::size_t>(length)) {
            return false;
        }
    }
    if (pass.kernel == EffectKernel::BlurHorizontal || pass.kernel == EffectKernel::BlurVertical) {
        std::vector<float>& p = pass.parameters;
        p[1] = std::max(std::round(p[1]), 0.0F);
        const float minimumStep = std::ceil(p[1] / static_cast<float>(MaximumTapsPerSide));
        p[2] = std::max({std::round(p[2]), 1.0F, minimumStep});
        p.resize(4, 0.0F);
    } else if (pass.kernel == EffectKernel::Vignette) {
        completeFormat(&pass.parameters, VignetteFormat);
    } else if (pass.kernel == EffectKernel::MediaSource) {
        completeFormat(&pass.parameters, MediaFormat);
    } else if (pass.kernel == EffectKernel::PixelMath) {
        completeFormat(&pass.parameters, pixelMathFormat(pass.parameters));
    } else if (pass.kernel == EffectKernel::CornerPin) {
        const auto moments = static_cast<std::size_t>(std::clamp(pass.parameters[PinProgram::Moments], 1.0F,
                                                                 static_cast<float>(PinProgram::MaximumMoments)));
        if (pass.parameters.size() != PinProgram::Matrices + moments * 9) {
            return false;
        }
    } else if (pass.kernel == EffectKernel::Merge) {
        const float defaults[] = {0.0F, 1.0F, 15.0F, 0.0F, 0.0F};
        for (std::size_t i = pass.parameters.size(); i < std::size(defaults); ++i) {
            pass.parameters.push_back(defaults[i]);
        }
    } else if (pass.kernel == EffectKernel::GuidedSolve || pass.kernel == EffectKernel::GuidedMean) {
        // (2 r + 1)^2 taps: larger windows run on a smaller level.
        pass.parameters[0] = std::clamp(std::round(pass.parameters[0]), 0.0F, 4.0F);
    } else if (pass.kernel == EffectKernel::MatteRange) {
        pass.parameters[0] = std::clamp(std::round(pass.parameters[0]), 0.0F, 128.0F);
    } else if (pass.kernel == EffectKernel::Sharpen) {
        pass.parameters[1] = std::clamp(pass.parameters[1], 1.0F,
                                        static_cast<float>(MaximumRadius));
    } else if (pass.kernel == EffectKernel::Transform) {
        pass.parameters.resize(TransformFloats, 0.0F);
        pass.parameters[9] = std::clamp(std::round(pass.parameters[9]), 0.0F, 2.0F);
        pass.parameters[10] = pass.parameters[10] > 0.5F ? 1.0F : 0.0F;
        // Right after another Transform with the same edge and filter both
        // become one: one resampling instead of two.
        if (concatenate(pass.parameters)) {
            return true;
        }
    }
    parameterFloats_ += static_cast<int>(pass.parameters.size());
    passes_.push_back(std::move(pass));
    return true;
}

bool EffectChain::appendGaussian(float radius, bool borderBlack) {
    const float edge = borderBlack ? 1.0F : 0.0F;
    radius = std::ceil(radius);
    if (radius < 1.0F) {
        return true;
    }
    const float sigma = std::max(radius / 3.0F, 0.5F);
    if (sigma <= ExactBlurSigma) {
        return append({EffectKernel::BlurHorizontal, {sigma, radius, 1.0F, edge}}) &&
               append({EffectKernel::BlurVertical, {sigma, radius, 1.0F, edge}});
    }
    // Sampling every `step` px is exact enough once the picture holds no
    // detail finer than the step: a pre-blur with sigma = step removes it.
    // Gaussians add in variance, so the strided pass uses the remainder.
    const float step = std::ceil(sigma / ExactBlurSigma);
    const float strided = std::sqrt(sigma * sigma - step * step);
    return append({EffectKernel::BlurHorizontal, {step, 3.0F * step, 1.0F, edge}}) &&
           append({EffectKernel::BlurVertical, {step, 3.0F * step, 1.0F, edge}}) &&
           append({EffectKernel::BlurHorizontal, {strided, radius, step, edge}}) &&
           append({EffectKernel::BlurVertical, {strided, radius, step, edge}});
}

bool EffectChain::usesSource() const noexcept {
    return std::any_of(passes_.begin(), passes_.end(),
                       [](const EffectPass& pass) { return pass.kernel == EffectKernel::Source; });
}

QImage EffectChain::applyReference(QImage working, const std::vector<QImage>& media) const {
    if (passes_.empty() || working.isNull()) {
        return working;
    }
    if (working.format() != QImage::Format_RGBA32FPx4) {
        working = working.convertToFormat(QImage::Format_RGBA32FPx4);
    }
    Frame current(working);
    // The stack program (see EffectChain.h): the chain's input for Source,
    // the hold stack for Push and the kernels reading held pictures, the
    // slots of Store / Load.
    const Frame source = current;
    std::vector<Frame> held;
    std::vector<std::optional<Frame>> storedSlots(static_cast<std::size_t>(slotCount()));
    for (const EffectPass& pass : passes_) {
        const std::vector<float>& p = pass.parameters;
        // Glow levels are smaller than the picture.
        const int width = current.width();
        const int height = current.height();
        if (pass.kernel == EffectKernel::Source) {
            current = source;
            continue;
        }
        if (pass.kernel == EffectKernel::Store || pass.kernel == EffectKernel::Load) {
            const auto slot = static_cast<std::size_t>(std::max(0.0F, p[0]));
            if (pass.kernel == EffectKernel::Store) {
                storedSlots[slot] = current;
            } else if (slot < storedSlots.size() && storedSlots[slot]) {
                current = *storedSlots[slot];
            }
            continue;
        }
        if (pass.kernel == EffectKernel::Recall) {
            const auto depth = static_cast<std::size_t>(std::max(0.0F, p[0]));
            if (depth < held.size()) {
                current = held[held.size() - 1 - depth];
            }
            continue;
        }
        if (pass.kernel == EffectKernel::MediaSource) {
            // Generator: the slot's picture fitted into the current size.
            const auto slot = static_cast<std::size_t>(std::max(0.0F, p[0]));
            const QSize canvas(width, height);
            const QImage* picture =
                slot < media.size() && !media[slot].isNull() ? &media[slot] : nullptr;
            const QRect content = picture ? contentOf(pass, picture->size(), canvas) : QRect();
            if (!picture || p.size() < MediaTransformStart + TransformFloats) {
                current = Frame(fitReference(picture ? *picture : QImage(), canvas, content));
                continue;
            }
            current = Frame(sampleReference(*picture, sampling(pass, picture->size(), canvas), canvas));
            continue;
        }
        if (pass.kernel == EffectKernel::Text) {
            const auto slot = static_cast<std::size_t>(std::max(0.0F, p[TextProgram::Slot]));
            const QImage atlas = slot < media_.size() && media_[slot].table ? *media_[slot].table : QImage();
            QImage picture(width, height, QImage::Format_RGBA32FPx4);
            current.store(&picture);
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    current.at(x, y) = TextProgram::shade(p, atlas, picture, x, y);
                }
            }
            continue;
        }
        if (pass.kernel == EffectKernel::Lut) {
            const auto slot = static_cast<std::size_t>(std::max(0.0F, p[0]));
            if (slot < media_.size() && media_[slot].table) {
                for (int y = 0; y < height; ++y) {
                    for (int x = 0; x < width; ++x) {
                        gradeLut(p, *media_[slot].table, current.at(x, y).data());
                    }
                }
            }
            continue;
        }
        if (holdsInput(pass.kernel)) {
            held.push_back(current);
            if (pass.kernel == EffectKernel::Push) {
                continue;
            }
        }
        const auto inputs = static_cast<std::size_t>(heldInputs(pass.kernel));
        if (held.size() < inputs) {
            continue; // malformed program: the GPU refuses it as well
        }
        const Frame& second = inputs >= 1 ? held[held.size() - 1] : current;
        const Frame& third = inputs >= 2 ? held[held.size() - 2] : current;
        std::vector<std::array<float, 2>> vertices;
        if (pass.kernel == EffectKernel::MaskSpline) {
            vertices = splineVertices(p, width, height);
        }
        const QSize size = passOutputSize(pass.kernel, {width, height}, {second.width(), second.height()});
        Frame next = size == QSize(width, height) ? current : Frame(size.width(), size.height());
        for (int y = 0; y < next.height(); ++y) {
            for (int x = 0; x < next.width(); ++x) {
                Pixel& out = next.at(x, y);
                if (isKeyingKernel(pass.kernel)) {
                    out = keying(pass.kernel, p, {current, second, third}, x, y);
                    continue;
                }
                switch (pass.kernel) {
                case EffectKernel::BlurHorizontal: out = blur(current, p, x, y, 1, 0); break;
                case EffectKernel::BlurVertical: out = blur(current, p, x, y, 0, 1); break;
                case EffectKernel::Sharpen: out = sharpen(current, p, x, y); break;
                case EffectKernel::ColorOps: colorOps(p, out.data()); break;
                case EffectKernel::Vignette: vignette(p, width, height, x, y, out.data()); break;
                case EffectKernel::Overlay: overlay(p, out.data()); break;
                case EffectKernel::Grain: grain(p, x, y, out.data()); break;
                case EffectKernel::Monochrome: monochrome(p, out.data()); break;
                case EffectKernel::GlowExtract: out = glowExtract(p, current.fetch(x, y)); break;
                case EffectKernel::GlowComposite:
                    out = glowComposite(p, current.fetch(x, y), second.fetch(x, y));
                    break;
                case EffectKernel::GlowDown: out = glowDown(current, x, y); break;
                case EffectKernel::GlowUp: out = glowUp(p, current, second, x, y); break;
                case EffectKernel::GlowAberration: out = glowAberration(p, current, x, y); break;
                case EffectKernel::Merge:
                    out = merge(p, current.fetch(x, y), second.fetch(x, y));
                    break;
                case EffectKernel::PixelMath:
                    out = pixelMath(p, second.fetch(x, y), current.fetch(x, y), width, height, x, y);
                    break;
                case EffectKernel::MaskApply:
                    out = maskApply(current.fetch(x, y), second.fetch(x, y));
                    break;
                case EffectKernel::MaskPath: out = maskPath(p, width, height, x, y); break;
                case EffectKernel::Keyer: out = keyer(p, current.fetch(x, y)); break;
                case EffectKernel::Morphology: out = morphology(p, current, x, y); break;
                case EffectKernel::DistanceSeed: out = distanceSeed(current, x, y); break;
                case EffectKernel::DistanceFlood: out = distanceFlood(p, current, x, y); break;
                case EffectKernel::DistanceMask: out = distanceMask(p, current, second, x, y); break;
                case EffectKernel::FlowPair: out = flowPair(current, second, x, y); break;
                case EffectKernel::FlowDown: out = flowDown(current, x, y); break;
                case EffectKernel::FlowFeatures: out = flowFeatures(current, x, y); break;
                case EffectKernel::FlowUp: out = flowUp(current, second, x, y); break;
                case EffectKernel::FlowMedian: out = flowMedian(current, x, y); break;
                case EffectKernel::FlowData: out = flowData(p, current, second, x, y); break;
                case EffectKernel::FlowRelax: out = flowRelax(p, current, second, third, x, y); break;
                case EffectKernel::FlowLayer: out = flowLayer(p, current, second, x, y); break;
                case EffectKernel::FlowBlend: out = flowBlend(p, current, second, third, x, y); break;
                case EffectKernel::VelocityTiles: out = velocityTiles(p, current, x, y); break;
                case EffectKernel::VelocitySpread: out = velocitySpread(p, current, x, y); break;
                case EffectKernel::VectorBlur: out = vectorBlur(p, current, second, third, x, y); break;
                case EffectKernel::GradeCurves: gradeCurves(p, out.data()); break;
                case EffectKernel::GradeQualify: out = gradeQualify(p, current.fetch(x, y)); break;
                case EffectKernel::GradeSum: out = gradeSum(current.fetch(x, y), second.fetch(x, y), third.fetch(x, y)); break;
                case EffectKernel::MaskMix:
                    out = maskMix(current.fetch(x, y), second.fetch(x, y), third.fetch(x, y));
                    break;
                case EffectKernel::MaskShape: out = maskShape(p, width, height, x, y); break;
                case EffectKernel::MaskSpline: out = maskSpline(p, vertices, x, y); break;
                case EffectKernel::MaskInvert: out = maskInvert(current.fetch(x, y)); break;
                case EffectKernel::LayerMask: out[3] *= layerMask(p, width, height, x, y); break;
                case EffectKernel::Fill: out = {p[0], p[1], p[2], p[3]}; break;
                case EffectKernel::Transform:
                    out = transformed(p.data(), current, x, y);
                    break;
                case EffectKernel::LensDistort: out = lensDistorted(p, current, x, y); break;
                case EffectKernel::GridWarp: out = gridWarped(p, current, x, y); break;
                case EffectKernel::CornerPin: out = cornerPinned(p, current, second, x, y); break;
                case EffectKernel::Displace: out = displaced(p, current, second, x, y); break;
                case EffectKernel::LightWrap: out = lightWrap(p, current.fetch(x, y), second.fetch(x, y), third.fetch(x, y)); break;
                case EffectKernel::EdgeMix: out = edgeMix(p, current.fetch(x, y), second.fetch(x, y)); break;
                case EffectKernel::FlareTiles: out = flareTiles(p, current, x, y); break;
                case EffectKernel::FlareGather: out = flareGather(current, x, y); break;
                case EffectKernel::FlareLights: out = flareLights(p, current, x, y); break;
                case EffectKernel::FlareDraw: out = flareDraw(p, current, second, third, x, y); break;
                case EffectKernel::Shuffle: out = shuffled(p, current.fetch(x, y), second.fetch(x, y)); break;
                case EffectKernel::Paint: out = paint(p, current, second, x, y); break;
                case EffectKernel::DefocusCoc: out = defocusCoc(p, current.fetch(x, y)); break;
                case EffectKernel::DefocusPack: out = defocusPack(current, x, y); break;
                case EffectKernel::DefocusLevels: out = defocusLevels(p, current, second, x, y); break;
                case EffectKernel::DefocusGather: out = defocusGather(p, current, second, third, x, y); break;
                default: break; // no dispatch, or handled above
                }
            }
        }
        held.erase(held.end() - static_cast<std::ptrdiff_t>(inputs), held.end());
        current = std::move(next);
    }
    current.store(&working);
    return working;
}

EffectChain EffectChain::blank() {
    EffectChain chain;
    chain.append({EffectKernel::Fill, {0.0F, 0.0F, 0.0F, 0.0F}});
    return chain;
}

bool EffectChain::isBlank() const noexcept {
    return passes_.size() == 1 && passes_.front().kernel == EffectKernel::Fill &&
           passes_.front().parameters == std::vector<float>{0.0F, 0.0F, 0.0F, 0.0F};
}

EffectChain EffectChain::simplified() const {
    EffectChain result = *this;
    for (EffectPass& pass : result.passes_) {
        if (pass.kernel == EffectKernel::Transform &&
            pass.parameters.size() > 10) {
            pass.parameters[10] = 2.0F; // primitive sampling
        }
        if (pass.kernel == EffectKernel::MediaSource &&
            pass.parameters.size() >= MediaTransformStart + TransformFloats) {
            pass.parameters[MediaTransformStart + 10] = 2.0F;
        }
        if (pass.kernel == EffectKernel::LensDistort) {
            pass.parameters[LensProgram::Filter] = SampleFilter::Primitive;
        } else if (pass.kernel == EffectKernel::GridWarp) {
            pass.parameters[GridProgram::Filter] = SampleFilter::Primitive;
        } else if (pass.kernel == EffectKernel::CornerPin) {
            pass.parameters[PinProgram::Filter] = SampleFilter::Primitive;
        } else if (pass.kernel == EffectKernel::Displace) {
            pass.parameters[DisplaceProgram::Filter] = SampleFilter::Primitive;
        }
    }
    // The layers of a render keep sharing one recipe.
    std::vector<std::pair<const SceneRecipe*, std::shared_ptr<const SceneRecipe>>> replaced;
    for (EffectMediaRequest& request : result.media_) {
        if (request.plugin) {
            auto plugin = std::make_shared<OfxRecipe>(*request.plugin);
            changeChains(&plugin->pictures, [](EffectChain& chain) { chain = chain.simplified(); });
            plugin->finalize();
            request = pluginRequest(std::move(plugin));
            continue;
        }
        if (request.deep) {
            auto deep = std::make_shared<DeepRecipe>(*request.deep);
            changeChains(&deep->pictures, [](EffectChain& chain) { chain = chain.simplified(); });
            deep->finalize();
            const std::uint32_t layers = request.sceneLayers;
            request = deepRequest(std::move(deep), request.sceneLayer);
            request.sceneLayers = layers;
            continue;
        }
        if (!request.scene || request.scene->render.shading == Render3DOptions::Shading::Primitive) {
            continue;
        }
        std::shared_ptr<const SceneRecipe> primitive;
        for (const auto& entry : replaced) {
            if (entry.first == request.scene.get()) {
                primitive = entry.second;
            }
        }
        if (!primitive) {
            auto copy = std::make_shared<SceneRecipe>(*request.scene);
            copy->render.shading = Render3DOptions::Shading::Primitive;
            copy->finalize();
            replaced.emplace_back(request.scene.get(), copy);
            primitive = std::move(copy);
        }
        const std::uint32_t layers = request.sceneLayers;
        request = sceneRequest(std::move(primitive), request.sceneLayer, request.sceneNext);
        request.sceneLayers = layers;
    }
    return result;
}

bool EffectChain::appendLensDistortion(const std::array<float, 4>& k, float slopeRight, float slopeTop,
                                       float overscan, int filter, bool map) {
    if (k == std::array<float, 4>{0.0F, 0.0F, 0.0F, 0.0F}) {
        return true; // a pinhole: nothing to resample
    }
    if (!(slopeRight > 0.0F) || !(slopeTop > 0.0F) || !std::isfinite(overscan)) {
        return false;
    }
    for (const float c : k) {
        if (!std::isfinite(c)) {
            return false;
        }
    }
    const float wider = std::max(1.0F, overscan);
    std::vector<float> p(LensProgram::Floats, 0.0F);
    p[LensProgram::Across] = 2.0F * slopeRight;
    p[LensProgram::AcrossShift] = -slopeRight;
    p[LensProgram::Down] = 2.0F * slopeTop;
    p[LensProgram::DownShift] = -slopeTop;
    p[LensProgram::K1] = k[0];
    p[LensProgram::K1 + 1] = k[1];
    p[LensProgram::K1 + 3] = k[2];
    p[LensProgram::K1 + 4] = k[3];
    p[LensProgram::Mode] = static_cast<float>(static_cast<int>(map ? LensProgram::Output::RedistortMap : LensProgram::Output::Redistort));
    p[LensProgram::ReadAcross] = 0.5F / (slopeRight * wider);
    p[LensProgram::ReadAcrossShift] = 0.5F;
    p[LensProgram::ReadDown] = 0.5F / (slopeTop * wider);
    p[LensProgram::ReadDownShift] = 0.5F;
    p[LensProgram::Filter] = static_cast<float>(std::clamp(filter, 0, 2));
    p[LensProgram::Limit] = static_cast<float>(LensModel{k[0], k[1], 0.0, k[2], k[3]}.foldRadius2());
    return append({EffectKernel::LensDistort, std::move(p)});
}

EffectChain EffectChain::placedIn(const QSize& raster, const QRect& format, const QRect& picture) && {
    const QRect whole(QPoint(0, 0), raster);
    const bool moved = format != whole;
    if (!moved && picture == whole) {
        return std::move(*this);
    }
    const auto w = static_cast<float>(raster.width());
    const auto h = static_cast<float>(raster.height());
    const auto shares = [w, h](const QRect& rect) {
        return std::array<float, 4>{static_cast<float>(rect.x()) / w, static_cast<float>(rect.y()) / h,
                                    static_cast<float>(rect.width()) / w, static_cast<float>(rect.height()) / h};
    };
    const std::array<float, 4> f = shares(format);
    const auto across = [&f](float* value) { *value = *value * f[2] + f[0]; };
    const auto down = [&f](float* value) { *value = *value * f[3] + f[1]; };
    // From the middle of the picture to that of the format, pixels.
    const float shiftX = 0.5F * w - static_cast<float>(format.x()) - 0.5F * static_cast<float>(format.width());
    const float shiftY = 0.5F * h - static_cast<float>(format.y()) - 0.5F * static_cast<float>(format.height());
    // A sampling matrix of the format as one of the picture: A^-1 M A with A
    // from its motion space to that of the format. The last row of A is 0 0 1,
    // so the third coordinate (a camera distance) stays what it is.
    const auto conjugate = [&](float* m) {
        const double s = static_cast<double>(raster.height()) / format.height();
        const double tx = static_cast<double>(shiftX) / format.height();
        const double ty = static_cast<double>(shiftY) / format.height();
        double a[9];
        for (int row = 0; row < 3; ++row) {
            const float* from = m + row * 3;
            a[row * 3] = from[0] * s;
            a[row * 3 + 1] = from[1] * s;
            a[row * 3 + 2] = from[0] * tx + from[1] * ty + from[2];
        }
        for (int column = 0; column < 3; ++column) {
            m[column] = static_cast<float>((a[column] - tx * a[6 + column]) / s);
            m[3 + column] = static_cast<float>((a[3 + column] - ty * a[6 + column]) / s);
            m[6 + column] = static_cast<float>(a[6 + column]);
        }
    };
    for (EffectPass& pass : passes_) {
        std::vector<float>& p = pass.parameters;
        if (pass.kernel == EffectKernel::MediaSource) {
            const std::array<float, 4> place = mediaFitOf(p[1]) == MediaFit::InPlace ? shares(picture) : f;
            std::copy(place.begin(), place.end(), p.begin() + MediaFormat);
            if (moved && p.size() >= MediaTransformStart + TransformFloats) {
                conjugate(p.data() + MediaTransformStart);
            }
        }
        if (!moved) {
            continue;
        }
        switch (pass.kernel) {
        case EffectKernel::Transform: conjugate(p.data()); break;
        case EffectKernel::CornerPin:
            for (std::size_t matrix = PinProgram::Matrices; matrix + 9 <= p.size(); matrix += 9) {
                conjugate(p.data() + matrix);
            }
            break;
        case EffectKernel::Vignette: std::copy(f.begin(), f.end(), p.begin() + VignetteFormat); break;
        case EffectKernel::PixelMath:
            std::copy(f.begin(), f.end(), p.begin() + static_cast<std::ptrdiff_t>(pixelMathFormat(p)));
            break;
        case EffectKernel::GridWarp: std::copy(f.begin(), f.end(), p.begin() + GridProgram::Format); break;
        case EffectKernel::DefocusGather: std::copy(f.begin(), f.end(), p.begin() + DefocusProgram::Format); break;
        case EffectKernel::FlareDraw: std::copy(f.begin(), f.end(), p.begin() + FlareProgram::FormatX); break;
        case EffectKernel::MaskShape:
            across(&p[1]);
            down(&p[2]);
            p[3] *= f[2];
            p[4] *= f[3];
            break;
        case EffectKernel::MaskSpline:
            for (std::size_t point = 4; point + 1 < MaskSplineCurve; point += 2) {
                across(&p[point]);
                down(&p[point + 1]);
            }
            break;
        case EffectKernel::MaskPath: MaskPathProgram::place(&p, f); break;
        case EffectKernel::Paint: PaintProgram::place(&p, f, {w, h}); break;
        case EffectKernel::Text: TextProgram::place(&p, {shiftX, shiftY}, raster, format.size()); break;
        case EffectKernel::LensDistort: {
            p[LensProgram::Across] /= f[2];
            p[LensProgram::AcrossShift] -= f[0] * p[LensProgram::Across];
            p[LensProgram::Down] /= f[3];
            p[LensProgram::DownShift] -= f[1] * p[LensProgram::Down];
            if (p[LensProgram::Mode] < 1.5F) { // a map tells shares of the format
                p[LensProgram::ReadAcross] *= f[2];
                across(&p[LensProgram::ReadAcrossShift]);
                p[LensProgram::ReadDown] *= f[3];
                down(&p[LensProgram::ReadDownShift]);
            }
            break;
        }
        default: break;
        }
    }
    return std::move(*this);
}
