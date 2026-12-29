#pragma once

#include "CameraTrackData.h"

#include <array>
#include <cmath>
#include <vector>

// Small double-precision geometry of the camera solver: vectors, 3 x 3
// rotations (row major), the Brown-Conrady lens and the pinhole projection.
// Solver convention (computer vision): a world point X lands in the camera
// at Pc = R X + t, the camera looks along +Z, image y points down. The
// package (CameraTrackFrame) uses the Camera 3D convention (camera -> world,
// looking along -Z, +Y up); toTrackFrame / fromTrackFrame convert.
namespace CameraGeometry {

struct V3 {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    V3 operator+(const V3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    V3 operator-(const V3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    V3 operator*(double s) const { return {x * s, y * s, z * s}; }
    V3 operator-() const { return {-x, -y, -z}; }
    double operator[](int i) const { return i == 0 ? x : i == 1 ? y : z; }
};
inline double dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(const V3& a, const V3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline double norm(const V3& a) { return std::sqrt(dot(a, a)); }
inline V3 normalized(const V3& a) {
    const double n = norm(a);
    return n > 1e-300 ? a * (1.0 / n) : V3{};
}

struct M3 {
    std::array<double, 9> m{1, 0, 0, 0, 1, 0, 0, 0, 1};
    double operator()(int r, int c) const { return m[static_cast<std::size_t>(r * 3 + c)]; }
    double& operator()(int r, int c) { return m[static_cast<std::size_t>(r * 3 + c)]; }
    V3 operator*(const V3& v) const {
        return {m[0] * v.x + m[1] * v.y + m[2] * v.z, m[3] * v.x + m[4] * v.y + m[5] * v.z,
                m[6] * v.x + m[7] * v.y + m[8] * v.z};
    }
    M3 operator*(const M3& o) const {
        M3 r;
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                r(i, j) = (*this)(i, 0) * o(0, j) + (*this)(i, 1) * o(1, j) + (*this)(i, 2) * o(2, j);
            }
        }
        return r;
    }
    M3 transposed() const {
        M3 r;
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                r(i, j) = (*this)(j, i);
            }
        }
        return r;
    }
    V3 row(int r) const { return {(*this)(r, 0), (*this)(r, 1), (*this)(r, 2)}; }
    V3 column(int c) const { return {(*this)(0, c), (*this)(1, c), (*this)(2, c)}; }
    static M3 fromColumns(const V3& a, const V3& b, const V3& c) {
        M3 r;
        r.m = {a.x, b.x, c.x, a.y, b.y, c.y, a.z, b.z, c.z};
        return r;
    }
};

// exp of the rotation vector w (Rodrigues).
M3 rotationFromVector(const V3& w);
// The nearest rotation (polar decomposition by Jacobi SVD, det +1).
M3 orthonormalized(const M3& m);

// A camera of the solver: world -> camera.
struct Pose {
    M3 rotation;
    V3 translation;
    V3 centre() const { return -(rotation.transposed() * translation); }
    V3 toCamera(const V3& world) const { return rotation * world + translation; }
};

// Pixel-index coordinates of the analysis picture (0 = centre of the first
// pixel). fx, fy in px; the principal point is the picture centre.
struct Intrinsics {
    double fx = 1000.0;
    double fy = 1000.0;
    double cx = 0.0;
    double cy = 0.0;
    double k1 = 0.0;
    double k2 = 0.0;
    double p1 = 0.0;
    double p2 = 0.0;

    // Normalised (x, y) -> distorted normalised.
    void distort(double x, double y, double* xd, double* yd) const;
    // Distorted normalised -> undistorted (fixed-point iteration).
    void undistort(double xd, double yd, double* x, double* y) const;
    // Camera point -> pixel; false behind the camera.
    bool project(const V3& camera, double* u, double* v) const;
    // Pixel -> undistorted normalised image coordinates.
    void normalize(double u, double v, double* x, double* y) const;
};

// The lens in mm on a w x h analysis picture (horizontal gate fit, the
// Camera 3D default): fx = focal / filmback width * w, fy = fx * pixel aspect.
Intrinsics intrinsicsOf(const CameraLens& lens, int width, int height);
// Focal length in mm of an fx in px.
double focalMmOf(double fx, const CameraLens& lens, int width);

// Solver pose <-> package frame (camera -> world, Camera 3D axes).
void toTrackFrame(const Pose& pose, CameraTrackFrame* frame);
Pose fromTrackFrame(const CameraTrackFrame& frame);
inline M3 rotationOf(const CameraTrackFrame& frame) {
    M3 r;
    r.m = frame.rotation;
    return r;
}
inline V3 positionOf(const CameraTrackFrame& frame) {
    return {frame.position[0], frame.position[1], frame.position[2]};
}

// Euler angles (degrees) of a rotation for a Camera 3D rotation order
// (RotationOrder index: the first named axis is applied first). `near`:
// of the equivalent angle triples the one closest to it (continuous
// keyframes); null = the principal one.
V3 eulerDegrees(const M3& rotation, int order, const V3* near = nullptr);
// The rotation of Euler angles (the Scene3D eulerRotation in double).
M3 eulerRotation(const V3& degrees, int order);

// Symmetric eigen decomposition (cyclic Jacobi) of the n x n matrix `a`
// (row major, destroyed): eigenvalues ascending, eigenvector k in
// vectors[k * n .. k * n + n - 1]. For the small systems of the solver
// (n <= 12: 8-point, DLT, plane fit).
void symmetricEigen(int n, std::vector<double>& a, std::vector<double>* values, std::vector<double>* vectors);
// a = U diag(s) V^T, s descending, U and V rotations or reflections.
void svd3(const M3& a, M3* u, V3* s, M3* v);

} // namespace CameraGeometry
