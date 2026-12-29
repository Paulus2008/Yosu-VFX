#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

// Brown-Conrady lens distortion, the one model of the program: Render 3D, the
// camera tracker and the LensDistort node. A lens moves the ray (x, y) of an
// ideal pinhole picture to
//
//   x' = x (1 + k1 r2 + k2 r2^2 + k3 r2^3) + 2 p1 x y + p2 (r2 + 2 x^2)
//   y' = y (1 + k1 r2 + k2 r2^2 + k3 r2^3) + p1 (r2 + 2 y^2) + 2 p2 x y
//
// distort() is that polynomial, undistort() its inverse (Newton). Beyond the
// radius where the polynomial turns back, the lens has no picture. The kernel
// LensDistort does the same in float (Shaders/Effects/warp.glsl).
struct LensModel {
    double k1 = 0.0;
    double k2 = 0.0;
    double k3 = 0.0;
    double p1 = 0.0;
    double p2 = 0.0;

    static constexpr int Iterations = 12;
    static constexpr double NoLimit = 1e30;

    struct Point {
        double x = 0.0;
        double y = 0.0;
    };

    bool isActive() const noexcept { return k1 != 0.0 || k2 != 0.0 || k3 != 0.0 || p1 != 0.0 || p2 != 0.0; }

    Point distort(double x, double y) const noexcept {
        const double r2 = x * x + y * y;
        const double radial = 1.0 + r2 * (k1 + r2 * (k2 + r2 * k3));
        return {x * radial + 2.0 * p1 * x * y + p2 * (r2 + 2.0 * x * x),
                y * radial + p1 * (r2 + 2.0 * y * y) + 2.0 * p2 * x * y};
    }

    // Nothing where the lens has no picture. `limit`: foldRadius2(), found once.
    std::optional<Point> undistort(double xd, double yd, double limit = NoLimit) const noexcept {
        Point u{xd, yd};
        // A start inside the usable radius.
        if (const double r2 = xd * xd + yd * yd; r2 > 0.8 * limit) {
            const double scale = std::sqrt(0.8 * limit / r2);
            u = {xd * scale, yd * scale};
        }
        for (int i = 0; i < Iterations; ++i) {
            const double r2 = u.x * u.x + u.y * u.y;
            const double radial = 1.0 + r2 * (k1 + r2 * (k2 + r2 * k3));
            const double slope = 2.0 * (k1 + r2 * (2.0 * k2 + r2 * 3.0 * k3)); // d radial / d r2 * 2
            const double fx = u.x * radial + 2.0 * p1 * u.x * u.y + p2 * (r2 + 2.0 * u.x * u.x) - xd;
            const double fy = u.y * radial + p1 * (r2 + 2.0 * u.y * u.y) + 2.0 * p2 * u.x * u.y - yd;
            const double a = radial + u.x * u.x * slope + 2.0 * p1 * u.y + 6.0 * p2 * u.x;
            const double b = u.x * u.y * slope + 2.0 * p1 * u.x + 2.0 * p2 * u.y;
            const double d = radial + u.y * u.y * slope + 6.0 * p1 * u.y + 2.0 * p2 * u.x;
            const double determinant = a * d - b * b;
            if (std::abs(determinant) < 1e-9) {
                return std::nullopt;
            }
            u.x -= (d * fx - b * fy) / determinant;
            u.y -= (a * fy - b * fx) / determinant;
        }
        const Point back = distort(u.x, u.y);
        const double error = std::abs(back.x - xd) + std::abs(back.y - yd);
        if (!(error < 1e-3) || u.x * u.x + u.y * u.y > limit) {
            return std::nullopt;
        }
        return u;
    }

    // Squared radius at which the radial part stops growing; NoLimit if never.
    double foldRadius2() const noexcept {
        const auto growth = [this](double r2) { return 1.0 + r2 * (3.0 * k1 + r2 * (5.0 * k2 + r2 * 7.0 * k3)); };
        constexpr double Furthest = 64.0; // eight times the corner
        constexpr int Steps = 512;
        double before = 0.0;
        for (int i = 1; i <= Steps; ++i) {
            const double t = static_cast<double>(i) / Steps;
            double at = Furthest * t * t;
            if (growth(at) <= 0.0) {
                for (int halving = 0; halving < 40; ++halving) {
                    const double middle = 0.5 * (before + at);
                    (growth(middle) > 0.0 ? before : at) = middle;
                }
                return before;
            }
            before = at;
        }
        return NoLimit;
    }
};
