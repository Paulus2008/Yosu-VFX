#pragma once

#include "backend/Geometry/LensModel.h"
#include "backend/Scene3D/Math/Matrix4.h"

#include <array>
#include <cstdint>

// How the filmback (gate) is fitted into the render resolution when their
// aspect ratios differ.
enum class FilmFit : std::uint8_t {
    Horizontal = 0, // the gate width fills the image width (Maya/Nuke default)
    Vertical = 1,   // the gate height fills the image height
    Fill = 2,       // the gate covers the image (the larger side is cropped)
    Overscan = 3    // the whole gate is visible (bars along the smaller side)
};
inline constexpr int FilmFitCount = 4;

// Lens distortion (Brown-Conrady, the Camera Tracker (3D) model) in
// normalised image coordinates (x, y) = (X / Z, Y / Z), +y down, i.e. in
// units of the focal length:
//   r2 = x^2 + y^2, radial = 1 + k1 r2 + k2 r2^2
//   xd = x radial + 2 p1 x y + p2 (r2 + 2 x^2)
//   yd = y radial + p1 (r2 + 2 y^2) + 2 p2 x y
// The render itself is a pinhole (undistorted); Render 3D distorts its
// picture afterwards (EffectKernel::LensDistort), so CG lines up with the
// filmed plate whose lens the tracker solved.
struct LensDistortion {
    float k1 = 0.0F;
    float k2 = 0.0F;
    float p1 = 0.0F;
    float p2 = 0.0F;

    bool isActive() const noexcept { return k1 != 0.0F || k2 != 0.0F || p1 != 0.0F || p2 != 0.0F; }
    std::array<float, 4> coefficients() const noexcept { return {k1, k2, p1, p2}; }
    static LensDistortion fromCoefficients(const std::array<float, 4>& c) noexcept {
        return {c[0], c[1], c[2], c[3]};
    }
    LensModel model() const noexcept { return {k1, k2, 0.0, p1, p2}; }
    void distort(double x, double y, double* xd, double* yd) const;
    // The inverse (LensModel); a position the lens cannot show stays.
    void undistort(double xd, double yd, double* x, double* y) const;
    // How much wider than the picture the undistorted render must be so
    // the distorted picture has no empty border: the largest ratio of the
    // undistorted to the distorted position along the picture edge (barrel
    // distortion pulls content in from outside the frame). 1 when nothing
    // comes from outside (pincushion), at most MaximumOverscan.
    float overscan(float slopeRight, float slopeTop) const;
    static constexpr float MaximumOverscan = 2.0F;

    bool operator==(const LensDistortion& o) const { return coefficients() == o.coefficients(); }
    bool operator!=(const LensDistortion& o) const { return !(*this == o); }
};

// Physical optics of a perspective camera. Plain data, shared by the
// scene, the project values of the Camera3D node and the settings.
struct CameraOptics {
    float focalLengthMm = 35.0F;
    float filmbackWidthMm = 36.0F;  // full frame 36 x 24 mm
    float filmbackHeightMm = 24.0F;
    float pixelAspect = 1.0F;       // width / height of one pixel (anamorphic 2.0)
    float nearClip = 0.1F;          // metres, > 0
    float farClip = 10000.0F;       // metres, > nearClip
    FilmFit fit = FilmFit::Horizontal;
    // Applied to the rendered picture (Render 3D), never to the projection.
    LensDistortion distortion;

    bool operator==(const CameraOptics& o) const {
        return focalLengthMm == o.focalLengthMm && filmbackWidthMm == o.filmbackWidthMm &&
               filmbackHeightMm == o.filmbackHeightMm && pixelAspect == o.pixelAspect &&
               nearClip == o.nearClip && farClip == o.farClip && fit == o.fit && distortion == o.distortion;
    }
    bool operator!=(const CameraOptics& o) const { return !(*this == o); }

    // Values clamped into a usable range (positive sizes, near < far).
    CameraOptics sanitized() const;
};

// A scene without a camera is seen from here on the Z axis, looking at the origin.
inline constexpr float DefaultCameraDistance = 5.0F;

// Half extents of the image plane at distance 1 (tan of the half field of
// view) for an image of `width` x `height` pixels.
struct FrustumSlope {
    float right = 1.0F;
    float top = 1.0F;
};
FrustumSlope frustumSlope(const CameraOptics& optics, int width, int height);
// Horizontal field of view of the image in degrees.
float horizontalFieldOfView(const CameraOptics& optics, int width, int height);

// Vulkan projection with reversed Z for the best float depth precision:
// clip space x right, y *down* (row 0 of the image is the top), depth 1 at
// the near plane and 0 at the far plane (compare GREATER, clear 0). A
// point p in camera space (looking along -Z) lands at NDC = P * p / w.
Mat4 projectionMatrix(const CameraOptics& optics, int width, int height);
// The view matrix V of a camera: the inverse of its world matrix.
Mat4 viewMatrix(const Mat4& cameraWorld);

// Linear eye depth (metres along -Z) from a reversed-Z depth sample.
float linearDepth(const CameraOptics& optics, float depthSample);
