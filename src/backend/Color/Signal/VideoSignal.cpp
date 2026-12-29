#include "VideoSignal.h"

#include <algorithm>
#include <cmath>

namespace {

using Matrix = VideoSignal::Matrix;

struct Chromaticities {
    double x[3];
    double y[3];
    double whiteX;
    double whiteY;
};

constexpr double D65[2] = {0.3127, 0.3290};
constexpr double D60[2] = {0.32168, 0.33767}; // of ACES

Chromaticities chromaticities(SignalPrimaries primaries) {
    switch (primaries) {
    case SignalPrimaries::P3D65: return {{0.680, 0.265, 0.150}, {0.320, 0.690, 0.060}, D65[0], D65[1]};
    case SignalPrimaries::Rec2020: return {{0.708, 0.170, 0.131}, {0.292, 0.797, 0.046}, D65[0], D65[1]};
    case SignalPrimaries::AcesAp1: return {{0.713, 0.165, 0.128}, {0.293, 0.830, 0.044}, D60[0], D60[1]};
    case SignalPrimaries::AcesAp0: return {{0.7347, 0.0, 0.0001}, {0.2653, 1.0, -0.077}, D60[0], D60[1]};
    case SignalPrimaries::Rec709: break;
    }
    return {{0.640, 0.300, 0.150}, {0.330, 0.600, 0.060}, D65[0], D65[1]};
}

using Exact = std::array<double, 9>;

Exact inverse(const Exact& m) {
    const double determinant = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
    const double s = 1.0 / determinant;
    return {(m[4] * m[8] - m[5] * m[7]) * s, (m[2] * m[7] - m[1] * m[8]) * s, (m[1] * m[5] - m[2] * m[4]) * s,
            (m[5] * m[6] - m[3] * m[8]) * s, (m[0] * m[8] - m[2] * m[6]) * s, (m[2] * m[3] - m[0] * m[5]) * s,
            (m[3] * m[7] - m[4] * m[6]) * s, (m[1] * m[6] - m[0] * m[7]) * s, (m[0] * m[4] - m[1] * m[3]) * s};
}

Exact product(const Exact& a, const Exact& b) {
    Exact result{};
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 3; ++column) {
            for (std::size_t i = 0; i < 3; ++i) {
                result[row * 3 + column] += a[row * 3 + i] * b[i * 3 + column];
            }
        }
    }
    return result;
}

std::array<double, 3> times(const Exact& m, const std::array<double, 3>& v) {
    return {m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2], m[6] * v[0] + m[7] * v[1] + m[8] * v[2]};
}

Exact exactToXyz(SignalPrimaries primaries) {
    const Chromaticities c = chromaticities(primaries);
    const Exact columns{c.x[0], c.x[1], c.x[2], c.y[0], c.y[1], c.y[2], 1.0 - c.x[0] - c.y[0], 1.0 - c.x[1] - c.y[1], 1.0 - c.x[2] - c.y[2]};
    const auto white = [](double x, double y) { return std::array<double, 3>{x / y, 1.0, (1.0 - x - y) / y}; };
    const std::array<double, 3> own = white(c.whiteX, c.whiteY);
    const std::array<double, 3> scale = times(inverse(columns), own);
    Exact result = columns;
    for (std::size_t i = 0; i < 9; ++i) {
        result[i] *= scale[i % 3];
    }
    if (c.whiteX == D65[0]) {
        return result;
    }
    // Bradford: neutral stays neutral.
    const Exact cone{0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
    const std::array<double, 3> from = times(cone, own);
    const std::array<double, 3> to = times(cone, white(D65[0], D65[1]));
    const Exact gain{to[0] / from[0], 0, 0, 0, to[1] / from[1], 0, 0, 0, to[2] / from[2]};
    return product(product(inverse(cone), product(gain, cone)), result);
}

Matrix rounded(const Exact& m) {
    Matrix result;
    std::transform(m.begin(), m.end(), result.begin(), [](double v) { return static_cast<float>(v); });
    return result;
}

constexpr float PqM1 = 0.1593017578125F;
constexpr float PqM2 = 78.84375F;
constexpr float PqC1 = 0.8359375F;
constexpr float PqC2 = 18.8515625F;
constexpr float PqC3 = 18.6875F;
constexpr float HlgA = 0.17883277F;
constexpr float HlgB = 0.28466892F;
constexpr float HlgC = 0.55991073F;
constexpr float HlgGamma = 1.2F;
constexpr float CctCut = 0.0078125F;
constexpr float CctSlope = 10.5402377416545F;
constexpr float CctOffset = 0.0729055341958355F;

float signedPower(float value, float exponent) { return std::copysign(std::pow(std::abs(value), exponent), value); }

} // namespace

VideoSignal VideoSignal::of(const QString& name) {
    const QString n = name.toLower();
    const auto has = [&n](const char* part) { return n.contains(QLatin1String(part)); };
    VideoSignal signal;
    signal.transfer = has("acescct")                                            ? SignalTransfer::AcesCct
                      : has("linear") || has("acescg") || has("aces2065")       ? SignalTransfer::Linear
                      : has("pq") || has("2084")                                ? SignalTransfer::Pq
                      : has("hlg")                                              ? SignalTransfer::Hlg
                      : has("2.6") || has("dci")                                ? SignalTransfer::Gamma26
                      : has("srgb") || has("display p3")                        ? SignalTransfer::Srgb
                                                                                : SignalTransfer::Gamma24;
    signal.primaries = has("2020") || has("2100")                   ? SignalPrimaries::Rec2020
                       : has("p3")                                  ? SignalPrimaries::P3D65
                       : has("acescg") || has("acescct") || has("ap1") ? SignalPrimaries::AcesAp1
                       : has("aces2065") || has("ap0")              ? SignalPrimaries::AcesAp0
                                                                    : SignalPrimaries::Rec709;
    return signal;
}

Matrix VideoSignal::toXyz(SignalPrimaries primaries) { return rounded(exactToXyz(primaries)); }

Matrix VideoSignal::between(SignalPrimaries from, SignalPrimaries to) {
    return rounded(product(inverse(exactToXyz(to)), exactToXyz(from)));
}

float VideoSignal::decode(SignalTransfer transfer, float code) {
    switch (transfer) {
    case SignalTransfer::Gamma24: return signedPower(code, 2.4F);
    case SignalTransfer::Gamma26: return signedPower(code, 2.6F);
    case SignalTransfer::Srgb: {
        const float v = std::abs(code);
        return std::copysign(v <= 0.04045F ? v / 12.92F : std::pow((v + 0.055F) / 1.055F, 2.4F), code);
    }
    case SignalTransfer::Pq: {
        const float p = std::pow(std::clamp(code, 0.0F, 1.0F), 1.0F / PqM2);
        return PqPeakNits / WhiteNits * std::pow(std::max(p - PqC1, 0.0F) / (PqC2 - PqC3 * p), 1.0F / PqM1);
    }
    case SignalTransfer::Hlg: {
        const float v = std::max(code, 0.0F);
        const float scene = v <= 0.5F ? v * v / 3.0F : (std::exp((v - HlgC) / HlgA) + HlgB) / 12.0F;
        return HlgPeakNits / WhiteNits * std::pow(scene, HlgGamma);
    }
    case SignalTransfer::Linear: return code;
    case SignalTransfer::AcesCct:
        return code <= CctSlope * CctCut + CctOffset ? (code - CctOffset) / CctSlope : std::exp2(std::min(code, 1.5F) * 17.52F - 9.72F);
    }
    return code;
}

float VideoSignal::encode(SignalTransfer transfer, float light) {
    switch (transfer) {
    case SignalTransfer::Gamma24: return signedPower(light, 1.0F / 2.4F);
    case SignalTransfer::Gamma26: return signedPower(light, 1.0F / 2.6F);
    case SignalTransfer::Srgb: {
        const float v = std::abs(light);
        return std::copysign(v <= 0.0031308F ? v * 12.92F : 1.055F * std::pow(v, 1.0F / 2.4F) - 0.055F, light);
    }
    case SignalTransfer::Pq: {
        // Above 10,000 nits the curve goes on: such a value is seen as over.
        const float p = std::pow(std::max(light, 0.0F) * WhiteNits / PqPeakNits, PqM1);
        return std::pow((PqC1 + PqC2 * p) / (1.0F + PqC3 * p), PqM2);
    }
    case SignalTransfer::Hlg: {
        const float scene = std::pow(std::max(light, 0.0F) * WhiteNits / HlgPeakNits, 1.0F / HlgGamma);
        return scene <= 1.0F / 12.0F ? std::sqrt(3.0F * scene) : HlgA * std::log(12.0F * scene - HlgB) + HlgC;
    }
    case SignalTransfer::Linear: return light;
    case SignalTransfer::AcesCct: return light <= CctCut ? CctSlope * light + CctOffset : (std::log2(light) + 9.72F) / 17.52F;
    }
    return light;
}
