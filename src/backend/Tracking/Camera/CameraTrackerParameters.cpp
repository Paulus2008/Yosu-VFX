#include "CameraTrackerParameters.h"

#include "backend/Scene3D/Graph/SceneManagers.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <algorithm>
#include <cmath>

namespace {

float at(const std::vector<float>& values, int index, float fallback) {
    return index >= 0 && index < static_cast<int>(values.size()) && std::isfinite(values[static_cast<std::size_t>(index)])
               ? values[static_cast<std::size_t>(index)]
               : fallback;
}

int whole(const std::vector<float>& values, int index, int fallback) {
    return static_cast<int>(std::lround(at(values, index, static_cast<float>(fallback))));
}

} // namespace

std::uint64_t FeatureTrackSettings::hash() const {
    TrackHash hash;
    hash.add("features/1", 10);
    hash.add(insideMask ? 1 : 0).add(analysisHeight).add(featureCount).add(minimumDistance).add(windowRadius);
    hash.add(pyramidLevels).add(roundTrip).add(cutSensitivity).add(minimumTracks);
    return hash.value();
}

std::uint64_t CameraSolveSettings::hash() const {
    TrackHash hash;
    hash.add("solve/1", 7);
    hash.add(focalMm).add(filmbackWidthMm).add(filmbackHeightMm).add(pixelAspect).add(solveFocal ? 1 : 0);
    hash.add(static_cast<int>(distortion)).add(k1).add(k2).add(p1).add(p2).add(outlierThreshold).add(keyframeSpacing);
    return hash.value();
}

std::uint64_t CameraAlignSettings::hash() const {
    TrackHash hash;
    hash.add("align/1", 7);
    hash.add(static_cast<int>(ground));
    for (const std::int32_t point : groundPoints) {
        hash.add(point);
    }
    hash.add(origin).add(axis).add(scaleA).add(scaleB).add(scaleDistance).add(cameraHeight);
    if (object) {
        hash.add("object", 6).add(objectDistance);
    }
    return hash.value();
}

namespace CameraTrackerSettings {

using namespace CameraTrackerValues;

FeatureTrackSettings features(const std::vector<float>& values) {
    FeatureTrackSettings settings;
    settings.insideMask = whole(values, MaskMode, 0) == 1;
    settings.analysisHeight = TrackerSettings::analysisHeight(whole(values, AnalysisSize, 1));
    settings.featureCount = std::clamp(whole(values, FeatureCount, 400), 16, 4000);
    settings.minimumDistance = std::clamp(whole(values, MinimumDistance, 12), 2, 128);
    settings.windowRadius = std::clamp(whole(values, WindowRadius, 7), 2, 15);
    settings.pyramidLevels = std::clamp(whole(values, PyramidLevels, 4), 1, 6);
    settings.roundTrip = std::clamp(at(values, RoundTrip, 0.5F), 0.05F, 10.0F);
    settings.cutSensitivity = std::clamp(at(values, CutSensitivity, 0.5F), 0.0F, 1.0F);
    settings.minimumTracks = std::clamp(whole(values, MinimumTracks, 24), 8, 1000);
    return settings;
}

CameraSolveSettings solve(const std::vector<float>& values) {
    CameraSolveSettings settings;
    settings.focalMm = std::max(1.0F, at(values, FocalLength, 35.0F));
    settings.filmbackWidthMm = std::max(0.5F, at(values, FilmbackWidth, 36.0F));
    settings.filmbackHeightMm = std::max(0.5F, at(values, FilmbackHeight, 24.0F));
    settings.pixelAspect = std::max(0.1F, at(values, PixelAspect, 1.0F));
    // A profile (other than "From camera") sets the gate and pixel aspect.
    const std::vector<CameraProfile>& profiles = cameraProfiles();
    const int profile = whole(values, Profile, 0);
    if (profile > 0 && profile < static_cast<int>(profiles.size())) {
        settings.filmbackWidthMm = profiles[static_cast<std::size_t>(profile)].filmbackWidthMm;
        settings.filmbackHeightMm = profiles[static_cast<std::size_t>(profile)].filmbackHeightMm;
        settings.pixelAspect = profiles[static_cast<std::size_t>(profile)].pixelAspect;
    }
    settings.solveFocal = whole(values, FocalMode, 0) == 1;
    settings.distortion = static_cast<CameraDistortionMode>(
        std::clamp(whole(values, DistortionMode, 0), 0, CameraDistortionModeCount - 1));
    if (settings.distortion != CameraDistortionMode::Off) {
        settings.k1 = at(values, K1, 0.0F);
        settings.k2 = at(values, K2, 0.0F);
        settings.p1 = at(values, P1, 0.0F);
        settings.p2 = at(values, P2, 0.0F);
    }
    settings.outlierThreshold = std::clamp(at(values, OutlierThreshold, 2.0F), 0.25F, 50.0F);
    settings.keyframeSpacing = std::clamp(at(values, KeyframeSpacing, 3.0F), 0.25F, 50.0F) / 100.0;
    return settings;
}

CameraAlignSettings align(const std::vector<float>& values) {
    CameraAlignSettings settings;
    settings.ground = static_cast<CameraGroundMode>(std::clamp(whole(values, Ground, 1), 0, 2));
    settings.groundPoints[0] = whole(values, GroundA, -1);
    settings.groundPoints[1] = whole(values, GroundB, -1);
    settings.groundPoints[2] = whole(values, GroundC, -1);
    settings.origin = whole(values, OriginPoint, -1);
    settings.axis = whole(values, AxisPoint, -1);
    settings.scaleA = whole(values, ScalePointA, -1);
    settings.scaleB = whole(values, ScalePointB, -1);
    settings.scaleDistance = std::max(1e-4F, at(values, ScaleDistance, 1.0F));
    settings.cameraHeight = std::max(1e-3F, at(values, CameraHeight, 1.7F));
    return settings;
}

CameraAlignSettings alignObject(const std::vector<float>& values) {
    CameraAlignSettings settings;
    settings.object = true;
    settings.ground = CameraGroundMode::Off;
    settings.origin = whole(values, ObjectTrackerValues::OriginPoint, -1);
    settings.axis = whole(values, ObjectTrackerValues::AxisPoint, -1);
    settings.scaleA = whole(values, ObjectTrackerValues::ScalePointA, -1);
    settings.scaleB = whole(values, ObjectTrackerValues::ScalePointB, -1);
    settings.scaleDistance = std::max(1e-4F, at(values, ObjectTrackerValues::ScaleDistance, 1.0F));
    settings.objectDistance = std::max(1e-3F, at(values, ObjectTrackerValues::Distance, 5.0F));
    return settings;
}

} // namespace CameraTrackerSettings
