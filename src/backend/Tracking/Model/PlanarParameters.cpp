#include "PlanarParameters.h"

#include "TrackerParameters.h"

#include <algorithm>
#include <cmath>

PlanarSettings PlanarSettings::fromValues(const std::vector<float>& values) {
    PlanarSettings settings;
    if (values.size() < static_cast<std::size_t>(PlanarValues::Count)) {
        return settings;
    }
    const auto whole = [&values](int index) { return static_cast<int>(std::lround(values[static_cast<std::size_t>(index)])); };
    settings.model = motionModelFromIndex(whole(PlanarValues::Model));
    settings.againstReference = whole(PlanarValues::Against) == 1;
    settings.analysisHeight = TrackerSettings::analysisHeight(whole(PlanarValues::AnalysisSize));
    settings.pyramidLevels = std::clamp(whole(PlanarValues::PyramidLevels), 1, 6);
    settings.minimumConfidence = values[PlanarValues::MinimumConfidence];
    settings.filter = static_cast<LumaFilter>(std::clamp(whole(PlanarValues::Prefilter), 0, 2));
    return settings;
}

namespace PlanarResult {

Corners corners(const std::vector<float>& values) {
    Corners result = CornerGeometry::WholePicture;
    if (values.size() >= result.size()) {
        std::copy_n(values.begin() + PlanarValues::Corners, result.size(), result.begin());
    }
    return result;
}

MotionMatrix matrix(const std::vector<float>& values) {
    MotionMatrix result;
    if (values.size() >= static_cast<std::size_t>(PlanarValues::Count)) {
        std::copy_n(values.begin() + PlanarValues::Matrix, result.m.size(), result.m.begin());
    }
    return result;
}

} // namespace PlanarResult
