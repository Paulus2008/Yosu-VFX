#include "MotionMatrix.h"

#include "backend/Geometry/Transform2D.h"

#include <algorithm>
#include <cmath>

int minimumPoints(MotionModel model) noexcept {
    switch (model) {
    case MotionModel::Translation: return 1;
    case MotionModel::TRS: return 2;
    case MotionModel::Affine: return 3;
    case MotionModel::Perspective: return 4;
    }
    return 4;
}

const char* motionModelId(MotionModel model) noexcept {
    switch (model) {
    case MotionModel::Translation: return "translation";
    case MotionModel::TRS: return "trs";
    case MotionModel::Affine: return "affine";
    case MotionModel::Perspective: return "perspective";
    }
    return "trs";
}

MotionModel motionModelFromIndex(int index) noexcept {
    return static_cast<MotionModel>(std::clamp(index, 0, MotionModelCount - 1));
}

MotionMatrix MotionMatrix::translation(double tx, double ty) {
    MotionMatrix result;
    result.m[2] = tx;
    result.m[5] = ty;
    return result;
}

MotionMatrix MotionMatrix::scaling(double sx, double sy) {
    MotionMatrix result;
    result.m[0] = sx;
    result.m[4] = sy;
    return result;
}

MotionMatrix MotionMatrix::operator*(const MotionMatrix& other) const {
    MotionMatrix result;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            double sum = 0.0;
            for (int k = 0; k < 3; ++k) {
                sum += m[static_cast<std::size_t>(row * 3 + k)] *
                       other.m[static_cast<std::size_t>(k * 3 + column)];
            }
            result.m[static_cast<std::size_t>(row * 3 + column)] = sum;
        }
    }
    return result;
}

std::optional<MotionMatrix> MotionMatrix::inverse() const {
    const auto& a = m;
    const double c00 = a[4] * a[8] - a[5] * a[7];
    const double c01 = a[5] * a[6] - a[3] * a[8];
    const double c02 = a[3] * a[7] - a[4] * a[6];
    const double determinant = a[0] * c00 + a[1] * c01 + a[2] * c02;
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-14) {
        return std::nullopt;
    }
    const double s = 1.0 / determinant;
    MotionMatrix result;
    result.m = {c00 * s,
                (a[2] * a[7] - a[1] * a[8]) * s,
                (a[1] * a[5] - a[2] * a[4]) * s,
                c01 * s,
                (a[0] * a[8] - a[2] * a[6]) * s,
                (a[2] * a[3] - a[0] * a[5]) * s,
                c02 * s,
                (a[1] * a[6] - a[0] * a[7]) * s,
                (a[0] * a[4] - a[1] * a[3]) * s};
    return result.normalized();
}

MotionMatrix MotionMatrix::normalized() const {
    if (std::abs(m[8]) < 1e-14 || m[8] == 1.0) {
        return *this;
    }
    MotionMatrix result;
    for (std::size_t i = 0; i < 9; ++i) {
        result.m[i] = m[i] / m[8];
    }
    result.m[8] = 1.0;
    return result;
}

std::optional<std::pair<double, double>> MotionMatrix::map(double x, double y) const {
    const double w = m[6] * x + m[7] * y + m[8];
    if (!(w > 1e-12)) {
        return std::nullopt;
    }
    return std::pair<double, double>{(m[0] * x + m[1] * y + m[2]) / w,
                                     (m[3] * x + m[4] * y + m[5]) / w};
}

bool MotionMatrix::isFinite() const noexcept {
    return std::all_of(m.begin(), m.end(), [](double value) { return std::isfinite(value); });
}

bool MotionMatrix::isIdentity(double tolerance) const {
    return distance(identity()) <= tolerance;
}

double MotionMatrix::distance(const MotionMatrix& other) const {
    const MotionMatrix a = normalized();
    const MotionMatrix b = other.normalized();
    double worst = 0.0;
    for (std::size_t i = 0; i < 9; ++i) {
        worst = std::max(worst, std::abs(a.m[i] - b.m[i]));
    }
    return worst;
}

MotionMatrix MotionParameters::matrix() const {
    const auto [c, s] = Turn2D::ofDegrees(rotation);
    // R * U with U = [[scaleX, shear], [0, scaleY]].
    MotionMatrix result;
    result.m = {c * scaleX, c * shear - s * scaleY, tx,
                s * scaleX, s * shear + c * scaleY, ty,
                perspectiveX, perspectiveY, 1.0};
    return result;
}

MotionParameters MotionParameters::fromMatrix(const MotionMatrix& matrix) {
    const MotionMatrix h = matrix.normalized();
    MotionParameters p;
    p.tx = h.m[2];
    p.ty = h.m[5];
    p.perspectiveX = h.m[6];
    p.perspectiveY = h.m[7];
    const double a00 = h.m[0];
    const double a01 = h.m[1];
    const double a10 = h.m[3];
    const double a11 = h.m[4];
    // QR: A = R U, U upper triangular with a positive scaleX.
    p.scaleX = std::hypot(a00, a10);
    if (p.scaleX < 1e-12) {
        p.scaleX = 1e-12;
        p.rotation = 0.0;
        p.shear = a01;
        p.scaleY = a11;
        return p;
    }
    const double c = a00 / p.scaleX;
    const double s = a10 / p.scaleX;
    p.rotation = Turn2D::degreesOf(a00, a10);
    p.shear = c * a01 + s * a11;
    p.scaleY = -s * a01 + c * a11;
    return p;
}

MotionParameters MotionParameters::restricted(MotionModel model) const {
    MotionParameters p = *this;
    if (model == MotionModel::Perspective) {
        return p;
    }
    p.perspectiveX = 0.0;
    p.perspectiveY = 0.0;
    if (model == MotionModel::Affine) {
        return p;
    }
    p.shear = 0.0;
    const double uniform = std::sqrt(std::max(1e-24, std::abs(scaleX * scaleY)));
    p.scaleX = uniform;
    p.scaleY = uniform;
    if (model == MotionModel::TRS) {
        return p;
    }
    p.rotation = 0.0;
    p.scaleX = 1.0;
    p.scaleY = 1.0;
    return p;
}

MotionParameters MotionParameters::scaled(double amount) const {
    MotionParameters p;
    for (int i = 0; i < Count; ++i) {
        const double identityValue = MotionParameters::identityValue(i);
        p.set(i, identityValue + amount * (at(i) - identityValue));
    }
    return p;
}

double MotionParameters::at(int index) const {
    switch (index) {
    case 0: return tx;
    case 1: return ty;
    case 2: return rotation;
    case 3: return scaleX;
    case 4: return scaleY;
    case 5: return shear;
    case 6: return perspectiveX;
    case 7: return perspectiveY;
    default: return 0.0;
    }
}

void MotionParameters::set(int index, double value) {
    switch (index) {
    case 0: tx = value; break;
    case 1: ty = value; break;
    case 2: rotation = value; break;
    case 3: scaleX = value; break;
    case 4: scaleY = value; break;
    case 5: shear = value; break;
    case 6: perspectiveX = value; break;
    case 7: perspectiveY = value; break;
    default: break;
    }
}

double MotionParameters::identityValue(int index) noexcept {
    return index == 3 || index == 4 ? 1.0 : 0.0;
}

bool MotionParameters::operator==(const MotionParameters& other) const {
    for (int i = 0; i < Count; ++i) {
        if (at(i) != other.at(i)) {
            return false;
        }
    }
    return true;
}
