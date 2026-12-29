#pragma once

#include "CameraGeometry.h"

#include <cstdint>
#include <optional>
#include <vector>

// Two-view and resection geometry of the camera solver, deterministic
// (a fixed-seed generator drives RANSAC, so the same input always gives
// the same result: cache keys stay meaningful).
namespace EpipolarGeometry {

using CameraGeometry::M3;
using CameraGeometry::Pose;
using CameraGeometry::V3;

struct Match {
    double x0 = 0.0;
    double y0 = 0.0;
    double x1 = 0.0;
    double y1 = 0.0;
};

struct EpipolarFit {
    bool ok = false;
    M3 matrix;                 // F (pixels) or E (normalised coordinates)
    std::vector<char> inliers; // per match
    int inlierCount = 0;
};

// RANSAC + 8-point (Hartley normalisation, rank 2; `essential` also forces
// the singular values to (1, 1, 0)). `threshold`: Sampson distance in the
// units of the matches.
EpipolarFit fitEpipolar(const std::vector<Match>& matches, double threshold, bool essential, int iterations = 256);
// Squared Sampson distance of one match.
double sampson(const M3& f, const Match& match);

// The camera of view 1 relative to view 0 (identity) from an essential
// matrix: the one of four decompositions with most points in front of both
// cameras. Baseline 1. Triangulates the inliers into `points` (NaN-free
// entries only where `valid`).
bool decomposeEssential(const M3& e, const std::vector<Match>& normalisedMatches, const std::vector<char>& inliers,
                        Pose* second, std::vector<V3>* points, std::vector<char>* valid);

// The homography between the two views (view 1 = H view 0; 4-point RANSAC, then
// least squares): what a flat scene follows, whose essential matrix is not
// determined. `threshold`: distance in view 1.
EpipolarFit fitHomography(const std::vector<Match>& matches, double threshold, int iterations = 256);
// The cameras of view 1 (baseline 1) a plane seen under `homography` allows:
// two that both see it, none for a pure rotation. Other views decide.
std::vector<Pose> decomposeHomography(const M3& homography, const std::vector<Match>& normalisedMatches,
                                      const std::vector<char>& inliers);

// Linear (DLT) triangulation from any number of views (normalised image
// coordinates). False if degenerate.
struct View {
    const Pose* pose = nullptr;
    double x = 0.0;
    double y = 0.0;
};
bool triangulate(const std::vector<View>& views, V3* point);
// The largest angle (degrees) between the rays of `point` to the camera
// centres of `views`.
double triangulationAngle(const std::vector<View>& views, const V3& point);

// Camera pose from 3D-2D correspondences (normalised coordinates): RANSAC
// over the linear 6-point DLT; `threshold` in normalised units.
struct Correspondence3 {
    V3 point;
    double x = 0.0;
    double y = 0.0;
};
std::optional<Pose> resectLinear(const std::vector<Correspondence3>& correspondences, double threshold,
                                 int iterations = 128);

// Rotation that best maps the unit vectors `from` onto `to` (Kabsch).
M3 alignRotation(const std::vector<V3>& from, const std::vector<V3>& to);

// Deterministic generator (xorshift64*).
class Random final {
public:
    explicit Random(std::uint64_t seed) : state_(seed ? seed : 0x9E3779B97F4A7C15ULL) {}
    std::uint64_t next() {
        state_ ^= state_ >> 12;
        state_ ^= state_ << 25;
        state_ ^= state_ >> 27;
        return state_ * 2685821657736338717ULL;
    }
    int below(int n) { return n <= 0 ? 0 : static_cast<int>(next() % static_cast<std::uint64_t>(n)); }

private:
    std::uint64_t state_;
};

} // namespace EpipolarGeometry
