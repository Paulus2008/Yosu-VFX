#pragma once

#include "Corners.h"
#include "backend/Tracking/Estimate/LumaFilter.h"

#include <vector>

// Value layout of transform.planartracker (catalog: Library/PlanarEffects.cpp).
// The corners are both what the user puts on the surface and what the analysis
// writes: at the reference frame the first, at all others its result.
namespace PlanarValues {
inline constexpr int Corners = 0;     // eight values
inline constexpr int Reference = 8;   // source frame the corners were placed at, -1 = where the analysis starts
inline constexpr int Against = 9;     // 0 the frame before, 1 the reference frame as well (no drift)
inline constexpr int Model = 10;      // MotionModel
inline constexpr int AnalysisSize = 11; // TrackerSettings::analysisHeight()
inline constexpr int PyramidLevels = 12;
inline constexpr int MinimumConfidence = 13;
inline constexpr int Matrix = 14;     // nine values, row by row: reference -> frame, motion space
inline constexpr int Confidence = 23;
inline constexpr int Prefilter = 24; // LumaFilter
inline constexpr int Count = 25;
} // namespace PlanarValues

struct PlanarSettings {
    MotionModel model = MotionModel::Perspective;
    bool againstReference = true;
    int analysisHeight = 540; // 0 = the source's own
    int pyramidLevels = 4;
    float minimumConfidence = 0.5F;
    LumaFilter filter = LumaFilter::None;

    static PlanarSettings fromValues(const std::vector<float>& values);
};

namespace PlanarResult {
Corners corners(const std::vector<float>& values);
MotionMatrix matrix(const std::vector<float>& values);
} // namespace PlanarResult
