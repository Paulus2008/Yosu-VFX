#pragma once

#include <QFlags>
#include <QSize>

#include <array>
#include <cstdint>

// How large the pictures of the viewer are decoded and computed. A setting
// (Auto, or one of the sizes) and, handed to the decoders, its answer: exactly
// one of the three sizes. The export never asks; it is always full.
enum class DecodeResolution : std::uint8_t {
    Auto = 1U << 0U,            // as the load allows (AdaptiveResolution)
    ForceFull = 1U << 1U,
    ForceHalf = 1U << 2U,
    ForceQuarter = 1U << 3U,
    HoldFullOnPause = 1U << 4U, // a picture that stands still is complete
};
Q_DECLARE_FLAGS(DecodeResolutionPolicy, DecodeResolution)
Q_DECLARE_OPERATORS_FOR_FLAGS(DecodeResolutionPolicy)

// Edge of the block of pixels one decoded pixel stands for: 1, 2 or 4.
constexpr int decodeScale(DecodeResolutionPolicy policy) noexcept {
    return policy.testFlag(DecodeResolution::ForceQuarter) ? 4
           : policy.testFlag(DecodeResolution::ForceHalf)  ? 2
                                                           : 1;
}
constexpr DecodeResolutionPolicy forcedResolution(int scale) noexcept {
    return scale >= 4   ? DecodeResolution::ForceQuarter
           : scale >= 2 ? DecodeResolution::ForceHalf
                        : DecodeResolution::ForceFull;
}

// What the next frame costs. Plain numbers: filled in anew for every frame.
struct DecodeLoad {
    static constexpr std::int64_t Pixels8K = std::int64_t{8192} * 4320;
    static constexpr std::int64_t Pixels4K = std::int64_t{3840} * 2160;

    std::int64_t pixels = 0; // of all videos decoded for one frame, at full size
    int streams4K = 0;       // of them with 4K or more
    double memory = 0.0;     // MemoryTierManager::hostLoad()
    double frameTime = 0.0;  // FramePace::share(), 0: not known yet
    bool playing = false;
    bool magnified = false;  // zoomed into the picture

    void add(const QSize& picture) noexcept {
        const std::int64_t size = std::int64_t{picture.width()} * picture.height();
        pixels += size;
        streams4K += size >= Pixels4K ? 1 : 0;
    }
    // Share of four 8K streams, or of the memory, whichever is higher.
    double share() const noexcept;
};

// Time between the shown pictures as a share of the time they stand for, over
// the last Frames of them: above 1 the playback does not keep up. The longest
// two are left out: a stop or its echo (start, seek, cut) is no load.
class FramePace final {
public:
    static constexpr int Frames = 12;

    void shown(std::int64_t nowNs, std::int64_t frameNs) noexcept;
    double share() const noexcept; // 0 until Frames were shown
    void reset() noexcept { *this = FramePace(); }

private:
    std::array<std::int64_t, Frames + 1> times_{}; // ring
    std::int64_t frameNs_ = 0;
    std::uint32_t count_ = 0;
};

// Auto: down at once, up only after the load was low for a while, so that the
// frames decoded ahead are not thrown away again and again. One per viewer
// pipeline, asked before every frame request. No locks, no memory.
class AdaptiveResolution final {
public:
    static constexpr int HalfAbove4K = 4;          // streams
    static constexpr double HalfAboveMemory = 0.7;
    static constexpr double HalfAboveFrameTime = 1.15; // 1, and the jitter of a window
    static constexpr double QuarterAbove = 0.85;
    static constexpr double UpBelow = 0.5;
    static constexpr int CalmFrames = 15;
    // A step up that proves too much doubles the frames the next one waits.
    static constexpr int MaximumCalmFrames = 480;

    void setPolicy(DecodeResolutionPolicy policy) noexcept;
    DecodeResolutionPolicy policy() const noexcept { return policy_; }

    // One of the Force flags.
    DecodeResolutionPolicy next(const DecodeLoad& load) noexcept;

private:
    int step(const DecodeLoad& load) noexcept;

    DecodeResolutionPolicy policy_ = DecodeResolution::ForceFull;
    int scale_ = 1; // while Auto
    int calm_ = 0;  // frames
    int needed_ = CalmFrames;
    int sinceUp_ = MaximumCalmFrames;
};
