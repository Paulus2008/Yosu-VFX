#include "TrackerParameters.h"

#include "backend/Geometry/Transform2D.h"

#include <algorithm>
#include <cmath>

namespace {

float valueAt(const std::vector<float>& values, int index, float fallback) {
    return index >= 0 && index < static_cast<int>(values.size())
               ? values[static_cast<std::size_t>(index)]
               : fallback;
}

int rounded(const std::vector<float>& values, int index, int fallback) {
    return static_cast<int>(std::lround(valueAt(values, index, static_cast<float>(fallback))));
}

} // namespace

bool TrackRegion::contains(double px, double py, double w, double h) const {
    // The rectangle mask's geometry: centre and size relative to the
    // picture, the rotation in picture pixels.
    const double cx = static_cast<double>(x) * w;
    const double cy = static_cast<double>(y) * h;
    const double hx = 0.5 * static_cast<double>(width) * w;
    const double hy = 0.5 * static_cast<double>(height) * h;
    const auto [c, s] = Turn2D::ofDegrees(rotation);
    const double dx = px - cx;
    const double dy = py - cy;
    const double u = c * dx + s * dy;
    const double v = c * dy - s * dx;
    const bool inside = std::abs(u) <= hx && std::abs(v) <= hy;
    return inside != exclude;
}

std::uint64_t TrackAnalysisSettings::hash() const {
    TrackHash h;
    h.add(static_cast<int>(model))
        .add(analysisHeight)
        .add(pyramidLevels)
        .add(gridSpacing)
        .add(windowRadius)
        .add(cutSensitivity)
        .add(3); // version of the estimator: bump when its results change
    return h.value();
}

namespace TrackerSettings {

int analysisHeight(int choice) {
    switch (choice) {
    case 0: return 270;
    case 1: return 540;
    case 2: return 1080;
    default: return 0;
    }
}

TrackRegion region(const std::vector<float>& values) {
    TrackRegion region;
    region.x = valueAt(values, TrackerValues::RegionX, 0.5F);
    region.y = valueAt(values, TrackerValues::RegionY, 0.5F);
    region.width = valueAt(values, TrackerValues::RegionWidth, 1.0F);
    region.height = valueAt(values, TrackerValues::RegionHeight, 1.0F);
    region.rotation = valueAt(values, TrackerValues::RegionRotation, 0.0F);
    region.exclude = rounded(values, TrackerValues::RegionMode, 0) == 1;
    return region;
}

TrackAnalysisSettings analysis(const std::vector<float>& values) {
    TrackAnalysisSettings settings;
    settings.model = motionModelFromIndex(rounded(values, TrackerValues::Model, 1));
    settings.analysisHeight = analysisHeight(rounded(values, TrackerValues::AnalysisSize, 1));
    settings.pyramidLevels = std::clamp(rounded(values, TrackerValues::PyramidLevels, 4), 1, 6);
    settings.gridSpacing = std::clamp(rounded(values, TrackerValues::GridSpacing, 16), 4, 128);
    settings.windowRadius = std::clamp(rounded(values, TrackerValues::WindowRadius, 7), 2, 20);
    settings.cutSensitivity =
        std::clamp(valueAt(values, TrackerValues::CutSensitivity, 0.5F), 0.0F, 1.0F);
    return settings;
}

TrackKeySettings keys(const std::vector<float>& values) {
    TrackKeySettings settings;
    settings.model = motionModelFromIndex(rounded(values, TrackerValues::Model, 1));
    settings.minimumConfidence =
        std::clamp(valueAt(values, TrackerValues::MinimumConfidence, 0.3F), 0.0F, 1.0F);
    settings.smoothing = std::max(0, rounded(values, TrackerValues::Smoothing, 0));
    settings.jitterOnly = rounded(values, TrackerValues::Output, 0) == 1;
    settings.stabilizeSmoothing =
        std::max(1, rounded(values, TrackerValues::StabilizeSmoothing, 15));
    settings.tolerance = std::max(0.0F, valueAt(values, TrackerValues::KeyTolerance, 0.0005F));
    settings.markers = rounded(values, TrackerValues::Markers, 1) == 1;
    settings.referenceFrame = rounded(values, TrackerValues::ReferenceFrame, -1);
    return settings;
}

MotionParameters motion(const std::vector<float>& values) {
    MotionParameters parameters;
    for (int i = 0; i < MotionParameters::Count; ++i) {
        parameters.set(i, static_cast<double>(valueAt(
                              values, TrackerValues::FirstMotion + i,
                              static_cast<float>(MotionParameters::identityValue(i)))));
    }
    return parameters;
}

} // namespace TrackerSettings
