#include "Biquad.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr double Pi = 3.14159265358979323846;

struct Angle {
    double cosine;
    double alpha;
    double rise; // 1 - cos, without the loss of digits near 0 Hz

    Angle(double hz, double q, int sampleRate) noexcept {
        const double turn = 2.0 * Pi * std::clamp(hz, 1.0, 0.49 * sampleRate) / sampleRate;
        const double half = std::sin(turn / 2.0);
        rise = 2.0 * half * half;
        cosine = 1.0 - rise;
        alpha = std::sin(turn) / (2.0 * std::max(q, 0.01));
    }
};

Biquad scaled(double b0, double b1, double b2, double a0, double a1, double a2) noexcept {
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

} // namespace

Biquad Biquad::lowPass(double hz, double q, int sampleRate) noexcept {
    const Angle at(hz, q, sampleRate);
    return scaled(at.rise / 2.0, at.rise, at.rise / 2.0, 1.0 + at.alpha, -2.0 * at.cosine, 1.0 - at.alpha);
}

Biquad Biquad::highPass(double hz, double q, int sampleRate) noexcept {
    const Angle at(hz, q, sampleRate);
    const double sum = 1.0 + at.cosine;
    return scaled(sum / 2.0, -sum, sum / 2.0, 1.0 + at.alpha, -2.0 * at.cosine, 1.0 - at.alpha);
}

Biquad Biquad::bandPass(double hz, double q, int sampleRate) noexcept {
    const Angle at(hz, q, sampleRate);
    return scaled(at.alpha, 0.0, -at.alpha, 1.0 + at.alpha, -2.0 * at.cosine, 1.0 - at.alpha);
}

Biquad Biquad::bell(double hz, double q, double gainDb, int sampleRate) noexcept {
    const Angle at(hz, q, sampleRate);
    const double root = std::pow(10.0, gainDb / 40.0);
    return scaled(1.0 + at.alpha * root, -2.0 * at.cosine, 1.0 - at.alpha * root,
                  1.0 + at.alpha / root, -2.0 * at.cosine, 1.0 - at.alpha / root);
}

Biquad Biquad::lowShelf(double hz, double q, double gainDb, int sampleRate) noexcept {
    const Angle at(hz, q, sampleRate);
    const double root = std::pow(10.0, gainDb / 40.0);
    const double side = 2.0 * std::sqrt(root) * at.alpha;
    const double up = root + 1.0;
    const double down = root - 1.0;
    return scaled(root * (up - down * at.cosine + side), 2.0 * root * (down - up * at.cosine),
                  root * (up - down * at.cosine - side), up + down * at.cosine + side,
                  -2.0 * (down + up * at.cosine), up + down * at.cosine - side);
}

Biquad Biquad::highShelf(double hz, double q, double gainDb, int sampleRate) noexcept {
    const Angle at(hz, q, sampleRate);
    const double root = std::pow(10.0, gainDb / 40.0);
    const double side = 2.0 * std::sqrt(root) * at.alpha;
    const double up = root + 1.0;
    const double down = root - 1.0;
    return scaled(root * (up + down * at.cosine + side), -2.0 * root * (down + up * at.cosine),
                  root * (up + down * at.cosine - side), up - down * at.cosine + side,
                  2.0 * (down - up * at.cosine), up - down * at.cosine - side);
}

double Biquad::power(double hz, int sampleRate) const noexcept {
    // In sin^2 of the half angle, which keeps its digits at low frequencies.
    const double half = std::sin(Pi * hz / sampleRate);
    const double s = half * half;
    const auto part = [s](double c0, double c1, double c2) {
        const double sum = c0 + c1 + c2;
        return sum * sum - 4.0 * (c0 * c1 + 4.0 * c0 * c2 + c1 * c2) * s + 16.0 * c0 * c2 * s * s;
    };
    return std::max(0.0, part(b0, b1, b2)) / std::max(1e-300, part(1.0, a1, a2));
}

double butterworthQ(int section, int sections) noexcept {
    return 1.0 / (2.0 * std::cos(Pi * (2 * section + 1) / (4.0 * sections)));
}
