#pragma once

#include <cmath>
#include <utility>

// The one place that turns position, rotation, scale and anchor into a matrix.
// Clip transform, Text node, masks, transitions, tracker and the handles in the
// viewer all take it from here; the shaders and their CPU references get the
// finished numbers, so none of them knows an angle.
//
// Space: pixels (or picture heights - any unit that is the same along x and y),
// x to the right, y down, the origin in the middle of the picture. Never the
// 0..1 of a picture, where a rotation would shear everything that is not square.
// Rotations are degrees, positive = clockwise on screen.

// Cosine and sine of an angle in degrees; exact for right angles, so a picture
// turned by 90 degrees lands on pixels.
struct Turn2D {
    double c = 1.0;
    double s = 0.0;

    static Turn2D ofDegrees(double degrees) noexcept {
        const double turn = std::remainder(degrees, 360.0); // -180 .. 180
        if (turn == 0.0) {
            return {1.0, 0.0};
        }
        if (turn == 90.0 || turn == -90.0) {
            return {0.0, turn > 0.0 ? 1.0 : -1.0};
        }
        if (turn == 180.0 || turn == -180.0) {
            return {-1.0, 0.0};
        }
        const double angle = turn * (3.14159265358979323846 / 180.0);
        return {std::cos(angle), std::sin(angle)};
    }
    // And back: the direction of (c, s), -180 .. 180.
    static double degreesOf(double c, double s) noexcept { return std::atan2(s, c) * (180.0 / 3.14159265358979323846); }
};

// x' = a x + b y + tx,  y' = c x + d y + ty
struct Matrix2D {
    double a = 1.0, b = 0.0, tx = 0.0;
    double c = 0.0, d = 1.0, ty = 0.0;

    std::pair<double, double> map(double x, double y) const noexcept { return {a * x + b * y + tx, c * x + d * y + ty}; }
    bool operator==(const Matrix2D& o) const noexcept {
        return a == o.a && b == o.b && tx == o.tx && c == o.c && d == o.d && ty == o.ty;
    }
};

struct Transform2D {
    double positionX = 0.0;
    double positionY = 0.0;
    // The point of the untransformed layer that everything turns and scales
    // about; it lies at position + anchor afterwards, whatever the rest is.
    double anchorX = 0.0;
    double anchorY = 0.0;
    double rotation = 0.0;
    double scaleX = 1.0; // below 0: mirrored
    double scaleY = 1.0;

    // Layer -> canvas: T(position + anchor) R(rotation) S(scale) T(-anchor)
    Matrix2D toPixelMatrix() const noexcept {
        const Turn2D t = Turn2D::ofDegrees(rotation);
        const Matrix2D m{t.c * scaleX, -t.s * scaleY, 0.0, t.s * scaleX, t.c * scaleY, 0.0};
        const auto [x, y] = m.map(anchorX, anchorY);
        return {m.a, m.b, positionX + anchorX - x, m.c, m.d, positionY + anchorY - y};
    }
    // Canvas -> layer: what a pixel shows. A scale of nothing counts as 1e-4,
    // so there is always one.
    Matrix2D toLayerMatrix() const noexcept {
        const auto inverse = [](double scale) { return 1.0 / (std::abs(scale) < 1e-4 ? std::copysign(1e-4, scale) : scale); };
        const Turn2D t = Turn2D::ofDegrees(rotation);
        const double x = inverse(scaleX);
        const double y = inverse(scaleY);
        const Matrix2D m{x * t.c, x * t.s, 0.0, -y * t.s, y * t.c, 0.0};
        const auto [atX, atY] = m.map(positionX + anchorX, positionY + anchorY);
        return {m.a, m.b, anchorX - atX, m.c, m.d, anchorY - atY};
    }
};
