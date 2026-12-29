#include "CameraTrackBinding.h"

#include "CameraTrackerParameters.h"
#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Scene3D/Model/Camera3D.h"

#include <algorithm>
#include <cmath>

namespace CameraTrackBinding {

using namespace CameraGeometry;

namespace {

constexpr double Pi = 3.14159265358979323846;

float valueAt(const std::vector<float>& values, int index, float fallback) {
    return index < static_cast<int>(values.size()) ? values[static_cast<std::size_t>(index)] : fallback;
}

int orderOf(const std::vector<float>& camera) {
    return std::clamp(static_cast<int>(std::lround(valueAt(camera, SceneValues::RotationOrderChoice, 0.0F))), 0, 5);
}

CameraOptics opticsOf(const std::vector<float>& camera) {
    CameraOptics optics;
    optics.focalLengthMm = valueAt(camera, SceneValues::FocalLength, 35.0F);
    optics.filmbackWidthMm = valueAt(camera, SceneValues::FilmbackWidth, 36.0F);
    optics.filmbackHeightMm = valueAt(camera, SceneValues::FilmbackHeight, 24.0F);
    optics.pixelAspect = valueAt(camera, SceneValues::PixelAspect, 1.0F);
    optics.fit = static_cast<FilmFit>(
        std::clamp(static_cast<int>(std::lround(valueAt(camera, SceneValues::FilmFitChoice, 0.0F))), 0, FilmFitCount - 1));
    return optics;
}

// The camera's focal length (mm) that gives it the tracked horizontal
// field of view: the frustum slope scales with 1 / focal in every fit.
float matchedFocal(const std::vector<float>& camera, const CameraTrackData& data, const CameraTrackFrame& frame,
                   float pictureAspect) {
    CameraOptics optics = opticsOf(camera);
    optics.focalLengthMm = 1.0F;
    const int height = 1000;
    const int width = std::max(1, static_cast<int>(std::lround(height * std::max(0.01F, pictureAspect))));
    const double slopeAtOne = frustumSlope(optics, width, height).right;
    const double tracked = std::tan(0.5 * horizontalFieldOfView(data, frame) * Pi / 180.0);
    return tracked > 1e-9 ? static_cast<float>(slopeAtOne / tracked) : valueAt(camera, SceneValues::FocalLength, 35.0F);
}

void writeTransform(std::vector<float>* values, const M3& rotation, const V3& translation, int order) {
    const V3 euler = eulerDegrees(rotation, order);
    std::vector<float>& v = *values;
    v[SceneValues::TranslateX] = static_cast<float>(translation.x);
    v[SceneValues::TranslateY] = static_cast<float>(translation.y);
    v[SceneValues::TranslateZ] = static_cast<float>(translation.z);
    v[SceneValues::RotateX] = static_cast<float>(euler.x);
    v[SceneValues::RotateY] = static_cast<float>(euler.y);
    v[SceneValues::RotateZ] = static_cast<float>(euler.z);
}

} // namespace

double horizontalFieldOfView(const CameraTrackData& data, const CameraTrackFrame& frame) {
    // tan(half) = (w / 2) / fx with fx = focal / filmback width * w.
    const double focal = frame.focalMm > 0.0 ? frame.focalMm : data.lens.focalMm;
    return 2.0 * std::atan(0.5 * data.lens.filmbackWidthMm / std::max(1e-6, focal)) * 180.0 / Pi;
}

std::vector<float> trackedCameraValues(std::vector<float> camera, const CameraTrackData& data,
                                       const CameraTrackFrame& frame, int mode, float pictureAspect) {
    if (camera.size() < static_cast<std::size_t>(SceneValues::CameraFloats)) {
        camera.resize(static_cast<std::size_t>(SceneValues::CameraFloats), 0.0F);
    }
    const int order = orderOf(camera);
    const M3 trackRotation = rotationOf(frame);
    const V3 trackPosition = positionOf(frame);
    M3 rotation = trackRotation;
    V3 translation = trackPosition;
    if (mode == CameraTrackModeValues::Offset) {
        // The camera's own local transform T * P * R * P^-1 (scale ignored:
        // a camera has no size), after the tracked pose.
        const V3 rotate{camera[SceneValues::RotateX], camera[SceneValues::RotateY], camera[SceneValues::RotateZ]};
        const V3 pivot{camera[SceneValues::PivotX], camera[SceneValues::PivotY], camera[SceneValues::PivotZ]};
        const V3 translate{camera[SceneValues::TranslateX], camera[SceneValues::TranslateY],
                           camera[SceneValues::TranslateZ]};
        const M3 local = CameraGeometry::eulerRotation(rotate, order);
        const V3 localTranslation = translate + pivot - local * pivot;
        rotation = trackRotation * local;
        translation = trackRotation * localTranslation + trackPosition;
    }
    writeTransform(&camera, rotation, translation, order);
    camera[SceneValues::ScaleX] = camera[SceneValues::ScaleY] = camera[SceneValues::ScaleZ] = 1.0F;
    camera[SceneValues::UniformScale] = 1.0F;
    camera[SceneValues::PivotX] = camera[SceneValues::PivotY] = camera[SceneValues::PivotZ] = 0.0F;
    camera[SceneValues::FocalLength] = matchedFocal(camera, data, frame, pictureAspect);
    return camera;
}

std::vector<BakedFrame> bakedFrames(const std::vector<float>& camera, const CameraTrackData& data,
                                    float pictureAspect) {
    std::vector<BakedFrame> frames;
    const int order = orderOf(camera);
    V3 previous;
    bool havePrevious = false;
    for (const CameraTrackFrame& frame : data.frames) {
        if (!frame.solved()) {
            continue;
        }
        const std::vector<float> values =
            trackedCameraValues(camera, data, frame, CameraTrackModeValues::Follow, pictureAspect);
        BakedFrame baked;
        baked.frame = frame.frame;
        const V3 euler = eulerDegrees(rotationOf(frame), order, havePrevious ? &previous : nullptr);
        previous = euler;
        havePrevious = true;
        baked.values[0] = values[SceneValues::TranslateX];
        baked.values[1] = values[SceneValues::TranslateY];
        baked.values[2] = values[SceneValues::TranslateZ];
        baked.values[3] = static_cast<float>(euler.x);
        baked.values[4] = static_cast<float>(euler.y);
        baked.values[5] = static_cast<float>(euler.z);
        baked.values[6] = values[SceneValues::FocalLength];
        frames.push_back(baked);
    }
    return frames;
}

const std::vector<int>& bakedValueIndices() {
    static const std::vector<int> indices{SceneValues::TranslateX, SceneValues::TranslateY, SceneValues::TranslateZ,
                                          SceneValues::RotateX,    SceneValues::RotateY,    SceneValues::RotateZ,
                                          SceneValues::FocalLength};
    return indices;
}

std::array<float, 4> lensDistortion(const CameraTrackData& data) {
    const CameraLens& lens = data.lens;
    return {static_cast<float>(lens.k1), static_cast<float>(lens.k2), static_cast<float>(lens.p1),
            static_cast<float>(lens.p2)};
}

Placement Placement::operator*(const Placement& inner) const {
    return {rotation * inner.rotation, rotation * inner.position + position};
}

Placement Placement::inverse() const {
    const M3 back = rotation.transposed();
    return {back, -(back * position)};
}

Placement placementOf(const std::vector<float>& camera) {
    const auto at = [&camera](int index) { return static_cast<double>(valueAt(camera, index, 0.0F)); };
    const M3 rotation = CameraGeometry::eulerRotation(
        {at(SceneValues::RotateX), at(SceneValues::RotateY), at(SceneValues::RotateZ)}, orderOf(camera));
    const V3 pivot{at(SceneValues::PivotX), at(SceneValues::PivotY), at(SceneValues::PivotZ)};
    const V3 translate{at(SceneValues::TranslateX), at(SceneValues::TranslateY), at(SceneValues::TranslateZ)};
    return {rotation, translate + pivot - rotation * pivot};
}

Placement defaultCameraPlacement() {
    return {M3(), {0.0, 0.0, static_cast<double>(DefaultCameraDistance)}};
}

Placement placementOf(const CameraTrackFrame& frame) {
    return {rotationOf(frame), positionOf(frame)};
}

std::vector<float> transformValues(const Placement& placement) {
    std::vector<float> values = defaultValues(sceneParameters(SceneOp::Transform));
    writeTransform(&values, placement.rotation, placement.position, orderOf(values));
    return values;
}

CameraLens lensOf(const std::vector<float>& camera, const std::array<float, 4>& distortion, float pictureAspect) {
    const int height = 1000;
    const int width = std::max(1, static_cast<int>(std::lround(height * std::max(0.01F, pictureAspect))));
    const FrustumSlope slope = frustumSlope(opticsOf(camera).sanitized(), width, height);
    CameraLens lens; // a gate as wide as the picture
    lens.focalMm = 0.5 * lens.filmbackWidthMm / static_cast<double>(slope.right);
    lens.filmbackHeightMm = lens.filmbackWidthMm / static_cast<double>(pictureAspect);
    lens.pixelAspect = (0.5 * height / static_cast<double>(slope.top)) / (0.5 * width / static_cast<double>(slope.right));
    lens.k1 = distortion[0];
    lens.k2 = distortion[1];
    lens.p1 = distortion[2];
    lens.p2 = distortion[3];
    return lens;
}

} // namespace CameraTrackBinding
