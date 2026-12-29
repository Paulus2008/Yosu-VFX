#pragma once

#include "FrameQuality.h"
#include "ImagePyramid.h"
#include "backend/Tracking/Model/MotionMatrix.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <cstdint>
#include <vector>

// One analysis picture, prepared once and used for the pair before and the
// pair after it: luma at the analysis size, its pyramid, the weights of the
// analysis region and mask (empty = everywhere) and its quality.
struct AnalysisFrame {
    LumaImage image;
    ImagePyramid pyramid;
    std::vector<float> weights;
    FrameQuality quality;

    bool isEmpty() const noexcept { return image.isEmpty(); }
    static AnalysisFrame prepare(LumaImage image, std::vector<float> weights, int pyramidLevels);
};

// A measured vector for the viewer's preview (motion space).
struct PreviewVector {
    float x0 = 0.0F;
    float y0 = 0.0F;
    float x1 = 0.0F;
    float y1 = 0.0F;
    bool inlier = false;
};

// The global motion between two pictures.
struct PairEstimate {
    MotionMatrix delta;        // earlier -> later, motion space
    float confidence = 0.0F;   // 0..1
    std::uint32_t flags = 0;   // TrackFlags (Measured, SceneCut, Dark, ...)
    int attempted = 0;         // grid points measured
    int vectors = 0;           // valid vectors
    int inliers = 0;           // vectors of the dominant motion
    double rms = 0.0;          // residual of the inliers, px of the analysis picture
    float histogramDistance = 0.0F;
    // Normalised cross-correlation of the pair aligned by `delta` (coarse
    // level): about 1 for the same content, about 0 for a cut; 1 if flat.
    float correlation = 1.0F;
    std::vector<PreviewVector> preview; // at most MaximumPreview, evenly picked
    static constexpr int MaximumPreview = 400;
};

// The robust core: dense grid flow over the whole picture (pyramidal, so
// both fine detail and large shifts are caught), then RANSAC + Huber IRLS
// for the dominant global motion of the chosen model. Foreground objects
// that move on their own and mismatches end up as outliers. When the
// perspective (or affine) fit has too little support, the next simpler
// model is fitted instead, so a weak frame degrades instead of exploding.
//
// The confidence combines the share of valid vectors, the weighted inlier
// share, the number of inliers, the residual, brightness and detail
// (motion blur lowers it). A scene cut (luma histogram jump that the
// vectors confirm) gives confidence 0 and the SceneCut flag.
PairEstimate estimatePair(const AnalysisFrame& previous, const AnalysisFrame& current,
                          const TrackAnalysisSettings& settings);
