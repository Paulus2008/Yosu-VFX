#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <array>

// True peak after ITU-R BS.1770-4, Annex 2: the samples eight times
// oversampled (the standard asks for four at least and leaves the filter
// open), and the four points of the filter printed there, which reads up to a
// tenth of a dB higher and is what many a meter uses. The larger counts. Used by the limiter and the meter, so both mean the same by "dBTP".
// No allocation.
class TruePeakDetector final {
public:
    static constexpr int MaximumFrames = 1024; // per call
    // The value at frame n is the peak around frame n - Delay; it depends on
    // the frames n - Taps + 1 .. n.
    static constexpr int Taps = 48;
    static constexpr int Delay = Taps / 2;

    void reset() noexcept { history_ = {}; }
    // Raises peaks[n] to the true peak of `channel` at each frame. A block
    // that cannot reach `ignoreBelow` between its samples either is not
    // interpolated: its peaks may read low, but stay below that value.
    void process(int channel, const float* samples, int frames, float* peaks,
                 float ignoreBelow = 0.0F) noexcept;

private:
    std::array<std::array<float, Taps - 1>, MaxSpeakers> history_{};
};
