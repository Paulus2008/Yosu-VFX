#include "SpatialPanner.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

constexpr float Pi = 3.14159265358979F;
// Share of a speaker in the lobe of a just widened source, by the angle to
// it (cosine): the eighth power leaves about its neighbours.
float narrowLobe(float cosine) noexcept {
    const float facing = std::max(0.0F, 0.5F + 0.5F * cosine);
    const float squared = facing * facing;
    return squared * squared * squared * squared;
}

using Vector = std::array<float, 3>;

float dot(const Vector& a, const Vector& b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vector cross(const Vector& a, const Vector& b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

Vector normalized(const Vector& v) noexcept {
    const float length = std::sqrt(dot(v, v));
    return {v[0] / length, v[1] / length, v[2] / length};
}

Vector directionOf(const Speaker& speaker) noexcept {
    const float azimuth = speaker.azimuth * Pi / 180.0F;
    const float elevation = speaker.elevation * Pi / 180.0F;
    return {std::sin(azimuth) * std::cos(elevation), std::cos(azimuth) * std::cos(elevation),
            std::sin(elevation)};
}

} // namespace

const SpatialPanner& SpatialPanner::forLayout(SpeakerLayout layout) {
    return tableForLayout<SpatialPanner>(layout);
}

SpatialPanner::SpatialPanner(SpeakerLayout layout)
    : speakers_(&speakerLayoutInfo(layout == SpeakerLayout::Stereo ? SpeakerLayout::Surround71
                                                                   : layout)),
      foldToStereo_(layout == SpeakerLayout::Stereo) {
    // The ring at ear height, clockwise, and the heights: a pair {left, right} or four.
    std::vector<int> ring;
    std::vector<int> heights;
    for (int index = 0; index < speakers_->channels; ++index) {
        const Speaker& speaker = speakers_->speakers[static_cast<std::size_t>(index)];
        directions_[static_cast<std::size_t>(index)] = directionOf(speaker);
        if (!speaker.lowFrequency) {
            (speaker.elevation > 0.0F ? heights : ring).push_back(index);
        }
    }
    const auto azimuth = [this](int index) {
        return speakers_->speakers[static_cast<std::size_t>(index)].azimuth;
    };
    std::sort(ring.begin(), ring.end(), [&](int a, int b) { return azimuth(a) < azimuth(b); });
    const auto neighbour = [&](std::size_t at) { return ring[(at + 1) % ring.size()]; };

    if (heights.empty()) {
        // Nothing above: the zenith belongs to the whole ring.
        const int zenith = addVirtual(ring, {0.0F, 0.0F, 1.0F});
        for (std::size_t at = 0; at < ring.size(); ++at) {
            addTriangle(ring[at], neighbour(at), zenith);
        }
        return;
    }
    if (heights.size() == 4) {
        // Two rings: each side in triangles from speaker to speaker; front, back
        // and top have four corners.
        std::sort(heights.begin(), heights.end(), [&](int a, int b) { return azimuth(a) < azimuth(b); });
        const int backLeft = heights[0];
        const int frontLeft = heights[1];
        const int frontRight = heights[2];
        const int backRight = heights[3];
        // Lb Lss L R Rss Rb
        addTriangle(ring[0], ring[1], backLeft);
        addTriangle(ring[1], frontLeft, backLeft);
        addTriangle(ring[1], ring[2], frontLeft);
        addTriangle(ring[3], ring[4], frontRight);
        addTriangle(ring[4], backRight, frontRight);
        addTriangle(ring[4], ring[5], backRight);
        addQuad(ring[2], ring[3], frontRight, frontLeft);
        addQuad(ring[5], ring[0], backLeft, backRight);
        addQuad(frontLeft, frontRight, backRight, backLeft);
        return;
    }
    // One height pair: each side of the ring up to its own height speaker,
    // the front between centre and both, and the four corners behind.
    const int left = heights[0];
    const int right = heights[1];
    for (std::size_t at = 0; at + 1 < ring.size(); ++at) {
        const bool leftSide = azimuth(ring[at]) < 0.0F;
        addTriangle(ring[at], ring[at + 1], leftSide ? left : right);
        if (azimuth(ring[at]) == 0.0F) {
            addTriangle(ring[at], left, right);
        }
    }
    addQuad(ring.back(), ring.front(), left, right);
}

int SpatialPanner::addVirtual(const std::vector<int>& neighbours, const Vector& direction) {
    const auto index = static_cast<std::size_t>(virtualCount_++);
    const int vertex = speakers_->channels + static_cast<int>(index);
    directions_[static_cast<std::size_t>(vertex)] = direction;
    for (const int channel : neighbours) {
        virtualShares_[index][static_cast<std::size_t>(channel)] = 1.0F / std::sqrt(static_cast<float>(neighbours.size()));
    }
    return vertex;
}

void SpatialPanner::addQuad(int a, int b, int c, int d) {
    Vector middle{};
    for (const int corner : {a, b, c, d}) {
        for (std::size_t axis = 0; axis < 3; ++axis) {
            middle[axis] += directions_[static_cast<std::size_t>(corner)][axis];
        }
    }
    const int centre = addVirtual({a, b, c, d}, normalized(middle));
    addTriangle(a, b, centre);
    addTriangle(b, c, centre);
    addTriangle(c, d, centre);
    addTriangle(d, a, centre);
}

void SpatialPanner::addTriangle(int a, int b, int c) {
    const Vector& first = directions_[static_cast<std::size_t>(a)];
    const Vector& second = directions_[static_cast<std::size_t>(b)];
    const Vector& third = directions_[static_cast<std::size_t>(c)];
    const float determinant = dot(first, cross(second, third));
    Triangle& triangle = triangles_[static_cast<std::size_t>(triangleCount_++)];
    triangle.vertices = {a, b, c};
    triangle.inverse = {cross(second, third), cross(third, first), cross(first, second)};
    for (Vector& row : triangle.inverse) {
        for (float& value : row) {
            value /= determinant;
        }
    }
}

void SpatialPanner::pointPowers(const Vector& direction, Gains& powers) const noexcept {
    // The triangle around the direction is the one without negative gains;
    // rounding on an edge is settled by the largest smallest gain.
    const Triangle* best = nullptr;
    Vector bestGains{};
    float bestSmallest = -2.0F;
    for (int index = 0; index < triangleCount_; ++index) {
        const Triangle& triangle = triangles_[static_cast<std::size_t>(index)];
        const Vector gains{dot(triangle.inverse[0], direction), dot(triangle.inverse[1], direction),
                           dot(triangle.inverse[2], direction)};
        const float smallest = std::min({gains[0], gains[1], gains[2]});
        if (!best || smallest > bestSmallest) {
            best = &triangle;
            bestGains = gains;
            bestSmallest = smallest;
        }
    }
    Gains amplitudes{};
    for (std::size_t corner = 0; corner < 3; ++corner) {
        const float gain = std::max(0.0F, bestGains[corner]);
        const int vertex = best->vertices[corner];
        if (vertex < speakers_->channels) {
            amplitudes[static_cast<std::size_t>(vertex)] += gain;
        } else {
            for (std::size_t channel = 0; channel < amplitudes.size(); ++channel) {
                amplitudes[channel] += gain * virtualShares_[static_cast<std::size_t>(vertex - speakers_->channels)][channel];
            }
        }
    }
    float total = 0.0F;
    for (std::size_t channel = 0; channel < powers.size(); ++channel) {
        powers[channel] = amplitudes[channel] * amplitudes[channel];
        total += powers[channel];
    }
    for (float& power : powers) {
        power /= total;
    }
}

SpatialPanner::Gains SpatialPanner::gains(const SpatialPosition& position) const noexcept {
    const Vector offset{position.x, position.y, position.z};
    const float distance = std::sqrt(dot(offset, offset));
    const float directed = std::min(1.0F, distance / CentreZone);
    const float width = 1.0F - (1.0F - position.radius) * directed;
    const Vector direction = distance > 1e-6F
        ? Vector{offset[0] / distance, offset[1] / distance, offset[2] / distance}
        : Vector{0.0F, 1.0F, 0.0F};

    Gains powers{};
    pointPowers(direction, powers);
    if (width > 0.0F) {
        Gains lobe{};
        float total = 0.0F;
        for (int channel = 0; channel < speakers_->channels; ++channel) {
            const auto at = static_cast<std::size_t>(channel);
            if (speakers_->speakers[at].lowFrequency) {
                continue;
            }
            // Towards width 1 all speakers alike, also the opposite one.
            lobe[at] = (1.0F - width) * narrowLobe(dot(direction, directions_[at])) + width;
            total += lobe[at];
        }
        for (std::size_t channel = 0; channel < powers.size(); ++channel) {
            powers[channel] = (1.0F - width) * powers[channel] + width * lobe[channel] / total;
        }
    }

    Gains result{};
    for (int channel = 0; channel < speakers_->channels; ++channel) {
        const auto at = static_cast<std::size_t>(channel);
        const float gain = std::sqrt(powers[at]);
        if (foldToStereo_) {
            result[0] += gain * speakers_->speakers[at].downmix[0];
            result[1] += gain * speakers_->speakers[at].downmix[1];
        } else {
            result[at] = gain;
        }
    }
    return result;
}
