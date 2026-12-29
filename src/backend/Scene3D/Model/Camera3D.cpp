#include "Camera3D.h"

#include <algorithm>
#include <cmath>

CameraOptics CameraOptics::sanitized() const {
    CameraOptics result = *this;
    const auto positive = [](float value, float fallback) {
        return std::isfinite(value) && value > 0.0F ? value : fallback;
    };
    result.focalLengthMm = positive(focalLengthMm, 35.0F);
    result.filmbackWidthMm = positive(filmbackWidthMm, 36.0F);
    result.filmbackHeightMm = positive(filmbackHeightMm, 24.0F);
    result.pixelAspect = positive(pixelAspect, 1.0F);
    result.nearClip = std::max(positive(nearClip, 0.1F), 1.0e-5F);
    result.farClip = positive(farClip, 10000.0F);
    if (result.farClip <= result.nearClip * 1.0001F) {
        result.farClip = result.nearClip * 1000.0F;
    }
    const int fitIndex = static_cast<int>(fit);
    result.fit = fitIndex >= 0 && fitIndex < FilmFitCount ? fit : FilmFit::Horizontal;
    for (const float c : distortion.coefficients()) {
        if (!std::isfinite(c)) {
            result.distortion = {};
        }
    }
    return result;
}

FrustumSlope frustumSlope(const CameraOptics& input, int width, int height) {
    const CameraOptics optics = input.sanitized();
    // Display aspect of the image: anamorphic pixels widen it.
    const float imageAspect =
        static_cast<float>(std::max(width, 1)) * optics.pixelAspect / static_cast<float>(std::max(height, 1));
    const float gateRight = 0.5F * optics.filmbackWidthMm / optics.focalLengthMm;
    const float gateTop = 0.5F * optics.filmbackHeightMm / optics.focalLengthMm;
    const float gateAspect = gateRight / gateTop;
    bool horizontal = true;
    switch (optics.fit) {
    case FilmFit::Horizontal: horizontal = true; break;
    case FilmFit::Vertical: horizontal = false; break;
    case FilmFit::Fill: horizontal = imageAspect >= gateAspect; break;
    case FilmFit::Overscan: horizontal = imageAspect < gateAspect; break;
    }
    FrustumSlope slope;
    if (horizontal) {
        slope.right = gateRight;
        slope.top = gateRight / imageAspect;
    } else {
        slope.top = gateTop;
        slope.right = gateTop * imageAspect;
    }
    return slope;
}

float horizontalFieldOfView(const CameraOptics& optics, int width, int height) {
    return 2.0F * std::atan(frustumSlope(optics, width, height).right) * 180.0F /
           3.14159265358979323846F;
}

Mat4 projectionMatrix(const CameraOptics& input, int width, int height) {
    const CameraOptics optics = input.sanitized();
    const FrustumSlope slope = frustumSlope(optics, width, height);
    const float n = optics.nearClip;
    const float f = optics.farClip;
    Mat4 p;
    p.m.fill(0.0F);
    p.at(0, 0) = 1.0F / slope.right;
    p.at(1, 1) = -1.0F / slope.top; // Vulkan: +y is down in clip space
    // Reversed Z: z_clip = (n z + n f) / (f - n), w = -z maps z = -n to
    // depth 1 and z = -f to depth 0.
    p.at(2, 2) = n / (f - n);
    p.at(2, 3) = n * f / (f - n);
    p.at(3, 2) = -1.0F;
    return p;
}

Mat4 viewMatrix(const Mat4& cameraWorld) {
    return inverted(cameraWorld);
}

float linearDepth(const CameraOptics& input, float depthSample) {
    const CameraOptics optics = input.sanitized();
    const float n = optics.nearClip;
    const float f = optics.farClip;
    // depth = (n z + n f) / (-z (f - n)) with z = -d  ->  d = n f / (depth (f - n) + n)
    const float denominator = depthSample * (f - n) + n;
    return denominator > 0.0F ? n * f / denominator : f;
}

void LensDistortion::distort(double x, double y, double* xd, double* yd) const {
    const LensModel::Point to = model().distort(x, y);
    *xd = to.x;
    *yd = to.y;
}

void LensDistortion::undistort(double xd, double yd, double* x, double* y) const {
    const LensModel::Point from = isActive() ? model().undistort(xd, yd).value_or(LensModel::Point{xd, yd}) : LensModel::Point{xd, yd};
    *x = from.x;
    *y = from.y;
}

float LensDistortion::overscan(float slopeRight, float slopeTop) const {
    if (!isActive() || !(slopeRight > 0.0F) || !(slopeTop > 0.0F)) {
        return 1.0F;
    }
    // Walk the picture edge (distorted positions) and see where each
    // pixel's content lies in the undistorted render.
    constexpr int Steps = 64;
    double needed = 1.0;
    const LensModel lens = model();
    const double limit = lens.foldRadius2();
    for (int edge = 0; edge < 4; ++edge) {
        for (int i = 0; i <= Steps; ++i) {
            const double t = -1.0 + 2.0 * i / Steps;
            const double nx = edge < 2 ? (edge == 0 ? -1.0 : 1.0) : t;
            const double ny = edge < 2 ? t : (edge == 2 ? -1.0 : 1.0);
            const std::optional<LensModel::Point> at = lens.undistort(nx * slopeRight, ny * slopeTop, limit);
            if (!at) {
                return MaximumOverscan;
            }
            needed = std::max({needed, std::abs(at->x) / slopeRight, std::abs(at->y) / slopeTop});
        }
    }
    if (needed <= 1.0) {
        return 1.0F; // nothing comes from outside the frame
    }
    // A margin for the filter taps, rounded up to 1/1000.
    return static_cast<float>(std::min<double>(MaximumOverscan, std::ceil((needed + 2e-3) * 1000.0) / 1000.0));
}
