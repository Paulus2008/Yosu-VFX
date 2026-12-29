#include "CameraGeometry.h"

#include <algorithm>
#include <numeric>

namespace CameraGeometry {

namespace {

constexpr double Pi = 3.14159265358979323846;
constexpr double Degrees = 180.0 / Pi;

constexpr int OrderAxes[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};

M3 axisRotation(int axis, double radians) {
    const double c = std::cos(radians);
    const double s = std::sin(radians);
    M3 r;
    const int a = (axis + 1) % 3;
    const int b = (axis + 2) % 3;
    r(a, a) = c;
    r(a, b) = -s;
    r(b, a) = s;
    r(b, b) = c;
    return r;
}

double wrapNear(double angle, double near) {
    return angle + 360.0 * std::round((near - angle) / 360.0);
}

} // namespace

M3 rotationFromVector(const V3& w) {
    const double angle = norm(w);
    M3 r;
    if (angle < 1e-12) {
        // First order: I + [w]x.
        r.m = {1, -w.z, w.y, w.z, 1, -w.x, -w.y, w.x, 1};
        return orthonormalized(r);
    }
    const V3 k = w * (1.0 / angle);
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    const double v = 1.0 - c;
    r.m = {c + k.x * k.x * v,       k.x * k.y * v - k.z * s, k.x * k.z * v + k.y * s,
           k.y * k.x * v + k.z * s, c + k.y * k.y * v,       k.y * k.z * v - k.x * s,
           k.z * k.x * v - k.y * s, k.z * k.y * v + k.x * s, c + k.z * k.z * v};
    return r;
}

void symmetricEigen(int n, std::vector<double>& a, std::vector<double>* values, std::vector<double>* vectors) {
    const auto N = static_cast<std::size_t>(n);
    std::vector<double> v(N * N, 0.0);
    for (std::size_t i = 0; i < N; ++i) {
        v[i * N + i] = 1.0;
    }
    const auto A = [&](std::size_t r, std::size_t c) -> double& { return a[r * N + c]; };
    for (int sweep = 0; sweep < 60; ++sweep) {
        double off = 0.0;
        for (std::size_t p = 0; p < N; ++p) {
            for (std::size_t q = p + 1; q < N; ++q) {
                off += A(p, q) * A(p, q);
            }
        }
        if (off < 1e-30) {
            break;
        }
        for (std::size_t p = 0; p < N; ++p) {
            for (std::size_t q = p + 1; q < N; ++q) {
                const double apq = A(p, q);
                if (std::abs(apq) < 1e-300) {
                    continue;
                }
                const double theta = (A(q, q) - A(p, p)) / (2.0 * apq);
                const double t = (theta >= 0.0 ? 1.0 : -1.0) / (std::abs(theta) + std::sqrt(theta * theta + 1.0));
                const double c = 1.0 / std::sqrt(t * t + 1.0);
                const double s = t * c;
                for (std::size_t k = 0; k < N; ++k) {
                    const double akp = A(k, p);
                    const double akq = A(k, q);
                    A(k, p) = c * akp - s * akq;
                    A(k, q) = s * akp + c * akq;
                }
                for (std::size_t k = 0; k < N; ++k) {
                    const double apk = A(p, k);
                    const double aqk = A(q, k);
                    A(p, k) = c * apk - s * aqk;
                    A(q, k) = s * apk + c * aqk;
                }
                for (std::size_t k = 0; k < N; ++k) {
                    const double vkp = v[k * N + p];
                    const double vkq = v[k * N + q];
                    v[k * N + p] = c * vkp - s * vkq;
                    v[k * N + q] = s * vkp + c * vkq;
                }
            }
        }
    }
    std::vector<std::size_t> order(N);
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](std::size_t x, std::size_t y) { return A(x, x) < A(y, y); });
    values->assign(N, 0.0);
    vectors->assign(N * N, 0.0);
    for (std::size_t k = 0; k < N; ++k) {
        (*values)[k] = A(order[k], order[k]);
        for (std::size_t i = 0; i < N; ++i) {
            (*vectors)[k * N + i] = v[i * N + order[k]];
        }
    }
}

void svd3(const M3& a, M3* u, V3* s, M3* v) {
    const M3 ata = a.transposed() * a;
    std::vector<double> work(ata.m.begin(), ata.m.end());
    std::vector<double> values;
    std::vector<double> vectors;
    symmetricEigen(3, work, &values, &vectors);
    // Descending.
    V3 columns[3];
    double sigma[3];
    for (int k = 0; k < 3; ++k) {
        const std::size_t source = static_cast<std::size_t>(2 - k) * 3;
        columns[k] = {vectors[source], vectors[source + 1], vectors[source + 2]};
        sigma[k] = std::sqrt(std::max(0.0, values[static_cast<std::size_t>(2 - k)]));
    }
    if (dot(cross(columns[0], columns[1]), columns[2]) < 0.0) {
        columns[2] = -columns[2];
    }
    *v = M3::fromColumns(columns[0], columns[1], columns[2]);
    V3 left[3];
    for (int k = 0; k < 3; ++k) {
        left[k] = sigma[k] > 1e-12 * std::max(1.0, sigma[0]) ? (a * columns[k]) * (1.0 / sigma[k]) : V3{};
    }
    if (norm(left[0]) < 0.5) {
        left[0] = {1, 0, 0};
    }
    if (norm(left[1]) < 0.5) {
        // Any unit vector orthogonal to left[0].
        const V3 helper = std::abs(left[0].x) < 0.9 ? V3{1, 0, 0} : V3{0, 1, 0};
        left[1] = normalized(cross(left[0], helper));
    }
    if (norm(left[2]) < 0.5) {
        left[2] = cross(left[0], left[1]);
    }
    *u = M3::fromColumns(left[0], left[1], left[2]);
    *s = {sigma[0], sigma[1], sigma[2]};
}

M3 orthonormalized(const M3& m) {
    M3 u;
    M3 v;
    V3 s;
    svd3(m, &u, &s, &v);
    M3 r = u * v.transposed();
    const double det = dot(cross(r.column(0), r.column(1)), r.column(2));
    if (det < 0.0) {
        const M3 flipped = M3::fromColumns(u.column(0), u.column(1), -u.column(2));
        r = flipped * v.transposed();
    }
    return r;
}

void Intrinsics::distort(double x, double y, double* xd, double* yd) const {
    const double r2 = x * x + y * y;
    const double radial = 1.0 + k1 * r2 + k2 * r2 * r2;
    *xd = x * radial + 2.0 * p1 * x * y + p2 * (r2 + 2.0 * x * x);
    *yd = y * radial + p1 * (r2 + 2.0 * y * y) + 2.0 * p2 * x * y;
}

void Intrinsics::undistort(double xd, double yd, double* x, double* y) const {
    double ux = xd;
    double uy = yd;
    if (k1 != 0.0 || k2 != 0.0 || p1 != 0.0 || p2 != 0.0) {
        for (int i = 0; i < 25; ++i) {
            const double r2 = ux * ux + uy * uy;
            const double radial = 1.0 + k1 * r2 + k2 * r2 * r2;
            const double dx = 2.0 * p1 * ux * uy + p2 * (r2 + 2.0 * ux * ux);
            const double dy = p1 * (r2 + 2.0 * uy * uy) + 2.0 * p2 * ux * uy;
            if (std::abs(radial) < 1e-9) {
                break;
            }
            ux = (xd - dx) / radial;
            uy = (yd - dy) / radial;
        }
    }
    *x = ux;
    *y = uy;
}

bool Intrinsics::project(const V3& camera, double* u, double* v) const {
    if (camera.z < 1e-9) {
        return false;
    }
    double xd = 0.0;
    double yd = 0.0;
    distort(camera.x / camera.z, camera.y / camera.z, &xd, &yd);
    *u = cx + fx * xd;
    *v = cy + fy * yd;
    return std::isfinite(*u) && std::isfinite(*v);
}

void Intrinsics::normalize(double u, double v, double* x, double* y) const {
    undistort((u - cx) / fx, (v - cy) / fy, x, y);
}

Intrinsics intrinsicsOf(const CameraLens& lens, int width, int height) {
    Intrinsics k;
    k.fx = lens.focalMm / lens.filmbackWidthMm * std::max(1, width);
    k.fy = k.fx * lens.pixelAspect;
    k.cx = 0.5 * (std::max(1, width) - 1);
    k.cy = 0.5 * (std::max(1, height) - 1);
    k.k1 = lens.k1;
    k.k2 = lens.k2;
    k.p1 = lens.p1;
    k.p2 = lens.p2;
    return k;
}

double focalMmOf(double fx, const CameraLens& lens, int width) {
    return fx * lens.filmbackWidthMm / std::max(1, width);
}

void toTrackFrame(const Pose& pose, CameraTrackFrame* frame) {
    const M3 toWorld = pose.rotation.transposed();
    const M3 gl = M3::fromColumns(toWorld.column(0), -toWorld.column(1), -toWorld.column(2));
    frame->rotation = gl.m;
    const V3 c = pose.centre();
    frame->position = {c.x, c.y, c.z};
}

Pose fromTrackFrame(const CameraTrackFrame& frame) {
    const M3 gl = rotationOf(frame);
    const M3 toWorld = M3::fromColumns(gl.column(0), -gl.column(1), -gl.column(2));
    Pose pose;
    pose.rotation = toWorld.transposed();
    pose.translation = -(pose.rotation * positionOf(frame));
    return pose;
}

M3 eulerRotation(const V3& degrees, int order) {
    const int* axes = OrderAxes[order >= 0 && order < 6 ? order : 0];
    M3 r;
    for (int i = 0; i < 3; ++i) {
        r = axisRotation(axes[i], degrees[axes[i]] / Degrees) * r;
    }
    return r;
}

V3 eulerDegrees(const M3& r, int order, const V3* near) {
    const int* axes = OrderAxes[order >= 0 && order < 6 ? order : 0];
    const int i = axes[0];
    const int j = axes[1];
    const int k = axes[2];
    // Even permutations of (0, 1, 2) are the cyclic ones.
    const double s = (j == (i + 1) % 3) ? 1.0 : -1.0;
    double alpha = 0.0; // about axis i (applied first)
    double beta = std::asin(std::clamp(-s * r(k, i), -1.0, 1.0));
    double gamma = 0.0; // about axis k (applied last)
    if (std::cos(beta) > 1e-9) {
        alpha = std::atan2(s * r(k, j), r(k, k));
        gamma = std::atan2(s * r(j, i), r(i, i));
    } else {
        gamma = std::atan2(-s * r(i, j), r(j, j));
    }
    double first[3] = {};
    first[i] = alpha * Degrees;
    first[j] = beta * Degrees;
    first[k] = gamma * Degrees;
    V3 a{first[0], first[1], first[2]};
    if (!near) {
        return a;
    }
    double second[3] = {};
    second[i] = alpha * Degrees + 180.0;
    second[j] = 180.0 - beta * Degrees;
    second[k] = gamma * Degrees + 180.0;
    V3 b{second[0], second[1], second[2]};
    const auto fit = [near](const V3& candidate) {
        return V3{wrapNear(candidate.x, near->x), wrapNear(candidate.y, near->y), wrapNear(candidate.z, near->z)};
    };
    a = fit(a);
    b = fit(b);
    const auto distance = [near](const V3& candidate) {
        return std::abs(candidate.x - near->x) + std::abs(candidate.y - near->y) + std::abs(candidate.z - near->z);
    };
    return distance(a) <= distance(b) ? a : b;
}

} // namespace CameraGeometry
