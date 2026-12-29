#include "AmbisonicDecoder.h"

#include "SpatialPanner.h"

#include <cmath>
#include <cstddef>
#include <vector>

namespace {

constexpr double Pi = 3.14159265358979323846;

struct Point {
    std::array<float, 3> direction{}; // x right, y front, z up
    float share = 0.0F;               // of the sphere; all add up to 1
};

// Points on `rings` circles whose heights are the nodes of the Gauss-Legendre
// quadrature: sums over them are exact integrals over the sphere for harmonics
// up to degree min(2 * rings, perRing) - 1.
void fillSphere(Point* points, int rings, int perRing) {
    for (int ring = 0; ring < rings; ++ring) {
        // Root of the Legendre polynomial by Newton's method.
        double z = std::cos(Pi * (ring + 0.75) / (rings + 0.5));
        double slope = 1.0;
        for (int step = 0; step < 50; ++step) {
            double previous = 1.0;
            double value = z;
            for (int degree = 2; degree <= rings; ++degree) {
                const double next = ((2 * degree - 1) * z * value - (degree - 1) * previous) / degree;
                previous = value;
                value = next;
            }
            slope = rings * (z * value - previous) / (z * z - 1.0);
            z -= value / slope;
        }
        const double share = 1.0 / ((1.0 - z * z) * slope * slope) / perRing;
        for (int index = 0; index < perRing; ++index) {
            const double azimuth = 2.0 * Pi * (index + 0.5) / perRing;
            const double level = std::sqrt(1.0 - z * z);
            *points++ = {{static_cast<float>(level * std::sin(azimuth)),
                          static_cast<float>(level * std::cos(azimuth)), static_cast<float>(z)},
                         static_cast<float>(share)};
        }
    }
}

// Enough for products of two harmonics of 3rd degree.
constexpr int RotationPoints = 4 * 8;
const std::array<Point, RotationPoints> rotationPoints = [] {
    std::array<Point, RotationPoints> points;
    fillSphere(points.data(), 4, 8);
    return points;
}();

constexpr int degreeOf(int channel) noexcept {
    return channel >= 9 ? 3 : channel >= 4 ? 2 : channel >= 1 ? 1 : 0;
}

} // namespace

std::array<float, MaxAmbisonicChannels> AmbisonicDecoder::encode(
    const std::array<float, 3>& direction) noexcept {
    // AmbiX axes: x front, y left, z up.
    const float x = direction[1];
    const float y = -direction[0];
    const float z = direction[2];
    constexpr float Root3 = 1.7320508F;
    constexpr float Root15 = 3.8729833F;
    constexpr float Root58 = 0.79056942F; // sqrt(5/8)
    constexpr float Root38 = 0.61237244F; // sqrt(3/8)
    return {1.0F,
            y,
            z,
            x,
            Root3 * x * y,
            Root3 * y * z,
            0.5F * (3.0F * z * z - 1.0F),
            Root3 * x * z,
            0.5F * Root3 * (x * x - y * y),
            Root58 * y * (3.0F * x * x - y * y),
            Root15 * x * y * z,
            Root38 * y * (5.0F * z * z - 1.0F),
            0.5F * z * (5.0F * z * z - 3.0F),
            Root38 * x * (5.0F * z * z - 1.0F),
            0.5F * Root15 * z * (x * x - y * y),
            Root58 * x * (x * x - 3.0F * y * y)};
}

const AmbisonicDecoder& AmbisonicDecoder::forLayout(SpeakerLayout layout) {
    return tableForLayout<AmbisonicDecoder>(layout);
}

AmbisonicDecoder::AmbisonicDecoder(SpeakerLayout layout) {
    constexpr int Rings = 24;
    constexpr int PerRing = 48;
    std::vector<Point> points(static_cast<std::size_t>(Rings * PerRing));
    fillSphere(points.data(), Rings, PerRing);
    const SpatialPanner& panner = SpatialPanner::forLayout(layout);
    for (const Point& point : points) {
        const auto& [x, y, z] = point.direction;
        const SpatialPanner::Gains speakers = panner.gains({x, y, std::max(0.0F, z), 0.0F});
        const auto wave = encode(point.direction);
        for (std::size_t channel = 0; channel < wave.size(); ++channel) {
            const float gain = point.share * wave[channel] *
                               static_cast<float>(2 * degreeOf(static_cast<int>(channel)) + 1);
            for (std::size_t speaker = 0; speaker < speakers.size(); ++speaker) {
                plain_[channel][speaker] += gain * speakers[speaker];
            }
        }
    }
    for (int order = 0; order <= MaxAmbisonicOrder; ++order) {
        auto& weights = weights_[static_cast<std::size_t>(order)];
        // max rE: Legendre polynomials at the angle of the widest useful lobe.
        const double z = std::cos(137.9 / (order + 1.51) * Pi / 180.0);
        const double legendre[] = {1.0, z, 0.5 * (3.0 * z * z - 1.0), 0.5 * z * (5.0 * z * z - 3.0)};
        // Power of waves from all directions, on average 1. The harmonics are
        // orthogonal, so the channels simply add up.
        double power = 0.0;
        for (int channel = 0; channel < (order + 1) * (order + 1); ++channel) {
            const int degree = degreeOf(channel);
            for (const float gain : plain_[static_cast<std::size_t>(channel)]) {
                power += std::pow(legendre[degree] * static_cast<double>(gain), 2) / (2 * degree + 1);
            }
        }
        for (int degree = 0; degree <= order; ++degree) {
            weights[static_cast<std::size_t>(degree)] =
                static_cast<float>(legendre[degree] / std::sqrt(power));
        }
    }
}

AmbisonicDecoder::Gains AmbisonicDecoder::field(const SoundfieldRotation& rotation) const noexcept {
    if (rotation == SoundfieldRotation()) {
        return plain_;
    }
    const FieldTurn turned(rotation);
    // Decoder times rotation. The rotation of a degree is the integral of its
    // turned harmonics times the plain ones, here a sum over few points; the
    // decoder is applied to each point first, which saves the matrix.
    Gains gains{};
    for (const Point& point : rotationPoints) {
        const auto after = encode(turned(point.direction));
        const auto before = encode(point.direction);
        int channel = 0;
        for (int degree = 0; degree <= MaxAmbisonicOrder; ++degree) {
            const int end = (degree + 1) * (degree + 1);
            std::array<float, MaxSpeakers> heard{};
            for (int each = channel; each < end; ++each) {
                const auto at = static_cast<std::size_t>(each);
                for (std::size_t speaker = 0; speaker < heard.size(); ++speaker) {
                    heard[speaker] += after[at] * plain_[at][speaker];
                }
            }
            const float share = point.share * static_cast<float>(2 * degree + 1);
            for (; channel < end; ++channel) {
                const auto at = static_cast<std::size_t>(channel);
                for (std::size_t speaker = 0; speaker < heard.size(); ++speaker) {
                    gains[at][speaker] += share * before[at] * heard[speaker];
                }
            }
        }
    }
    return gains;
}
