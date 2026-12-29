#pragma once

#include <QtGlobal>

#include <vector>

// Interleaved stereo at any place of the timeline.
class StereoSource {
public:
    virtual ~StereoSource() = default;
    // False: not (yet) there; `output` is then undefined.
    virtual bool read(qint64 firstSample, int frames, float* output) noexcept = 0;
};

// Plays audio at another speed, forward or backward, with its pitch kept:
// 50 ms grains in a Hann window, half overlapping. A grain may slip by up to
// SearchMs so that it continues the waveform of the one before (WSOLA). At a
// place that stands still the grains loop: scrubbing.
//
// Real-time safe: process() neither allocates nor locks.
class GrainStretcher final {
public:
    static constexpr int GrainMs = 50;
    static constexpr int SearchMs = 8;

    void configure(int sampleRate);
    void reset();
    // Output frames per grain: the length of one process() call.
    int hop() const noexcept { return hop_; }
    // Writes hop() stereo frames; the next grain starts at `timelineSample`.
    // `sounding` false: only the end of the grain before, then silence.
    void process(StereoSource& source, qint64 timelineSample, bool sounding, float* output) noexcept;

private:
    int bestSlip(const float* candidates) const noexcept;

    int hop_ = 0;
    int search_ = 0;
    bool continues_ = false; // expected_ holds the continuation of a grain
    std::vector<float> window_;   // 2 * hop
    std::vector<float> tail_;     // second half of the last grain, windowed
    std::vector<float> expected_; // mono: how the last grain would go on
    std::vector<float> read_;     // stereo: grain, continuation and search range
};
