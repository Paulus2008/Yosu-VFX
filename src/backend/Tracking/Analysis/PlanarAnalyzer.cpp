#include "PlanarAnalyzer.h"

#include "backend/Tracking/Estimate/PlanarEstimator.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <utility>

namespace {

// Pictures read ahead when going backwards.
constexpr std::size_t BlockBytes = std::size_t(256) << 20;
constexpr std::int64_t BlockFrames = 24;

// The pictures in the order they are followed in.
class Pictures final {
public:
    Pictures(TrackFrameSource& source, std::int64_t first) : source_(source), first_(first) {}

    std::optional<LumaImage> forward(std::int64_t frame) { return source_.luma(frame); }
    // Frames one after the other, downwards.
    std::optional<LumaImage> backward(std::int64_t frame, std::size_t bytesPerFrame) {
        if (block_.empty() || frame < from_) {
            const auto fits = static_cast<std::int64_t>(BlockBytes / std::max<std::size_t>(1, bytesPerFrame));
            from_ = std::max(first_, frame + 1 - std::clamp<std::int64_t>(fits, 1, BlockFrames));
            block_.clear();
            for (std::int64_t f = from_; f <= frame; ++f) {
                block_.push_back(source_.luma(f));
            }
        }
        std::optional<LumaImage> picture = std::move(block_.back());
        block_.pop_back();
        return picture;
    }

private:
    TrackFrameSource& source_;
    std::int64_t first_;
    std::int64_t from_ = 0; // frame of block_.front()
    std::vector<std::optional<LumaImage>> block_;
};

// Where a frame that was not followed has its corners: between its followed
// neighbours, held at the ends. The reference frame always is one.
void fillGaps(PlanarRunResult* result, const Corners& reference) {
    std::vector<PlanarFrame>& frames = result->frames;
    for (std::size_t i = 0; i < frames.size(); ++i) {
        if (frames[i].followed) {
            continue;
        }
        std::size_t end = i;
        while (end < frames.size() && !frames[end].followed) {
            ++end;
        }
        for (std::size_t gap = i; gap < end; ++gap) {
            PlanarFrame& frame = frames[gap];
            if (i == 0 || end == frames.size()) {
                const PlanarFrame& held = i == 0 ? frames[end] : frames[i - 1];
                frame.corners = held.corners;
                frame.motion = held.motion;
                continue;
            }
            const float share = static_cast<float>(gap - i + 1) / static_cast<float>(end - i + 1);
            for (std::size_t c = 0; c < frame.corners.size(); ++c) {
                frame.corners[c] = frames[i - 1].corners[c] + (frames[end].corners[c] - frames[i - 1].corners[c]) * share;
            }
            frame.motion = CornerGeometry::homography(reference, frame.corners, result->aspect).value_or(frames[i - 1].motion);
        }
        result->lost += static_cast<int>(end - i);
        i = end;
    }
}

} // namespace

PlanarRunResult runPlanarAnalysis(const PlanarJob& job, TrackFrameSource& source, const std::atomic<bool>* cancel,
                                  const std::function<void(const TrackProgress&)>& progress) {
    PlanarRunResult result;
    const std::int64_t first = std::min(job.firstFrame, job.lastFrame);
    const std::int64_t last = std::max(job.firstFrame, job.lastFrame);
    result.reference = std::clamp(job.reference, first, last);
    TrackProgress state;
    state.total = static_cast<int>(last - first + 1);
    const auto report = [&] {
        ++state.done;
        ++state.computed;
        if (progress) {
            progress(state);
        }
    };
    const auto prepare = [&job](std::int64_t frame, std::optional<LumaImage> luma) -> std::shared_ptr<const PlanarPicture> {
        if (!luma || luma->isEmpty()) {
            return nullptr;
        }
        auto picture = std::make_shared<PlanarPicture>();
        if (job.occluder) {
            picture->visible = job.occluder(frame, luma->width, luma->height);
            for (float& value : picture->visible) {
                value = 1.0F - std::clamp(value, 0.0F, 1.0F);
            }
        }
        LumaFilters::apply(job.settings.filter, &*luma);
        picture->pyramid = ImagePyramid(std::move(*luma), job.settings.pyramidLevels);
        return picture;
    };

    const std::shared_ptr<const PlanarPicture> reference = prepare(result.reference, source.luma(result.reference));
    if (!reference) {
        return result;
    }
    result.aspect = reference->aspect();
    const std::size_t bytes = reference->pyramid.level(0).pixels.size() * sizeof(float);
    const MotionModel model = job.settings.model;
    const PlanarTemplate surface(*reference, job.corners, model);
    PlanarFrame start;
    start.frame = result.reference;
    start.corners = job.corners;
    start.confidence = 1.0F;
    start.followed = true;
    report();

    Pictures pictures(source, first);
    const auto follow = [&](int direction) {
        std::vector<PlanarFrame> frames;
        // The last frame the surface was found in, and the one before.
        std::shared_ptr<const PlanarPicture> good = reference;
        PlanarFrame at = start;
        MotionMatrix speed; // per frame, at `at`
        const std::int64_t end = direction > 0 ? last : first;
        for (std::int64_t frame = result.reference; frame != end;) {
            const std::int64_t before = frame;
            frame += direction;
            if (cancel && cancel->load(std::memory_order_relaxed)) {
                result.cancelled = true;
                break;
            }
            std::optional<LumaImage> luma = direction > 0 ? pictures.forward(frame) : pictures.backward(frame, bytes);
            PlanarFrame next;
            next.frame = frame;
            const PlanarFrame& previous = frames.empty() ? start : frames.back();
            if (source.sourceFrameOf(frame) == source.sourceFrameOf(before)) {
                next = previous; // the same picture again
                next.frame = frame;
                frames.push_back(next);
                report();
                continue;
            }
            const std::shared_ptr<const PlanarPicture> picture = prepare(frame, std::move(luma));
            if (picture && picture->pyramid.level(0).pixels.size() * sizeof(float) == bytes) {
                const std::int64_t gap = std::abs(frame - at.frame);
                MotionMatrix guess;
                for (std::int64_t i = 0; i < std::min<std::int64_t>(gap, 8); ++i) {
                    guess = speed * guess;
                }
                const auto accept = [&](const std::optional<PlanarMatch>& match, const MotionMatrix& onto) {
                    if (!match || match->confidence < job.settings.minimumConfidence || match->confidence <= next.confidence) {
                        return false;
                    }
                    const MotionMatrix motion = (match->motion * onto).normalized();
                    const std::optional<Corners> corners = CornerGeometry::moved(job.corners, motion, result.aspect);
                    if (!corners) {
                        return false;
                    }
                    next.motion = motion;
                    next.corners = *corners;
                    next.confidence = match->confidence;
                    next.followed = true;
                    return true;
                };
                const std::optional<MotionMatrix> flow = planarFlow(*good, at.corners, *picture, model, guess);
                const MotionMatrix delta = flow.value_or(guess);
                bool found = false;
                if (job.settings.againstReference) {
                    found = accept(surface.align(*picture, (delta * at.motion).normalized()), MotionMatrix{});
                    if (!found) {
                        // Lost it on the way: look for the reference itself.
                        if (const auto direct = planarFlow(*reference, job.corners, *picture, model, (guess * at.motion).normalized())) {
                            found = accept(surface.align(*picture, *direct), MotionMatrix{});
                        }
                    }
                }
                if (!found) {
                    accept(PlanarTemplate(*good, at.corners, model).align(*picture, delta), at.motion);
                }
            }
            if (next.followed) {
                if (const std::optional<MotionMatrix> back = at.motion.inverse(); back && std::abs(frame - at.frame) == 1) {
                    speed = (next.motion * *back).normalized();
                } else {
                    speed = {};
                }
                at = next;
                good = picture;
            }
            frames.push_back(next);
            report();
        }
        return frames;
    };
    std::vector<PlanarFrame> forward = follow(1);
    std::vector<PlanarFrame> backward = result.cancelled ? std::vector<PlanarFrame>() : follow(-1);
    result.frames.reserve(backward.size() + 1 + forward.size());
    result.frames.assign(backward.rbegin(), backward.rend());
    result.frames.push_back(start);
    result.frames.insert(result.frames.end(), forward.begin(), forward.end());
    fillGaps(&result, job.corners);
    return result;
}
