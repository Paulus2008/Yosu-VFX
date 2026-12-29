#pragma once

#include "SpatialTrack.h"
#include "SpeakerLayout.h"

#include <array>
#include <vector>

// Places a mono source in a speaker layout: 3D vector base amplitude panning
// (Pulkki, 1997) between the two or three speakers around its direction,
// widened by the radius. The gains always carry constant power, so a moving
// source keeps its loudness.
//
//   Direction  The upper hemisphere is covered by triangles of speakers.
//              Where a layout has none (above a 2D ring, behind the height
//              pair) a virtual speaker closes the gap and hands its share to
//              its neighbours. At ear height only the two neighbours play.
//   Radius     Blends from the point source to a lobe around the direction
//              (the neighbouring speakers first) up to all speakers alike.
//   Centre     A source at the listener has no direction: within
//              CentreZone it widens to all speakers, so a flight through
//              the centre does not jump from front to back.
//   Stereo     The 7.1 gains through the stereo downmix: a stereo project
//              sounds like the downmix of a surround project.
//
// The LFE gets nothing. Immutable after construction; gains() may run on the
// audio thread (no allocation, no lock).
class SpatialPanner final {
public:
    using Gains = std::array<float, MaxSpeakers>;
    static constexpr float CentreZone = 0.3F;

    // The panner of a layout, built on first use (not on the audio thread:
    // AudioMixPlan::build() does it).
    static const SpatialPanner& forLayout(SpeakerLayout layout);

    explicit SpatialPanner(SpeakerLayout layout);

    // Gain per channel of the layout, 0 for unused entries.
    Gains gains(const SpatialPosition& position) const noexcept;

private:
    using Vector = std::array<float, 3>;
    static constexpr int MaxVirtual = 3;
    static constexpr int MaxVertices = MaxSpeakers + MaxVirtual;
    static constexpr int MaxTriangles = 18;

    struct Triangle {
        std::array<int, 3> vertices{};
        // Rows of the inverse speaker matrix: gain i = row i · direction.
        std::array<Vector, 3> inverse{};
    };

    void addTriangle(int a, int b, int c);
    // A virtual speaker at `direction` whose signal its neighbours share: its vertex.
    int addVirtual(const std::vector<int>& neighbours, const Vector& direction);
    // Four corners in order, which meet in a virtual speaker: a diagonal would
    // make left and right unlike.
    void addQuad(int a, int b, int c, int d);
    void pointPowers(const Vector& direction, Gains& powers) const noexcept;

    // Layout the triangles are built for (7.1 for Stereo).
    const SpeakerLayoutInfo* speakers_ = nullptr;
    bool foldToStereo_ = false;
    std::array<Vector, MaxVertices> directions_{};
    std::array<Triangle, MaxTriangles> triangles_{};
    int triangleCount_ = 0;
    // The virtual speakers (vertices from speakers_->channels on): which channels
    // share each, and how much they get.
    std::array<std::array<float, MaxSpeakers>, MaxVirtual> virtualShares_{};
    int virtualCount_ = 0;
};
