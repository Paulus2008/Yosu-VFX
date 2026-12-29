#pragma once

#include "MotionMatrix.h"

#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

// Value layout of the tracking nodes (catalog: Library/TransformEffects.cpp)
// and the settings the analysis reads from them. The analysis region comes
// first with the layout of the rectangle mask (centre x/y, width, height,
// rotation), so the viewer edits it with the same handles (MaskOverlay).

// transform.tracker: analysis settings, key-writer settings, then the
// animated result (written as keyframes by the analysis).
namespace TrackerValues {
inline constexpr int RegionX = 0;
inline constexpr int RegionY = 1;
inline constexpr int RegionWidth = 2;
inline constexpr int RegionHeight = 3;
inline constexpr int RegionRotation = 4;
inline constexpr int RegionMode = 5;        // 0 analyse inside, 1 analyse outside
inline constexpr int Model = 6;             // MotionModel
inline constexpr int ReferenceFrame = 7;    // source frame of the identity, -1 = first
inline constexpr int Smoothing = 8;         // noise filter radius, frames
inline constexpr int Output = 9;            // 0 full motion, 1 jitter only (stabilise)
inline constexpr int StabilizeSmoothing = 10; // radius of the kept camera path, frames
inline constexpr int KeyTolerance = 11;     // keyframe reduction, picture heights
inline constexpr int MinimumConfidence = 12;
inline constexpr int CutSensitivity = 13;
inline constexpr int Markers = 14;          // 0 off, 1 on
inline constexpr int AnalysisSize = 15;     // 0 270p, 1 540p, 2 1080p, 3 full size
inline constexpr int PyramidLevels = 16;
inline constexpr int GridSpacing = 17;      // px of the analysis picture
inline constexpr int WindowRadius = 18;     // px of the analysis picture
// The result (MotionParameters order), then the confidence.
inline constexpr int FirstMotion = 19;
inline constexpr int Confidence = FirstMotion + MotionParameters::Count; // 27
inline constexpr int Count = Confidence + 1;                              // 28
} // namespace TrackerValues

// transform.transform: how a motion is applied, then a manual transform.
namespace TransformValues {
inline constexpr int Mode = 0;     // 0 match-move, 1 stabilise (inverse)
inline constexpr int Edge = 1;     // TransformEdge
inline constexpr int Filter = 2;   // 0 bilinear, 1 bicubic
inline constexpr int Amount = 3;   // share of the tracked motion
inline constexpr int CropZoom = 4; // Edge = Crop
inline constexpr int TranslateX = 5;
inline constexpr int TranslateY = 6;
inline constexpr int Rotation = 7;
inline constexpr int ScaleX = 8;
inline constexpr int ScaleY = 9;
inline constexpr int Shear = 10;
inline constexpr int Count = 11;
} // namespace TransformValues

// composite.merge: the original two values, then the motion of the
// foreground (used while the Motion port is connected).
namespace MergeValues {
inline constexpr int Mode = 0;
inline constexpr int Mix = 1;
inline constexpr int MotionMode = 2; // 0 match-move, 1 stabilise
inline constexpr int Edge = 3;
inline constexpr int Filter = 4;
inline constexpr int CropZoom = 5;
// The foreground's own transform, then the blending options.
inline constexpr int TranslateX = 6;
inline constexpr int TranslateY = 7;
inline constexpr int Rotation = 8;
inline constexpr int ScaleX = 9;
inline constexpr int ScaleY = 10;
inline constexpr int ChannelR = 11; // R, G, B, A: 11..14
inline constexpr int ColorMath = 15;
inline constexpr int TransparentRgb = 16;
inline constexpr int Count = 17;
} // namespace MergeValues

// Outside the picture after a transform (the Transform kernel's edge mode;
// Crop = transparent plus a zoom that hides the edges).
enum class TransformEdge : int { Transparent = 0, Clamp = 1, Mirror = 2, Crop = 3 };
inline constexpr int TransformEdgeCount = 4;

// The analysis region: a rotated rectangle in 0..1 picture coordinates
// (y down), the rectangle mask's convention.
struct TrackRegion {
    float x = 0.5F;
    float y = 0.5F;
    float width = 1.0F;
    float height = 1.0F;
    float rotation = 0.0F; // degrees, in picture pixels
    bool exclude = false;  // analyse outside instead of inside

    // True if the picture pixel centre (px, py) of a w x h picture takes part.
    bool contains(double px, double py, double w, double h) const;
    bool operator==(const TrackRegion& other) const {
        return x == other.x && y == other.y && width == other.width && height == other.height &&
               rotation == other.rotation && exclude == other.exclude;
    }
};

// Everything that changes what the analysis measures (not how the keys are
// written): its hash is part of every sample key.
struct TrackAnalysisSettings {
    MotionModel model = MotionModel::TRS;
    int analysisHeight = 540; // 0 = the source's own height
    int pyramidLevels = 4;
    int gridSpacing = 16;
    int windowRadius = 7;
    float cutSensitivity = 0.5F;

    std::uint64_t hash() const;
};

// How the track becomes keys and markers (no new analysis needed).
struct TrackKeySettings {
    MotionModel model = MotionModel::TRS;
    float minimumConfidence = 0.3F;
    int smoothing = 0;
    bool jitterOnly = false;
    int stabilizeSmoothing = 15;
    float tolerance = 0.0005F;
    bool markers = true;
    std::int64_t referenceFrame = -1;
};

namespace TrackerSettings {
TrackRegion region(const std::vector<float>& values);
TrackAnalysisSettings analysis(const std::vector<float>& values);
TrackKeySettings keys(const std::vector<float>& values);
// The result of a tracker node's values: the animated motion parameters.
MotionParameters motion(const std::vector<float>& values);
// Analysis height of the AnalysisSize choice (0 = full size).
int analysisHeight(int choice);
} // namespace TrackerSettings

// FNV-1a, 64 bit: stable across runs and platforms (cache keys in projects).
class TrackHash final {
public:
    TrackHash& add(const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) {
            value_ ^= bytes[i];
            value_ *= 1099511628211ULL;
        }
        return *this;
    }
    TrackHash& add(std::uint64_t value) { return add(&value, sizeof value); }
    TrackHash& add(std::int64_t value) { return add(&value, sizeof value); }
    TrackHash& add(int value) { return add(static_cast<std::int64_t>(value)); }
    TrackHash& add(float value) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof bits);
        return add(static_cast<std::uint64_t>(bits));
    }
    TrackHash& add(double value) {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &value, sizeof bits);
        return add(bits);
    }
    std::uint64_t value() const noexcept { return value_; }

private:
    std::uint64_t value_ = 14695981039346656037ULL;
};
