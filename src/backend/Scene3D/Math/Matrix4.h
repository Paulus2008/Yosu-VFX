#pragma once

#include <array>
#include <cstdint>

// Small, allocation-free 3D math of the Scene3D module (no Qt, no Vulkan).
//
// Conventions (the internal convention of the whole 3D path, see
// Import/CoordinateConvention.h):
//  - right-handed, Y up, cameras look along -Z, 1 unit = 1 metre;
//  - Mat4 is column-major (m[column * 4 + row]) and multiplies column
//    vectors (p' = M * p), the memory layout GLSL expects in std140/std430;
//  - Euler angles are degrees; RotationOrder names the order in which the
//    axis rotations are *applied*: XYZ rotates about X first, then Y, then Z,
//    i.e. R = Rz * Ry * Rx.

struct Vec3 {
    float x = 0.0F;
    float y = 0.0F;
    float z = 0.0F;

    constexpr Vec3() = default;
    constexpr Vec3(float xValue, float yValue, float zValue) : x(xValue), y(yValue), z(zValue) {}

    constexpr Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    constexpr Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    constexpr Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    constexpr bool operator==(const Vec3& o) const { return x == o.x && y == o.y && z == o.z; }
    constexpr bool operator!=(const Vec3& o) const { return !(*this == o); }
};

float dot(const Vec3& a, const Vec3& b);
Vec3 cross(const Vec3& a, const Vec3& b);
float length(const Vec3& v);
// Unit vector; the zero vector stays zero.
Vec3 normalized(const Vec3& v);

enum class RotationOrder : std::uint8_t { XYZ = 0, XZY = 1, YXZ = 2, YZX = 3, ZXY = 4, ZYX = 5 };
inline constexpr int RotationOrderCount = 6;

struct Mat4 {
    std::array<float, 16> m{1.0F, 0.0F, 0.0F, 0.0F, //
                            0.0F, 1.0F, 0.0F, 0.0F, //
                            0.0F, 0.0F, 1.0F, 0.0F, //
                            0.0F, 0.0F, 0.0F, 1.0F};

    static constexpr Mat4 identity() { return {}; }
    float& at(int row, int column) { return m[static_cast<std::size_t>(column * 4 + row)]; }
    float at(int row, int column) const { return m[static_cast<std::size_t>(column * 4 + row)]; }

    Mat4 operator*(const Mat4& other) const;
    bool operator==(const Mat4& other) const { return m == other.m; }
    bool operator!=(const Mat4& other) const { return m != other.m; }
};

Mat4 translation(const Vec3& t);
Mat4 scaling(const Vec3& s);
// Rotation about one principal axis (0 = X, 1 = Y, 2 = Z), degrees.
Mat4 axisRotation(int axis, float degrees);
Mat4 eulerRotation(const Vec3& degrees, RotationOrder order);
// Local transform of a node: T * R * S (scale first, then rotate, then
// translate), optionally about a pivot: T * P * R * S * P^-1.
Mat4 composeTrs(const Vec3& translate, const Vec3& rotateDegrees, const Vec3& scale,
                RotationOrder order, const Vec3& pivot = {});

// General inverse; false (and the identity) if the matrix is singular.
bool invert(const Mat4& matrix, Mat4* inverse);
Mat4 inverted(const Mat4& matrix);
Mat4 transposed(const Mat4& matrix);
// Inverse transpose of the upper 3x3 (normals), as a Mat4 with an identity
// fourth row and column, so shaders can read it as a mat4 (std140).
Mat4 normalMatrix(const Mat4& model);
// Determinant of the upper 3x3: negative = the transform mirrors (the
// triangle winding flips).
float determinant3(const Mat4& matrix);

Vec3 transformPoint(const Mat4& matrix, const Vec3& point);
Vec3 transformVector(const Mat4& matrix, const Vec3& vector);
// Homogeneous transform with perspective divide (clip -> NDC).
Vec3 projectPoint(const Mat4& matrix, const Vec3& point, float* w = nullptr);

// Looks from `eye` at `target` (camera world matrix, -Z towards the target).
Mat4 lookAtWorld(const Vec3& eye, const Vec3& target, const Vec3& up);

// True if every entry differs by at most `tolerance`.
bool nearlyEqual(const Mat4& a, const Mat4& b, float tolerance);
