#pragma once

#include <array>
#include <optional>
#include <utility>

// Geometry of the tracker in "motion space": a picture position measured in
// picture heights from the picture centre, x right, y down. A 1920x1080
// pixel centre (959.5, 539.5) is (-0.000463, -0.000463); the right edge is
// at +0.889. The unit makes the motion independent of the analysis
// resolution (proxy, full size) and keeps rotations true on any aspect
// ratio; the Transform kernel converts it to pixels of the picture it runs on.
//
// Pure C++ (no Qt): the analysis, the keyframe writer, the effect builders
// and the kernels share it.

// The motion models the analysis can fit, by degrees of freedom.
enum class MotionModel : int {
    Translation = 0, // tx, ty
    TRS = 1,         // translation, rotation, uniform scale (similarity)
    Affine = 2,      // + independent scale and shear
    Perspective = 3  // planar homography (8 DOF)
};
inline constexpr int MotionModelCount = 4;

// Correspondences a model needs at least (the RANSAC sample size).
int minimumPoints(MotionModel model) noexcept;
const char* motionModelId(MotionModel model) noexcept;
MotionModel motionModelFromIndex(int index) noexcept;

// A 3x3 projective matrix, row major, mapping column vectors (x, y, 1).
struct MotionMatrix {
    std::array<double, 9> m{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};

    static MotionMatrix identity() { return {}; }
    static MotionMatrix translation(double tx, double ty);
    static MotionMatrix scaling(double sx, double sy);

    // this * other: `other` first, then this.
    MotionMatrix operator*(const MotionMatrix& other) const;
    bool operator==(const MotionMatrix& other) const { return m == other.m; }
    bool operator!=(const MotionMatrix& other) const { return !(*this == other); }

    std::optional<MotionMatrix> inverse() const;
    // Scaled so that m[8] = 1 (a homography is defined up to scale).
    MotionMatrix normalized() const;
    // The image of (x, y); nullopt behind the projection centre (w <= 0).
    std::optional<std::pair<double, double>> map(double x, double y) const;
    bool isFinite() const noexcept;
    // Within `tolerance` of the identity in every entry (after normalising).
    bool isIdentity(double tolerance = 1e-9) const;
    // Largest entry difference (after normalising both).
    double distance(const MotionMatrix& other) const;
};

// A matrix as the parameters the keyframes animate:
//   H = [ R(rotation) * [[scaleX, shear], [0, scaleY]]   (tx, ty) ]
//       [ perspectiveX  perspectiveY                     1        ]
// Rotation in degrees (positive = clockwise on screen, y is down). Every
// normalised homography with a positive determinant of its 2x2 part has
// exactly one such form, so matrix() and fromMatrix() round-trip.
struct MotionParameters {
    double tx = 0.0;
    double ty = 0.0;
    double rotation = 0.0;
    double scaleX = 1.0;
    double scaleY = 1.0;
    double shear = 0.0;
    double perspectiveX = 0.0;
    double perspectiveY = 0.0;

    MotionMatrix matrix() const;
    static MotionParameters fromMatrix(const MotionMatrix& matrix);
    // The parameters reduced to what `model` can express (TRS: uniform scale,
    // no shear; Translation: translation only; ...).
    MotionParameters restricted(MotionModel model) const;
    // Identity + amount * (this - identity): partial motion (0 = none).
    MotionParameters scaled(double amount) const;

    static constexpr int Count = 8;
    double at(int index) const;
    void set(int index, double value);
    static double identityValue(int index) noexcept;

    bool operator==(const MotionParameters& other) const;
};

// Motion space <-> pixels of a width x height picture (pixel centres at
// i + 0.5).
inline std::pair<double, double> pixelToMotion(double x, double y, double width, double height) {
    return {(x - 0.5 * width) / height, (y - 0.5 * height) / height};
}
inline std::pair<double, double> motionToPixel(double u, double v, double width, double height) {
    return {u * height + 0.5 * width, v * height + 0.5 * height};
}
