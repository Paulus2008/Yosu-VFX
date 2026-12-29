#pragma once

#include "backend/Effects/Stack/PlateRequest.h"
#include "backend/Tracking/Estimate/GlobalMotionEstimator.h"

#include <QImage>
#include <QString>

#include <cstdint>
#include <functional>
#include <list>
#include <vector>

// The screen behind the actor from the frames around the current one: each
// is laid over the current frame (homography of the camera motion), and
// every pixel takes the cleanest screen colour any of them shows, averaged
// over all that are about as clean. Lives on one thread.
//
// The samples sit on a fixed grid of frames, so neighbouring results share
// them: a new frame reads one or two pictures, not all.
class TemporalPlate final {
public:
    static constexpr int SamplesPerSide = 4;
    static constexpr std::size_t MaximumSamples = 2 * SamplesPerSide + 3; // kept in memory
    static constexpr int MotionHeight = 270; // px of the motion analysis

    // The grid frames within `range` of `frame`, without itself and none
    // before 0.
    static std::vector<std::int64_t> sampleFrames(std::int64_t frame, int range);

    // Working-space picture (RGBA32FPx4) of a frame, null if there is none.
    using Reader = std::function<QImage(std::int64_t frame)>;
    // The plate for `frame` from itself and `frames` (RGBA16FPx4): alpha 1 =
    // screen, 0 = covered in every frame (its colour is then the mean
    // screen). Null if `frame` cannot be read. `stream`: samples of another
    // stream are dropped.
    QImage run(const PlateRequest& request, const QString& stream, std::int64_t frame,
               const std::vector<std::int64_t>& frames, const Reader& read);

    // Samples of the last run that fitted onto the current frame.
    int usedSamples() const noexcept { return used_; }

private:
    struct Sample {
        std::int64_t frame = 0;
        QImage color;         // RGBA16FPx4
        AnalysisFrame motion; // luma; weights: 1 on the screen
    };

    const Sample* sample(const PlateRequest& request, std::int64_t frame, const Reader& read);

    QString stream_;
    std::list<Sample> samples_; // most recently used first
    int used_ = 0;
};
