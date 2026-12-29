#include "GlobalMotionEstimator.h"

#include "PyramidalFlow.h"
#include "RobustMotionFit.h"
#include "backend/Tracking/Model/MotionTrack.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace {

float smoothstep(float edge0, float edge1, float x) {
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0F, 1.0F);
    return t * t * (3.0F - 2.0F * t);
}

// Histogram distance above which a pair counts as a cut: sensitivity 0 ->
// 0.6 (only hard cuts), 1 -> 0.15.
float cutThreshold(float sensitivity) {
    return 0.6F - 0.45F * std::clamp(sensitivity, 0.0F, 1.0F);
}

// How well the later picture matches the earlier one moved by `delta`:
// normalised cross-correlation on a coarse pyramid level (so a small error
// of the motion does not matter), inside the analysis weights. Independent
// of brightness and contrast, so a fade or a dark frame still matches while
// a cut to another shot with the same luma histogram does not. 1 = equal,
// about 0 = unrelated; nullopt if too little overlaps.
std::optional<float> alignment(const AnalysisFrame& previous, const AnalysisFrame& current,
                               const MotionMatrix& delta) {
    const int level = std::min(2, std::min(previous.pyramid.levelCount(),
                                           current.pyramid.levelCount()) - 1);
    if (level < 0) {
        return std::nullopt;
    }
    const LumaImage& a = previous.pyramid.level(level);
    const LumaImage& b = current.pyramid.level(level);
    const double w = a.width;
    const double h = a.height;
    const int fullWidth = previous.image.width;
    const int scale = 1 << level;
    const bool weighted = previous.weights.size() == previous.image.pixels.size();
    double sa = 0.0, sb = 0.0, saa = 0.0, sbb = 0.0, sab = 0.0, n = 0.0;
    for (int y = 1; y < a.height - 1; y += 2) {
        for (int x = 1; x < a.width - 1; x += 2) {
            if (weighted) {
                const std::size_t full =
                    static_cast<std::size_t>(std::min(previous.image.height - 1, y * scale)) *
                        static_cast<std::size_t>(fullWidth) +
                    static_cast<std::size_t>(std::min(fullWidth - 1, x * scale));
                if (previous.weights[full] < 0.5F) {
                    continue;
                }
            }
            const auto [u, v] = pixelToMotion(x + 0.5, y + 0.5, w, h);
            const auto mapped = delta.map(u, v);
            if (!mapped) {
                continue;
            }
            const auto [px, py] = motionToPixel(mapped->first, mapped->second, w, h);
            if (px < 1.0 || py < 1.0 || px > w - 2.0 || py > h - 2.0) {
                continue;
            }
            const double va = a.at(x, y);
            const double vb = b.sample(static_cast<float>(px - 0.5), static_cast<float>(py - 0.5));
            sa += va;
            sb += vb;
            saa += va * va;
            sbb += vb * vb;
            sab += va * vb;
            n += 1.0;
        }
    }
    if (n < 32.0) {
        return std::nullopt;
    }
    const double covariance = sab / n - (sa / n) * (sb / n);
    const double varianceA = saa / n - (sa / n) * (sa / n);
    const double varianceB = sbb / n - (sb / n) * (sb / n);
    if (varianceA < 1e-10 || varianceB < 1e-10) {
        return std::nullopt; // flat: no statement
    }
    return static_cast<float>(covariance / std::sqrt(varianceA * varianceB));
}

MotionModel simpler(MotionModel model) {
    switch (model) {
    case MotionModel::Perspective: return MotionModel::Affine;
    case MotionModel::Affine: return MotionModel::TRS;
    default: return MotionModel::Translation;
    }
}

} // namespace

AnalysisFrame AnalysisFrame::prepare(LumaImage image, std::vector<float> weights, int pyramidLevels) {
    AnalysisFrame frame;
    frame.quality = FrameQuality::measure(image, weights);
    frame.pyramid = ImagePyramid(image, pyramidLevels);
    frame.image = std::move(image);
    frame.weights = std::move(weights);
    return frame;
}

PairEstimate estimatePair(const AnalysisFrame& previous, const AnalysisFrame& current,
                          const TrackAnalysisSettings& settings) {
    PairEstimate estimate;
    estimate.flags = TrackFlags::Measured;
    if (previous.isEmpty() || current.isEmpty() || previous.image.width != current.image.width ||
        previous.image.height != current.image.height) {
        estimate.flags |= TrackFlags::FitFailed;
        return estimate;
    }
    const double width = previous.image.width;
    const double height = previous.image.height;

    // Quality of both pictures.
    const float darkest = std::min(previous.quality.meanLuma, current.quality.meanLuma);
    const float leastDetail = std::min(previous.quality.detail, current.quality.detail);
    const float mostDetail = std::max(previous.quality.detail, current.quality.detail);
    const float detailRatio = mostDetail > 0.0F ? leastDetail / mostDetail : 0.0F;
    estimate.histogramDistance = histogramDistance(previous.quality, current.quality);
    if (darkest < 0.02F) {
        estimate.flags |= TrackFlags::Dark;
    }
    if (detailRatio < 0.45F || leastDetail < 0.0015F) {
        estimate.flags |= TrackFlags::Blurred;
    }

    // Dense grid flow.
    FlowSettings flow;
    flow.gridSpacing = settings.gridSpacing;
    flow.windowRadius = settings.windowRadius;
    const std::vector<FlowVector> vectors =
        measureFlow(previous.pyramid, current.pyramid, previous.weights, flow, &estimate.attempted);
    estimate.vectors = static_cast<int>(vectors.size());

    std::vector<Correspondence> points;
    points.reserve(vectors.size());
    for (const FlowVector& vector : vectors) {
        // Pixel index i is the pixel centre i + 0.5.
        const auto [x0, y0] = pixelToMotion(vector.x + 0.5, vector.y + 0.5, width, height);
        const auto [x1, y1] =
            pixelToMotion(vector.x + vector.dx + 0.5, vector.y + vector.dy + 0.5, width, height);
        points.push_back({x0, y0, x1, y1, std::max(1e-3, static_cast<double>(vector.weight))});
    }

    // Robust model fit, falling back to simpler models.
    RobustFitSettings fit;
    fit.threshold = 1.0 / height; // one pixel of the analysis picture
    RobustFitResult result;
    MotionModel model = settings.model;
    for (;;) {
        fit.model = model;
        result = fitMotion(points, fit);
        const int support = 4 * minimumPoints(model) + 4;
        if ((result.ok && result.inliers >= support) || model == MotionModel::Translation) {
            break;
        }
        model = simpler(model);
    }
    const int dof = 2 * minimumPoints(settings.model);
    if (!result.ok) {
        estimate.flags |= TrackFlags::FitFailed;
    }
    if (estimate.vectors < 3 * dof) {
        estimate.flags |= TrackFlags::FewVectors;
    }
    estimate.delta = result.ok ? result.motion : MotionMatrix::identity();
    estimate.inliers = result.inliers;
    estimate.rms = result.rms * height;

    // Confidence.
    const float validShare = estimate.attempted > 0
                                 ? static_cast<float>(estimate.vectors) /
                                       static_cast<float>(estimate.attempted)
                                 : 0.0F;
    const float countFactor =
        std::clamp(static_cast<float>(result.inliers) / static_cast<float>(6 * dof), 0.0F, 1.0F);
    const float residualFactor =
        1.0F - 0.5F * std::clamp(static_cast<float>(estimate.rms), 0.0F, 1.0F);
    const float brightness = smoothstep(0.01F, 0.04F, darkest);
    const float sharpness =
        smoothstep(0.2F, 0.6F, detailRatio) * smoothstep(0.0005F, 0.003F, leastDetail);
    float confidence = result.ok ? static_cast<float>(result.inlierWeight) *
                                       std::sqrt(validShare) * countFactor * residualFactor *
                                       brightness * sharpness
                                 : 0.0F;
    if (model != settings.model) {
        confidence *= 0.75F; // a simpler model than asked for
    }
    // The pictures aligned by the fit must actually match.
    const std::optional<float> correlation = alignment(previous, current, estimate.delta);
    estimate.correlation = correlation.value_or(1.0F);
    if (correlation) {
        confidence *= smoothstep(0.15F, 0.6F, *correlation);
    }

    // Scene cut: after the alignment the content is unrelated and the
    // vectors (or the luma histogram) agree that it is a new shot; or the
    // histogram jumps completely and nothing matches. A fade or a dark
    // frame keeps its correlation, so it is low confidence, not a cut.
    const float sensitivity = std::clamp(settings.cutSensitivity, 0.0F, 1.0F);
    const float threshold = cutThreshold(sensitivity);
    const bool histogramCut = estimate.histogramDistance > threshold;
    const bool vectorsBroken = !result.ok || result.inlierWeight < 0.35 || validShare < 0.25F;
    const bool unrelated = correlation && *correlation < 0.15F + 0.25F * sensitivity;
    const bool matched = correlation && *correlation > 0.5F;
    if ((unrelated && (vectorsBroken || histogramCut)) ||
        (!correlation && histogramCut && vectorsBroken) ||
        (estimate.histogramDistance > 0.9F && !matched)) {
        estimate.flags |= TrackFlags::SceneCut;
        confidence = 0.0F;
    }
    estimate.confidence = std::clamp(confidence, 0.0F, 1.0F);

    // Preview: evenly picked vectors.
    const std::size_t step =
        std::max<std::size_t>(1, (vectors.size() + PairEstimate::MaximumPreview - 1) /
                                     PairEstimate::MaximumPreview);
    for (std::size_t i = 0; i < points.size(); i += step) {
        const Correspondence& p = points[i];
        const bool inlier = i < result.inlierMask.size() && result.inlierMask[i] != 0;
        estimate.preview.push_back({static_cast<float>(p.x0), static_cast<float>(p.y0),
                                    static_cast<float>(p.x1), static_cast<float>(p.y1), inlier});
    }
    return estimate;
}
