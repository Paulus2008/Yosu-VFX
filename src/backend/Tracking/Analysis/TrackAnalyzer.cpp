#include "TrackAnalyzer.h"

#include "backend/Concurrency/Parallel.h"

#include <algorithm>

namespace {

void addRegion(TrackHash& hash, const TrackRegion& region) {
    hash.add(region.x).add(region.y).add(region.width).add(region.height).add(region.rotation)
        .add(region.exclude ? 1 : 0);
}

TrackRegion regionAt(const TrackJob& job, std::int64_t frame) {
    return job.region ? job.region(frame) : TrackRegion{};
}

} // namespace

std::vector<float> regionWeights(const TrackRegion& region, int width, int height,
                                 const std::vector<float>& mask) {
    std::vector<float> weights(static_cast<std::size_t>(width) * static_cast<std::size_t>(height),
                               0.0F);
    const bool masked = mask.size() == weights.size();
    parallelFor(height, [&](int begin, int end) {
        for (int y = begin; y < end; ++y) {
            for (int x = 0; x < width; ++x) {
                const std::size_t index =
                    static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                    static_cast<std::size_t>(x);
                float weight = region.contains(x + 0.5, y + 0.5, width, height) ? 1.0F : 0.0F;
                if (masked) {
                    weight *= std::clamp(mask[index], 0.0F, 1.0F);
                }
                weights[index] = weight;
            }
        }
    });
    return weights;
}

std::uint64_t trackSampleKey(const TrackJob& job, const TrackFrameSource& source,
                             std::int64_t frame) {
    TrackHash hash;
    hash.add(source.identity())
        .add(job.rate.num)
        .add(job.rate.den)
        .add(job.settings.hash())
        .add(frame)
        .add(source.sourceFrameOf(frame));
    addRegion(hash, regionAt(job, frame));
    hash.add(job.maskKey ? job.maskKey(frame) : std::uint64_t{0});
    if (frame <= job.firstFrame) {
        hash.add(std::int64_t{-1}); // the first frame of the range: no pair
    } else {
        hash.add(source.sourceFrameOf(frame - 1));
        addRegion(hash, regionAt(job, frame - 1));
        hash.add(job.maskKey ? job.maskKey(frame - 1) : std::uint64_t{0});
    }
    return hash.value();
}

TrackRunResult runTrackAnalysis(const TrackJob& job, TrackFrameSource& source,
                                const std::atomic<bool>* cancel,
                                const std::function<void(const TrackProgress&)>& progress,
                                float minimumConfidence) {
    TrackRunResult result;
    MotionTrack& track = result.track;
    track.rate = job.rate;
    track.model = job.settings.model;
    track.source = job.sourceName;
    track.aspect = job.previous.isEmpty() ? track.aspect : job.previous.aspect;
    const std::int64_t first = std::min(job.firstFrame, job.lastFrame);
    const std::int64_t last = std::max(job.firstFrame, job.lastFrame);
    track.referenceFrame = job.referenceFrame < 0 ? first : std::clamp(job.referenceFrame, first, last);

    TrackProgress state;
    state.total = static_cast<int>(last - first + 1);

    // The prepared picture of the last frame (the earlier one of the next pair).
    std::int64_t preparedFrame = first - 2;
    AnalysisFrame prepared;
    bool preparedValid = false;
    const auto prepare = [&](std::int64_t frame, AnalysisFrame* out) -> bool {
        std::optional<LumaImage> luma = source.luma(frame);
        if (!luma || luma->isEmpty()) {
            return false;
        }
        track.aspect = static_cast<double>(luma->width) / static_cast<double>(luma->height);
        std::vector<float> mask = job.mask ? job.mask(frame, luma->width, luma->height)
                                           : std::vector<float>{};
        std::vector<float> weights =
            regionWeights(regionAt(job, frame), luma->width, luma->height, mask);
        *out = AnalysisFrame::prepare(std::move(*luma), std::move(weights),
                                      job.settings.pyramidLevels);
        return true;
    };

    for (std::int64_t frame = first; frame <= last; ++frame) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            result.cancelled = true;
            break;
        }
        const std::uint64_t key = trackSampleKey(job, source, frame);
        const TrackSample* cached = job.previous.at(frame);
        TrackSample sample;
        if (cached && cached->key == key && key != 0) {
            sample = *cached;
            ++result.reused;
            ++state.reused;
        } else {
            sample.frame = frame;
            sample.key = key;
            if (frame == first) {
                sample.flags = TrackFlags::Measured | TrackFlags::First;
                sample.confidence = 1.0F;
            } else if (source.sourceFrameOf(frame) == source.sourceFrameOf(frame - 1)) {
                // The timeline shows the same source frame again: no motion.
                sample.flags = TrackFlags::Measured | TrackFlags::Duplicate;
                sample.confidence = 1.0F;
            } else {
                // The pair needs both pictures; the earlier one is usually
                // still prepared from the previous step.
                AnalysisFrame earlier;
                bool earlierValid = false;
                if (preparedFrame == frame - 1) {
                    earlier = std::move(prepared);
                    earlierValid = preparedValid;
                } else {
                    earlierValid = prepare(frame - 1, &earlier);
                }
                AnalysisFrame later;
                const bool laterValid = prepare(frame, &later);
                if (earlierValid && laterValid) {
                    PairEstimate estimate = estimatePair(earlier, later, job.settings);
                    sample.delta = estimate.delta;
                    sample.confidence = estimate.confidence;
                    sample.flags = estimate.flags;
                    sample.vectors = estimate.vectors;
                    sample.inliers = estimate.inliers;
                    result.preview[frame] = std::move(estimate.preview);
                } else {
                    sample.flags = TrackFlags::Measured | TrackFlags::FitFailed;
                    sample.confidence = 0.0F;
                }
                prepared = std::move(later);
                preparedValid = laterValid;
                preparedFrame = frame;
            }
            ++result.computed;
            ++state.computed;
            result.computedFrames.push_back(frame);
        }
        track.samples.push_back(sample);
        ++state.done;
        if (progress) {
            progress(state);
        }
    }
    if (result.cancelled) {
        // Keep what the cache still knows about the rest (matching keys
        // only), so a resumed run starts where this one stopped.
        for (const TrackSample& old : job.previous.samples) {
            if (old.frame > (track.samples.empty() ? first - 1 : track.lastFrame()) &&
                old.frame >= first && old.frame <= last && old.key == trackSampleKey(job, source, old.frame)) {
                track.samples.push_back(old);
            }
        }
    }
    track.resolve(minimumConfidence);
    return result;
}
