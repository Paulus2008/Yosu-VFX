#pragma once

#include "backend/Time/RationalTime.h"

#include <QJsonObject>
#include <QString>

#include <array>
#include <cstdint>
#include <vector>

// The data of the Camera Tracker (3D): plain, serialisable, testable values
// without any reference to the effect graph, the scene or the renderer.
//
//  - FeatureTrackCache: the 2D feature tracks per frame (phase 1), the
//    analysis cache. Each frame carries a key that chains everything it was
//    measured from (source, settings, region, mask, the frame before), so
//    a run reuses exactly the prefix that is still valid and a cancelled
//    run resumes where it stopped.
//  - CameraTrackData: the solved camera per frame (phase 2 / 3) and the 3D
//    points: the decoupled package a Camera 3D reads on its Track input.
//    It never contains a camera object, only numbers.
//
// Frames are exact: whole frames of the timeline rate since the start of
// the clip's source (EffectContext::sourceFrame), like keyframes.

namespace CameraTrackFlags {
inline constexpr std::uint32_t Solved = 1U << 0;       // a camera is known at this frame
inline constexpr std::uint32_t SegmentStart = 1U << 1; // first frame of a segment
inline constexpr std::uint32_t SceneCut = 1U << 2;     // a cut before this frame
inline constexpr std::uint32_t Dark = 1U << 3;         // too dark to track
inline constexpr std::uint32_t Blurred = 1U << 4;      // no detail (motion blur, flat)
inline constexpr std::uint32_t FewFeatures = 1U << 5;  // too few tracks survived
inline constexpr std::uint32_t Keyframe = 1U << 6;     // part of the bundle adjustment
inline constexpr std::uint32_t HighError = 1U << 7;    // reprojection error above the limit
inline constexpr std::uint32_t Dropout = Dark | Blurred | FewFeatures;
} // namespace CameraTrackFlags

// One tracked feature in one frame: id (stable along its track), position
// in analysis pixels (pixel-index coordinates, 0 = centre of the first
// pixel).
// The grid feature positions are measured on: 1/1000 analysis pixel (far
// below the tracking accuracy). The tracker stores positions on it, the
// project file writes them as integers of it, so a saved analysis loads back
// bit for bit (and a resumed run continues from exactly what was measured).
float featureGrid(float value);

struct FeatureObservation {
    std::int32_t id = 0;
    float x = 0.0F;
    float y = 0.0F;
    bool operator==(const FeatureObservation& o) const { return id == o.id && x == o.x && y == o.y; }
};

struct FeatureFrame {
    std::int64_t frame = 0;
    std::uint64_t key = 0;   // chained cache key (see above)
    std::uint32_t flags = 0; // CameraTrackFlags: SegmentStart, SceneCut, Dropout
    std::int32_t segment = 0;
    std::vector<FeatureObservation> points;
    bool operator==(const FeatureFrame& o) const {
        return frame == o.frame && key == o.key && flags == o.flags && segment == o.segment && points == o.points;
    }
};

struct FeatureTrackCache {
    int width = 0;  // analysis picture size
    int height = 0;
    std::int32_t nextId = 0;
    std::vector<FeatureFrame> frames; // sorted, contiguous

    bool isEmpty() const noexcept { return frames.empty(); }
    const FeatureFrame* at(std::int64_t frame) const;
    QJsonObject toJson() const;
    static FeatureTrackCache fromJson(const QJsonObject& object);
    bool operator==(const FeatureTrackCache& o) const {
        return width == o.width && height == o.height && nextId == o.nextId && frames == o.frames;
    }
};

// Optics the solve used or found: lens (mm), gate and Brown-Conrady
// distortion (k1, k2 radial, p1, p2 tangential) in normalised image
// coordinates (x / fx, y / fy about the picture centre).
struct CameraLens {
    double focalMm = 35.0;
    double filmbackWidthMm = 36.0;
    double filmbackHeightMm = 24.0;
    double pixelAspect = 1.0;
    double k1 = 0.0;
    double k2 = 0.0;
    double p1 = 0.0;
    double p2 = 0.0;
    bool operator==(const CameraLens& o) const {
        return focalMm == o.focalMm && filmbackWidthMm == o.filmbackWidthMm &&
               filmbackHeightMm == o.filmbackHeightMm && pixelAspect == o.pixelAspect && k1 == o.k1 &&
               k2 == o.k2 && p1 == o.p1 && p2 == o.p2;
    }
};

// The camera at one frame, in the aligned world of the scene (right handed,
// +Y up, metres): `rotation` is camera -> world (row major 3 x 3, columns =
// camera axes; the camera looks along its -Z, +Y up, the Camera 3D
// convention), `position` the camera centre.
struct CameraTrackFrame {
    std::int64_t frame = 0;
    std::uint32_t flags = 0;
    std::int32_t segment = 0;
    std::array<double, 9> rotation{1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::array<double, 3> position{0, 0, 0};
    double focalMm = 35.0;
    float confidence = 0.0F; // 0..1
    float error = 0.0F;      // RMS reprojection error of the frame, px
    std::int32_t tracks = 0; // observations used
    bool solved() const noexcept { return (flags & CameraTrackFlags::Solved) != 0; }
    bool operator==(const CameraTrackFrame& o) const {
        return frame == o.frame && flags == o.flags && segment == o.segment && rotation == o.rotation &&
               position == o.position && focalMm == o.focalMm && confidence == o.confidence &&
               error == o.error && tracks == o.tracks;
    }
};

// A triangulated feature (world, metres) with its RMS reprojection error.
struct CameraTrackPoint {
    std::int32_t id = 0;
    std::int32_t segment = 0;
    std::array<double, 3> position{0, 0, 0};
    float error = 0.0F;
    std::int32_t observations = 0;
    bool operator==(const CameraTrackPoint& o) const {
        return id == o.id && segment == o.segment && position == o.position && error == o.error &&
               observations == o.observations;
    }
};

enum class CameraFocalOrigin : int { Fixed = 0, Solved = 1, StartValue = 2 };

// A contiguous stretch without cut or dropout, solved on its own.
struct CameraTrackSegment {
    std::int64_t first = 0;
    std::int64_t last = -1;
    bool solved = false;
    double error = 0.0; // RMS reprojection error, px
    std::int32_t keyframes = 0;
    std::int32_t points = 0;
    bool nodal = false; // no parallax: solved as a pure rotation (points at a nominal distance)
    // Where the segment's focal length comes from: the start value with
    // Focal = Fixed, solved, or (a nodal pan with too little rotation to
    // measure it) the start value although Focal = Solve was asked for.
    CameraFocalOrigin focal = CameraFocalOrigin::Fixed;
    double focalMm = 0.0;         // the focal length of the segment
    double rotationDegrees = 0.0; // nodal: the largest rotation between its keyframes
    // A nodal segment solves its focal length only from this much rotation.
    static constexpr double MinimumNodalFocalPan = 12.0;
    bool operator==(const CameraTrackSegment& o) const {
        return first == o.first && last == o.last && solved == o.solved && error == o.error &&
               keyframes == o.keyframes && points == o.points && nodal == o.nodal && focal == o.focal &&
               focalMm == o.focalMm && rotationDegrees == o.rotationDegrees;
    }
};

struct CameraTrackData {
    FrameRate rate;
    int width = 0;  // analysed picture (pixels): intrinsics and overlay scale
    int height = 0;
    CameraLens lens;            // solved (focal / k1 refined if asked)
    double error = 0.0;         // RMS reprojection error of everything solved, px
    std::vector<CameraTrackFrame> frames; // sorted, contiguous over the analysed range
    std::vector<CameraTrackPoint> points;
    std::vector<CameraTrackSegment> segments;

    bool isEmpty() const noexcept { return frames.empty(); }
    const CameraTrackFrame* at(std::int64_t frame) const;
    // The solved camera at `frame`, or null (outside the range, a cut, a
    // dropout, a failed segment): a gap.
    const CameraTrackFrame* solvedAt(std::int64_t frame) const;
    // The solved frame nearest to `frame` (the earlier one on a tie), or
    // null without any: the 3D view holds the camera there in a gap.
    const CameraTrackFrame* nearestSolved(std::int64_t frame) const;
    // Any solved frame (stops at the first): false = not analysed or failed.
    bool hasSolution() const;
    const CameraTrackPoint* point(std::int32_t id) const;
    int solvedFrames() const;

    QJsonObject toJson() const;
    static CameraTrackData fromJson(const QJsonObject& object);
    bool operator==(const CameraTrackData& o) const {
        return rate == o.rate && width == o.width && height == o.height && lens == o.lens && error == o.error && frames == o.frames &&
               points == o.points && segments == o.segments;
    }
};

// What a Camera Tracker (3D) node keeps (EffectInstance::cameraTrack):
//  - `features`: the 2D tracks (phase 1, the expensive part: decoding);
//  - `raw`: the solve in its own coordinates (each segment: first camera
//    at the origin), keyed by `solveKey` (features + lens + solve
//    settings), so unchanged inputs are never solved twice;
//  - `solve`: `raw` moved into the aligned world (ground, origin, axis,
//    scale), keyed by `alignKey`. Re-aligning needs neither tracking nor
//    solving. `solve` is the package Camera 3D reads.
struct CameraTrackAnalysis {
    QString source;
    FeatureTrackCache features;
    CameraTrackData raw;
    CameraTrackData solve;
    std::uint64_t solveKey = 0;
    std::uint64_t alignKey = 0;

    QJsonObject toJson() const;
    static CameraTrackAnalysis fromJson(const QJsonObject& object);
    bool operator==(const CameraTrackAnalysis& o) const {
        return source == o.source && features == o.features && raw == o.raw && solve == o.solve &&
               solveKey == o.solveKey && alignKey == o.alignKey;
    }
};
