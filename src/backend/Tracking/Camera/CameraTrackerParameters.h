#pragma once

#include "backend/Scene3D/Graph/SceneParameters.h"

#include <cstdint>
#include <vector>

// Value layout of the Camera Tracker (3D) node (catalog id
// "scene3d.cameraTracker", Library/Scene3DEffects.cpp) and the settings the
// three stages read from it. Each stage hashes only its own block, so a
// changed alignment never re-tracks or re-solves, a changed lens never
// re-tracks.
namespace CameraTrackerValues {
// --- Phase 1: features (key of every tracked frame) ------------------------
inline constexpr int MaskMode = 0;        // 0 exclude the mask (moving objects), 1 track only inside it
inline constexpr int AnalysisSize = 1;    // 0 270p, 1 540p, 2 1080p, 3 full size
inline constexpr int FeatureCount = 2;    // features kept alive per frame
inline constexpr int MinimumDistance = 3; // px of the analysis picture between features
inline constexpr int WindowRadius = 4;    // Lucas-Kanade window, px
inline constexpr int PyramidLevels = 5;
inline constexpr int RoundTrip = 6;       // forward-backward limit, px
inline constexpr int CutSensitivity = 7;  // 0..1
inline constexpr int MinimumTracks = 8;   // fewer surviving tracks end a segment
// --- Phase 2 / 3: lens and solve (key of the solve) ------------------------
inline constexpr int Profile = 9;         // cameraProfiles() (0 = the values below)
inline constexpr int FocalLength = 10;    // mm, start value or fixed
inline constexpr int FilmbackWidth = 11;  // mm
inline constexpr int FilmbackHeight = 12; // mm
inline constexpr int PixelAspect = 13;
inline constexpr int FocalMode = 14;      // 0 fixed, 1 solve (start value above)
inline constexpr int DistortionMode = 15; // CameraDistortionMode
inline constexpr int K1 = 16;             // start / fixed values
inline constexpr int K2 = 17;
inline constexpr int P1 = 18;
inline constexpr int P2 = 19;
inline constexpr int OutlierThreshold = 20; // px: observations above it are dropped
inline constexpr int KeyframeSpacing = 21;  // parallax between keyframes, % of the picture height
// --- Alignment (key of the aligned world) -----------------------------------
inline constexpr int Ground = 22;        // 0 off, 1 auto (dominant plane), 2 through points A, B, C
inline constexpr int GroundA = 23;       // point ids (-1 = none)
inline constexpr int GroundB = 24;
inline constexpr int GroundC = 25;
inline constexpr int OriginPoint = 26;   // -1 = below the first camera
inline constexpr int AxisPoint = 27;     // +X towards this point; -1 = the first camera's right
inline constexpr int ScalePointA = 28;
inline constexpr int ScalePointB = 29;
inline constexpr int ScaleDistance = 30; // metres between A and B
inline constexpr int CameraHeight = 31;  // metres above the ground (no scale points)
inline constexpr int Count = 32;
} // namespace CameraTrackerValues

// Object Tracker (3D), "scene3d.objectTracker": the same values up to the
// alignment (phase 1 to 3), then where the object's own axes lie. Features are
// followed inside the mask, and the object holds still while the camera moves
// around it: the same solve.
namespace ObjectTrackerValues {
inline constexpr int OriginPoint = 22; // -1 = the middle of the points
inline constexpr int AxisPoint = 23;   // +X towards this point; -1 = the camera's right at the first frame
inline constexpr int ScalePointA = 24;
inline constexpr int ScalePointB = 25;
inline constexpr int ScaleDistance = 26; // metres between A and B
inline constexpr int Distance = 27;      // metres from the camera at the first frame (no scale points)
inline constexpr int Count = 28;
} // namespace ObjectTrackerValues

// What a 3D Track input does to its Mesh 3D, Text 3D, Light 3D or card: four
// values after the scene block, which never reach the recipe row.
namespace TrackLinkValues {
inline constexpr int Mode = 0;
inline constexpr int OffsetX = 1; // metres along the axes of the track
inline constexpr int OffsetY = 2;
inline constexpr int OffsetZ = 3;
inline constexpr int Count = 4;
inline constexpr int MatchMove = 0; // moves with the track
inline constexpr int Stabilize = 1; // takes the motion since the first solved frame back
} // namespace TrackLinkValues

enum class CameraDistortionMode : int { Off = 0, Fixed = 1, SolveK1 = 2, SolveK1K2 = 3, SolveAll = 4 };
inline constexpr int CameraDistortionModeCount = 5;

enum class CameraGroundMode : int { Off = 0, Auto = 1, Points = 2 };

// Camera 3D: how its Track input (a Camera Tracker (3D)) drives it. The
// value lies after the scene block (SceneValues::CameraFloats), so it never
// reaches a recipe row: a camera without a tracker renders and hashes as
// before.
namespace CameraTrackModeValues {
inline constexpr int Follow = 0; // the tracked pose and field of view replace the camera's
inline constexpr int Offset = 1; // tracked pose * the camera's own transform (an offset in camera space)
inline constexpr int Baked = 2;  // the camera's own keyframes (Bake to Keyframes); the input is ignored
inline constexpr int Count = 3;
} // namespace CameraTrackModeValues

// Camera 3D: its lens distortion, the values after Track Mode (outside the
// scene block as well). Render 3D distorts its picture with the active
// camera's distortion (EffectKernel::LensDistort):
//  - From track: the lens the camera's Camera Tracker (3D) solved, while the
//    tracker drives it (Follow / Track + Offset); none otherwise;
//  - Manual: K1, K2, P1, P2 below (Bake to Keyframes writes the solved lens
//    here, so a baked camera keeps it);
//  - Off: a pinhole, whatever the tracker solved.
// All zero is a pinhole; only a camera with distortion changes the recipe.
namespace CameraLensValues {
inline constexpr int Mode = SceneValues::CameraFloats + 1;
inline constexpr int K1 = Mode + 1;
inline constexpr int K2 = Mode + 2;
inline constexpr int P1 = Mode + 3;
inline constexpr int P2 = Mode + 4;
inline constexpr int FromTrack = 0;
inline constexpr int Manual = 1;
inline constexpr int Off = 2;
inline constexpr int ModeCount = 3;
} // namespace CameraLensValues

struct FeatureTrackSettings {
    bool insideMask = false;
    int analysisHeight = 540; // 0 = source height
    int featureCount = 400;
    int minimumDistance = 12;
    int windowRadius = 7;
    int pyramidLevels = 4;
    float roundTrip = 0.5F;
    float cutSensitivity = 0.5F;
    int minimumTracks = 24;
    std::uint64_t hash() const;
};

struct CameraSolveSettings {
    double focalMm = 35.0;
    double filmbackWidthMm = 36.0;
    double filmbackHeightMm = 24.0;
    double pixelAspect = 1.0;
    bool solveFocal = false;
    CameraDistortionMode distortion = CameraDistortionMode::Off;
    double k1 = 0.0;
    double k2 = 0.0;
    double p1 = 0.0;
    double p2 = 0.0;
    double outlierThreshold = 2.0;  // px
    double keyframeSpacing = 0.03;  // share of the picture height
    std::uint64_t hash() const;
};

struct CameraAlignSettings {
    // An object: no ground, the origin on it, the camera's axes as its own.
    bool object = false;
    double objectDistance = 5.0; // metres, without scale points
    CameraGroundMode ground = CameraGroundMode::Auto;
    std::int32_t groundPoints[3] = {-1, -1, -1};
    std::int32_t origin = -1;
    std::int32_t axis = -1;
    std::int32_t scaleA = -1;
    std::int32_t scaleB = -1;
    double scaleDistance = 1.0;
    double cameraHeight = 1.7;
    std::uint64_t hash() const;
};

namespace CameraTrackerSettings {
// From normalised node values (EffectDefinition::normalizedValues).
FeatureTrackSettings features(const std::vector<float>& values);
CameraSolveSettings solve(const std::vector<float>& values);
CameraAlignSettings align(const std::vector<float>& values);
CameraAlignSettings alignObject(const std::vector<float>& values); // ObjectTrackerValues
} // namespace CameraTrackerSettings
