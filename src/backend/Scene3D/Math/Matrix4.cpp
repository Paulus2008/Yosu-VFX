#include "Matrix4.h"

#include <cmath>

namespace {

constexpr float DegreesToRadians = 3.14159265358979323846F / 180.0F;

// Axis sequence of each RotationOrder, in the order they are applied.
constexpr int OrderAxes[RotationOrderCount][3] = {
    {0, 1, 2}, // XYZ
    {0, 2, 1}, // XZY
    {1, 0, 2}, // YXZ
    {1, 2, 0}, // YZX
    {2, 0, 1}, // ZXY
    {2, 1, 0}, // ZYX
};

} // namespace

float dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

float length(const Vec3& v) {
    return std::sqrt(dot(v, v));
}

Vec3 normalized(const Vec3& v) {
    const float l = length(v);
    return l > 0.0F ? v * (1.0F / l) : Vec3{};
}

Mat4 Mat4::operator*(const Mat4& other) const {
    Mat4 result;
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0F;
            for (int k = 0; k < 4; ++k) {
                sum += at(row, k) * other.at(k, column);
            }
            result.at(row, column) = sum;
        }
    }
    return result;
}

Mat4 translation(const Vec3& t) {
    Mat4 result;
    result.at(0, 3) = t.x;
    result.at(1, 3) = t.y;
    result.at(2, 3) = t.z;
    return result;
}

Mat4 scaling(const Vec3& s) {
    Mat4 result;
    result.at(0, 0) = s.x;
    result.at(1, 1) = s.y;
    result.at(2, 2) = s.z;
    return result;
}

Mat4 axisRotation(int axis, float degrees) {
    const float radians = degrees * DegreesToRadians;
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    Mat4 result;
    const int a = (axis + 1) % 3;
    const int b = (axis + 2) % 3;
    result.at(a, a) = c;
    result.at(a, b) = -s;
    result.at(b, a) = s;
    result.at(b, b) = c;
    return result;
}

Mat4 eulerRotation(const Vec3& degrees, RotationOrder order) {
    const float angles[3] = {degrees.x, degrees.y, degrees.z};
    const int index = static_cast<int>(order);
    const int* axes = OrderAxes[index >= 0 && index < RotationOrderCount ? index : 0];
    Mat4 result;
    for (int i = 0; i < 3; ++i) {
        const float angle = angles[axes[i]];
        if (angle != 0.0F) {
            result = axisRotation(axes[i], angle) * result; // applied after the previous ones
        }
    }
    return result;
}

Mat4 composeTrs(const Vec3& translate, const Vec3& rotateDegrees, const Vec3& scale,
                RotationOrder order, const Vec3& pivot) {
    Mat4 local = eulerRotation(rotateDegrees, order) * scaling(scale);
    if (pivot != Vec3{}) {
        local = translation(pivot) * local * translation(pivot * -1.0F);
    }
    local.at(0, 3) += translate.x;
    local.at(1, 3) += translate.y;
    local.at(2, 3) += translate.z;
    return local;
}

bool invert(const Mat4& matrix, Mat4* inverse) {
    // Cofactor expansion (MESA gluInvertMatrix), in double for accuracy.
    const auto& a = matrix.m;
    double inv[16];
    inv[0] = double(a[5]) * a[10] * a[15] - double(a[5]) * a[11] * a[14] - double(a[9]) * a[6] * a[15] +
             double(a[9]) * a[7] * a[14] + double(a[13]) * a[6] * a[11] - double(a[13]) * a[7] * a[10];
    inv[4] = -double(a[4]) * a[10] * a[15] + double(a[4]) * a[11] * a[14] + double(a[8]) * a[6] * a[15] -
             double(a[8]) * a[7] * a[14] - double(a[12]) * a[6] * a[11] + double(a[12]) * a[7] * a[10];
    inv[8] = double(a[4]) * a[9] * a[15] - double(a[4]) * a[11] * a[13] - double(a[8]) * a[5] * a[15] +
             double(a[8]) * a[7] * a[13] + double(a[12]) * a[5] * a[11] - double(a[12]) * a[7] * a[9];
    inv[12] = -double(a[4]) * a[9] * a[14] + double(a[4]) * a[10] * a[13] + double(a[8]) * a[5] * a[14] -
              double(a[8]) * a[6] * a[13] - double(a[12]) * a[5] * a[10] + double(a[12]) * a[6] * a[9];
    inv[1] = -double(a[1]) * a[10] * a[15] + double(a[1]) * a[11] * a[14] + double(a[9]) * a[2] * a[15] -
             double(a[9]) * a[3] * a[14] - double(a[13]) * a[2] * a[11] + double(a[13]) * a[3] * a[10];
    inv[5] = double(a[0]) * a[10] * a[15] - double(a[0]) * a[11] * a[14] - double(a[8]) * a[2] * a[15] +
             double(a[8]) * a[3] * a[14] + double(a[12]) * a[2] * a[11] - double(a[12]) * a[3] * a[10];
    inv[9] = -double(a[0]) * a[9] * a[15] + double(a[0]) * a[11] * a[13] + double(a[8]) * a[1] * a[15] -
             double(a[8]) * a[3] * a[13] - double(a[12]) * a[1] * a[11] + double(a[12]) * a[3] * a[9];
    inv[13] = double(a[0]) * a[9] * a[14] - double(a[0]) * a[10] * a[13] - double(a[8]) * a[1] * a[14] +
              double(a[8]) * a[2] * a[13] + double(a[12]) * a[1] * a[10] - double(a[12]) * a[2] * a[9];
    inv[2] = double(a[1]) * a[6] * a[15] - double(a[1]) * a[7] * a[14] - double(a[5]) * a[2] * a[15] +
             double(a[5]) * a[3] * a[14] + double(a[13]) * a[2] * a[7] - double(a[13]) * a[3] * a[6];
    inv[6] = -double(a[0]) * a[6] * a[15] + double(a[0]) * a[7] * a[14] + double(a[4]) * a[2] * a[15] -
             double(a[4]) * a[3] * a[14] - double(a[12]) * a[2] * a[7] + double(a[12]) * a[3] * a[6];
    inv[10] = double(a[0]) * a[5] * a[15] - double(a[0]) * a[7] * a[13] - double(a[4]) * a[1] * a[15] +
              double(a[4]) * a[3] * a[13] + double(a[12]) * a[1] * a[7] - double(a[12]) * a[3] * a[5];
    inv[14] = -double(a[0]) * a[5] * a[14] + double(a[0]) * a[6] * a[13] + double(a[4]) * a[1] * a[14] -
              double(a[4]) * a[2] * a[13] - double(a[12]) * a[1] * a[6] + double(a[12]) * a[2] * a[5];
    inv[3] = -double(a[1]) * a[6] * a[11] + double(a[1]) * a[7] * a[10] + double(a[5]) * a[2] * a[11] -
             double(a[5]) * a[3] * a[10] - double(a[9]) * a[2] * a[7] + double(a[9]) * a[3] * a[6];
    inv[7] = double(a[0]) * a[6] * a[11] - double(a[0]) * a[7] * a[10] - double(a[4]) * a[2] * a[11] +
             double(a[4]) * a[3] * a[10] + double(a[8]) * a[2] * a[7] - double(a[8]) * a[3] * a[6];
    inv[11] = -double(a[0]) * a[5] * a[11] + double(a[0]) * a[7] * a[9] + double(a[4]) * a[1] * a[11] -
              double(a[4]) * a[3] * a[9] - double(a[8]) * a[1] * a[7] + double(a[8]) * a[3] * a[5];
    inv[15] = double(a[0]) * a[5] * a[10] - double(a[0]) * a[6] * a[9] - double(a[4]) * a[1] * a[10] +
              double(a[4]) * a[2] * a[9] + double(a[8]) * a[1] * a[6] - double(a[8]) * a[2] * a[5];
    const double det = double(a[0]) * inv[0] + double(a[1]) * inv[4] + double(a[2]) * inv[8] +
                       double(a[3]) * inv[12];
    if (det == 0.0 || !std::isfinite(det)) {
        *inverse = Mat4::identity();
        return false;
    }
    const double scale = 1.0 / det;
    for (int i = 0; i < 16; ++i) {
        inverse->m[static_cast<std::size_t>(i)] = static_cast<float>(inv[i] * scale);
    }
    return true;
}

Mat4 inverted(const Mat4& matrix) {
    Mat4 result;
    invert(matrix, &result);
    return result;
}

Mat4 transposed(const Mat4& matrix) {
    Mat4 result;
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            result.at(row, column) = matrix.at(column, row);
        }
    }
    return result;
}

Mat4 normalMatrix(const Mat4& model) {
    Mat4 linear = model;
    for (int i = 0; i < 3; ++i) {
        linear.at(i, 3) = 0.0F;
        linear.at(3, i) = 0.0F;
    }
    linear.at(3, 3) = 1.0F;
    return transposed(inverted(linear));
}

float determinant3(const Mat4& a) {
    return a.at(0, 0) * (a.at(1, 1) * a.at(2, 2) - a.at(1, 2) * a.at(2, 1)) -
           a.at(0, 1) * (a.at(1, 0) * a.at(2, 2) - a.at(1, 2) * a.at(2, 0)) +
           a.at(0, 2) * (a.at(1, 0) * a.at(2, 1) - a.at(1, 1) * a.at(2, 0));
}

Vec3 transformPoint(const Mat4& a, const Vec3& p) {
    return {a.at(0, 0) * p.x + a.at(0, 1) * p.y + a.at(0, 2) * p.z + a.at(0, 3),
            a.at(1, 0) * p.x + a.at(1, 1) * p.y + a.at(1, 2) * p.z + a.at(1, 3),
            a.at(2, 0) * p.x + a.at(2, 1) * p.y + a.at(2, 2) * p.z + a.at(2, 3)};
}

Vec3 transformVector(const Mat4& a, const Vec3& v) {
    return {a.at(0, 0) * v.x + a.at(0, 1) * v.y + a.at(0, 2) * v.z,
            a.at(1, 0) * v.x + a.at(1, 1) * v.y + a.at(1, 2) * v.z,
            a.at(2, 0) * v.x + a.at(2, 1) * v.y + a.at(2, 2) * v.z};
}

Vec3 projectPoint(const Mat4& a, const Vec3& p, float* wOut) {
    const Vec3 xyz = transformPoint(a, p);
    const float w = a.at(3, 0) * p.x + a.at(3, 1) * p.y + a.at(3, 2) * p.z + a.at(3, 3);
    if (wOut) {
        *wOut = w;
    }
    return w != 0.0F ? xyz * (1.0F / w) : xyz;
}

Mat4 lookAtWorld(const Vec3& eye, const Vec3& target, const Vec3& up) {
    const Vec3 back = normalized(eye - target); // +Z of the camera
    Vec3 right = normalized(cross(up, back));
    if (length(right) == 0.0F) {
        right = {1.0F, 0.0F, 0.0F};
    }
    const Vec3 trueUp = cross(back, right);
    Mat4 result;
    result.at(0, 0) = right.x;
    result.at(1, 0) = right.y;
    result.at(2, 0) = right.z;
    result.at(0, 1) = trueUp.x;
    result.at(1, 1) = trueUp.y;
    result.at(2, 1) = trueUp.z;
    result.at(0, 2) = back.x;
    result.at(1, 2) = back.y;
    result.at(2, 2) = back.z;
    result.at(0, 3) = eye.x;
    result.at(1, 3) = eye.y;
    result.at(2, 3) = eye.z;
    return result;
}

bool nearlyEqual(const Mat4& a, const Mat4& b, float tolerance) {
    for (std::size_t i = 0; i < 16; ++i) {
        if (std::fabs(a.m[i] - b.m[i]) > tolerance) {
            return false;
        }
    }
    return true;
}
