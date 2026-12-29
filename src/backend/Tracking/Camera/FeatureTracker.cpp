#include "FeatureTracker.h"

#include "EpipolarGeometry.h"
#include "backend/Tracking/Estimate/FrameQuality.h"
#include "backend/Concurrency/Parallel.h"
#include "backend/Tracking/Estimate/PyramidalFlow.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>

namespace {

// Adds the lifetime of the scope to `*into` (milliseconds).
class PhaseTimer {
public:
    explicit PhaseTimer(double* into) : into_(into), start_(std::chrono::steady_clock::now()) {}
    ~PhaseTimer() {
        *into_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
    }
    PhaseTimer(const PhaseTimer&) = delete;
    PhaseTimer& operator=(const PhaseTimer&) = delete;

private:
    double* into_;
    std::chrono::steady_clock::time_point start_;
};

// Below this mean luma a frame is too dark to track.
constexpr float DarkLuma = 0.025F;
// Below this mean gradient a frame has no usable detail at all.
constexpr float FlatDetail = 0.0015F;
// A frame whose detail falls below this share of the segment's running
// detail is blurred (motion blur, defocus).
constexpr float BlurRatio = 0.4F;

float cutThreshold(float sensitivity) {
    return 0.6F - 0.45F * std::clamp(sensitivity, 0.0F, 1.0F);
}

// The picture lives only as level 0 of its pyramid (one copy per frame).
struct Picture {
    ImagePyramid pyramid;
    std::vector<float> weights;
    FrameQuality quality;
};

std::optional<Picture> readPicture(const FeatureTrackJob& job, TrackFrameSource& source, std::int64_t frame) {
    std::optional<LumaImage> luma = source.luma(frame);
    if (!luma || luma->isEmpty()) {
        return std::nullopt;
    }
    Picture picture;
    if (job.mask) {
        picture.weights = featureWeights(job.mask(frame, luma->width, luma->height), job.settings.insideMask);
    }
    picture.quality = FrameQuality::measure(*luma, picture.weights);
    picture.pyramid = ImagePyramid(std::move(*luma), job.settings.pyramidLevels);
    return picture;
}

// Normalised cross-correlation of two pictures on a coarse pyramid level
// (no motion compensation: a small camera move keeps it high, a cut to
// other content drops it to about 0, independent of brightness).
float coarseCorrelation(const Picture& a, const Picture& b) {
    const int level = std::min(2, std::min(a.pyramid.levelCount(), b.pyramid.levelCount()) - 1);
    if (level < 0) {
        return 1.0F;
    }
    const LumaImage& x = a.pyramid.level(level);
    const LumaImage& y = b.pyramid.level(level);
    if (x.width != y.width || x.height != y.height || x.isEmpty()) {
        return 0.0F;
    }
    double sa = 0.0, sb = 0.0, saa = 0.0, sbb = 0.0, sab = 0.0;
    const double n = static_cast<double>(x.pixels.size());
    for (std::size_t i = 0; i < x.pixels.size(); ++i) {
        const double va = x.pixels[i];
        const double vb = y.pixels[i];
        sa += va;
        sb += vb;
        saa += va * va;
        sbb += vb * vb;
        sab += va * vb;
    }
    const double covariance = sab / n - (sa / n) * (sb / n);
    const double variance = (saa / n - (sa / n) * (sa / n)) * (sbb / n - (sb / n) * (sb / n));
    return variance > 1e-14 ? static_cast<float>(covariance / std::sqrt(variance)) : 1.0F;
}

// Running state between two frames of a segment.
struct State {
    bool live = false;
    std::optional<Picture> picture;
    std::vector<FeatureObservation> points;
    std::int32_t segment = -1;
    double referenceDetail = 0.0;
    std::int64_t sourceFrame = -1;
};

FlowSettings flowSettings(const FeatureTrackSettings& settings) {
    FlowSettings flow;
    flow.windowRadius = settings.windowRadius;
    flow.maximumRoundTrip = settings.roundTrip;
    flow.iterations = 16;
    return flow;
}

int marginOf(const FeatureTrackSettings& settings) {
    return settings.windowRadius + 2;
}

// Starts a segment at `frame` with fresh corners; false if the picture has
// too few of them (the frame becomes a FewFeatures dropout).
bool startSegment(const FeatureTrackSettings& settings, Picture& picture, std::int32_t segment, std::int32_t* nextId,
                  FeatureFrame* out, CameraTrackTimings* timings) {
    PhaseTimer timer(&timings->detect);
    const auto corners = detectFeatures(picture.pyramid, picture.weights, {}, settings.featureCount,
                                        settings.minimumDistance, marginOf(settings));
    if (static_cast<int>(corners.size()) < settings.minimumTracks) {
        out->flags |= CameraTrackFlags::FewFeatures;
        out->segment = -1;
        return false;
    }
    out->segment = segment;
    out->flags |= CameraTrackFlags::SegmentStart;
    for (const auto& [x, y] : corners) {
        out->points.push_back({(*nextId)++, x, y});
    }
    return true;
}

} // namespace

std::vector<float> featureWeights(const std::vector<float>& mask, bool inside) {
    if (mask.empty()) {
        return {};
    }
    std::vector<float> weights(mask.size());
    for (std::size_t i = 0; i < mask.size(); ++i) {
        const float m = std::clamp(mask[i], 0.0F, 1.0F);
        weights[i] = inside ? m : 1.0F - m;
    }
    return weights;
}

std::vector<std::pair<float, float>> detectFeatures(const ImagePyramid& pyramid, const std::vector<float>& weights,
                                                    const std::vector<FeatureObservation>& existing, int count,
                                                    int minimumDistance, int margin) {
    std::vector<std::pair<float, float>> result;
    if (pyramid.isEmpty() || count <= 0) {
        return result;
    }
    const LumaImage& gx = pyramid.gradientX(0);
    const LumaImage& gy = pyramid.gradientY(0);
    const int w = gx.width;
    const int h = gx.height;
    if (w < 2 * margin + 4 || h < 2 * margin + 4) {
        return result;
    }
    // Integral images of the structure tensor entries: a 5 x 5 box sum per
    // pixel in constant time.
    const auto W = static_cast<std::size_t>(w + 1);
    std::vector<double> sxx(W * static_cast<std::size_t>(h + 1), 0.0);
    std::vector<double> sxy(sxx.size(), 0.0);
    std::vector<double> syy(sxx.size(), 0.0);
    for (int y = 0; y < h; ++y) {
        double rxx = 0.0;
        double rxy = 0.0;
        double ryy = 0.0;
        for (int x = 0; x < w; ++x) {
            const double a = gx.at(x, y);
            const double b = gy.at(x, y);
            rxx += a * a;
            rxy += a * b;
            ryy += b * b;
            const std::size_t i = static_cast<std::size_t>(y + 1) * W + static_cast<std::size_t>(x + 1);
            sxx[i] = sxx[i - W] + rxx;
            sxy[i] = sxy[i - W] + rxy;
            syy[i] = syy[i - W] + ryy;
        }
    }
    constexpr int Box = 2;
    const auto boxSum = [&](const std::vector<double>& s, int x, int y) {
        const std::size_t x0 = static_cast<std::size_t>(x - Box);
        const std::size_t x1 = static_cast<std::size_t>(x + Box + 1);
        const std::size_t y0 = static_cast<std::size_t>(y - Box);
        const std::size_t y1 = static_cast<std::size_t>(y + Box + 1);
        return s[y1 * W + x1] - s[y0 * W + x1] - s[y1 * W + x0] + s[y0 * W + x0];
    };
    std::vector<float> response(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0.0F);
    const int edge = std::max(margin, Box + 1);
    float strongest = 0.0F;
    parallelFor(
        h - 2 * edge,
        [&](int begin, int end) {
            for (int row = begin; row < end; ++row) {
                const int y = row + edge;
                for (int x = edge; x < w - edge; ++x) {
                    const std::size_t index = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                              static_cast<std::size_t>(x);
                    if (!weights.empty() && weights[index] < 0.5F) {
                        continue;
                    }
                    const double a = boxSum(sxx, x, y);
                    const double b = boxSum(sxy, x, y);
                    const double c = boxSum(syy, x, y);
                    const double eigen = 0.5 * ((a + c) - std::sqrt((a - c) * (a - c) + 4.0 * b * b)) / 25.0;
                    response[index] = static_cast<float>(eigen);
                }
            }
        },
        8);
    for (const float value : response) {
        strongest = std::max(strongest, value);
    }
    // Strong enough: 1 % of the best corner and above the flow's floor (a
    // window flatter than that cannot be matched anyway).
    const float floor = std::max(0.01F * strongest, 8e-5F);
    struct Candidate {
        float score;
        int x;
        int y;
    };
    std::vector<Candidate> candidates;
    for (int y = edge; y < h - edge; ++y) {
        for (int x = edge; x < w - edge; ++x) {
            const float v = response[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
            if (v < floor) {
                continue;
            }
            bool peak = true;
            for (int dy = -1; dy <= 1 && peak; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if ((dx || dy) &&
                        response[static_cast<std::size_t>(y + dy) * static_cast<std::size_t>(w) +
                                 static_cast<std::size_t>(x + dx)] > v) {
                        peak = false;
                        break;
                    }
                }
            }
            if (peak) {
                candidates.push_back({v, x, y});
            }
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.score != b.score ? a.score > b.score : (a.y != b.y ? a.y < b.y : a.x < b.x);
    });
    // Occupancy grid with cells of the minimum distance: a candidate only
    // checks the 3 x 3 cells around it.
    const int cell = std::max(1, minimumDistance);
    const int columns = w / cell + 1;
    const int rows = h / cell + 1;
    std::vector<std::vector<std::pair<float, float>>> grid(static_cast<std::size_t>(columns * rows));
    const auto cellOf = [&](float x, float y) {
        const int cx = std::clamp(static_cast<int>(x) / cell, 0, columns - 1);
        const int cy = std::clamp(static_cast<int>(y) / cell, 0, rows - 1);
        return std::pair{cx, cy};
    };
    const float distance2 = static_cast<float>(minimumDistance * minimumDistance);
    const auto freeAt = [&](float x, float y) {
        const auto [cx, cy] = cellOf(x, y);
        for (int gy2 = std::max(0, cy - 1); gy2 <= std::min(rows - 1, cy + 1); ++gy2) {
            for (int gx2 = std::max(0, cx - 1); gx2 <= std::min(columns - 1, cx + 1); ++gx2) {
                for (const auto& [px, py] : grid[static_cast<std::size_t>(gy2 * columns + gx2)]) {
                    if ((px - x) * (px - x) + (py - y) * (py - y) < distance2) {
                        return false;
                    }
                }
            }
        }
        return true;
    };
    const auto occupy = [&](float x, float y) {
        const auto [cx, cy] = cellOf(x, y);
        grid[static_cast<std::size_t>(cy * columns + cx)].emplace_back(x, y);
    };
    for (const FeatureObservation& point : existing) {
        occupy(point.x, point.y);
    }
    for (const Candidate& candidate : candidates) {
        if (static_cast<int>(result.size()) >= count) {
            break;
        }
        const auto x = static_cast<float>(candidate.x);
        const auto y = static_cast<float>(candidate.y);
        if (freeAt(x, y)) {
            occupy(x, y);
            result.emplace_back(x, y);
        }
    }
    return result;
}

std::uint64_t featureFrameKey(std::uint64_t previousKey, const FeatureTrackJob& job, const TrackFrameSource& source,
                              std::int64_t frame) {
    TrackHash hash;
    hash.add(previousKey)
        .add(source.identity())
        .add(job.settings.hash())
        .add(frame)
        .add(source.sourceFrameOf(frame))
        .add(job.maskKey ? job.maskKey(frame) : std::uint64_t{0});
    return hash.value();
}

FeatureTrackResult runFeatureTracking(const FeatureTrackJob& job, TrackFrameSource& source,
                                      const std::atomic<bool>* cancel,
                                      const std::function<void(const TrackProgress&)>& progress) {
    FeatureTrackResult result;
    FeatureTrackCache& cache = result.cache;
    const FeatureTrackSettings& settings = job.settings;
    const int total = static_cast<int>(std::max<std::int64_t>(0, job.lastFrame - job.firstFrame + 1));
    TrackProgress report;
    report.total = total;

    // 1. The valid prefix of the previous cache.
    std::uint64_t key = 0;
    std::int32_t nextId = 0;
    std::int32_t segments = 0;
    std::int64_t frame = job.firstFrame;
    for (; frame <= job.lastFrame; ++frame) {
        const FeatureFrame* cached = job.previous.at(frame);
        const std::uint64_t expected = featureFrameKey(key, job, source, frame);
        if (!cached || cached->key != expected) {
            break;
        }
        cache.frames.push_back(*cached);
        for (const FeatureObservation& point : cached->points) {
            nextId = std::max(nextId, point.id + 1);
        }
        segments = std::max(segments, cached->segment + 1);
        key = expected;
        ++result.reused;
    }
    cache.width = job.previous.width;
    cache.height = job.previous.height;
    report.done = report.reused = result.reused;
    if (progress && result.reused > 0) {
        progress(report);
    }

    const auto read = [&](std::int64_t at) {
        PhaseTimer timer(&result.timings.read);
        return readPicture(job, source, at);
    };

    // 2. The state to continue from (the last reused frame).
    State state;
    if (!cache.frames.empty() && frame <= job.lastFrame) {
        const FeatureFrame& last = cache.frames.back();
        if ((last.flags & CameraTrackFlags::Dropout) == 0 && last.segment >= 0 && !last.points.empty()) {
            state.picture = read(last.frame);
            if (state.picture) {
                state.live = true;
                state.points = last.points;
                state.segment = last.segment;
                state.referenceDetail = state.picture->quality.detail;
                state.sourceFrame = source.sourceFrameOf(last.frame);
            }
        }
    }

    const FlowSettings flow = flowSettings(settings);
    const float threshold = cutThreshold(settings.cutSensitivity);
    for (; frame <= job.lastFrame; ++frame) {
        if (cancel && cancel->load()) {
            result.cancelled = true;
            break;
        }
        FeatureFrame out;
        out.frame = frame;
        out.key = featureFrameKey(key, job, source, frame);
        const std::int64_t sourceFrame = source.sourceFrameOf(frame);
        if (state.live && sourceFrame == state.sourceFrame) {
            // The same source picture shown again: no motion.
            out.segment = state.segment;
            out.points = state.points;
        } else if (std::optional<Picture> picture = read(frame)) {
            if (cache.width == 0) {
                cache.width = picture->pyramid.level(0).width;
                cache.height = picture->pyramid.level(0).height;
            }
            const FrameQuality& quality = picture->quality;
            const bool dark = quality.meanLuma < DarkLuma;
            const bool blurred = quality.detail < FlatDetail ||
                                 (state.live && quality.detail < BlurRatio * state.referenceDetail);
            if (dark || blurred) {
                out.flags |= dark ? CameraTrackFlags::Dark : CameraTrackFlags::Blurred;
                out.segment = -1;
                state = State{};
            } else if (state.live) {
                // Track every point into this frame.
                const Picture& previous = *state.picture;
                std::vector<PointMatch> matches(state.points.size());
                {
                PhaseTimer flowTimer(&result.timings.flow);
                parallelFor(
                    static_cast<int>(state.points.size()),
                    [&](int begin, int end) {
                        std::vector<float> scratch;
                        for (int i = begin; i < end; ++i) {
                            const FeatureObservation& point = state.points[static_cast<std::size_t>(i)];
                            matches[static_cast<std::size_t>(i)] =
                                trackPoint(previous.pyramid, picture->pyramid, point.x, point.y, 0.0F, 0.0F, flow,
                                           scratch);
                        }
                    },
                    8);
                }
                const int margin = marginOf(settings);
                std::vector<FeatureObservation> survivors;
                std::vector<EpipolarGeometry::Match> pairs;
                std::vector<double> motion;
                for (std::size_t i = 0; i < matches.size(); ++i) {
                    const PointMatch& match = matches[i];
                    if (!match.ok || match.x < margin || match.y < margin ||
                        match.x > picture->pyramid.level(0).width - 1 - margin || match.y > picture->pyramid.level(0).height - 1 - margin) {
                        continue;
                    }
                    if (!picture->weights.empty()) {
                        const int ix = std::clamp(static_cast<int>(std::lround(match.x)), 0, picture->pyramid.level(0).width - 1);
                        const int iy = std::clamp(static_cast<int>(std::lround(match.y)), 0, picture->pyramid.level(0).height - 1);
                        if (picture->weights[static_cast<std::size_t>(iy) * static_cast<std::size_t>(picture->pyramid.level(0).width) +
                                             static_cast<std::size_t>(ix)] < 0.5F) {
                            continue; // walked into the excluded area
                        }
                    }
                    // On the grid of the project file: a saved and reloaded
                    // cache continues exactly like an uninterrupted run.
                    survivors.push_back({state.points[i].id, featureGrid(match.x), featureGrid(match.y)});
                    pairs.push_back({state.points[i].x, state.points[i].y, match.x, match.y});
                    motion.push_back(std::hypot(match.x - state.points[i].x, match.y - state.points[i].y));
                }
                // Epipolar check (only with real motion: a still pair fits anything).
                if (pairs.size() >= 16) {
                    std::vector<double> sorted = motion;
                    std::nth_element(sorted.begin(), sorted.begin() + static_cast<long>(sorted.size() / 2), sorted.end());
                    if (sorted[sorted.size() / 2] > 0.5) {
                        const EpipolarGeometry::EpipolarFit fit = [&] {
                            PhaseTimer timer(&result.timings.epipolar);
                            return EpipolarGeometry::fitEpipolar(pairs, 1.0, false, 128);
                        }();
                        if (fit.ok && fit.inlierCount >= static_cast<int>(pairs.size()) / 2) {
                            std::vector<FeatureObservation> kept;
                            for (std::size_t i = 0; i < survivors.size(); ++i) {
                                if (fit.inliers[i]) {
                                    kept.push_back(survivors[i]);
                                }
                            }
                            survivors = std::move(kept);
                        }
                    }
                }
                // A cut: the tracks collapse and the content changed (luma
                // histogram jump, or the pictures no longer correlate).
                const bool collapsed =
                    static_cast<double>(survivors.size()) < 0.5 * static_cast<double>(state.points.size());
                const bool cut = collapsed && [&] {
                    PhaseTimer timer(&result.timings.cut);
                    return histogramDistance(previous.quality, quality) > threshold ||
                           coarseCorrelation(previous, *picture) < 0.2F + 0.4F * settings.cutSensitivity;
                }();
                const bool lost = static_cast<int>(survivors.size()) < settings.minimumTracks;
                if (cut || lost) {
                    // Hard break: nothing carries over.
                    if (cut) {
                        out.flags |= CameraTrackFlags::SceneCut;
                    }
                    state = State{};
                    if (startSegment(settings, *picture, segments, &nextId, &out, &result.timings)) {
                        ++segments;
                        state.live = true;
                    }
                } else {
                    out.segment = state.segment;
                    out.points = std::move(survivors);
                    // Replenish lost tracks.
                    const int missing = settings.featureCount - static_cast<int>(out.points.size());
                    if (missing > settings.featureCount / 10) {
                        PhaseTimer timer(&result.timings.detect);
                        for (const auto& [x, y] : detectFeatures(picture->pyramid, picture->weights, out.points, missing,
                                                                 settings.minimumDistance, margin)) {
                            out.points.push_back({nextId++, x, y});
                        }
                    }
                    state.referenceDetail = 0.8 * state.referenceDetail + 0.2 * quality.detail;
                }
            } else {
                if (startSegment(settings, *picture, segments, &nextId, &out, &result.timings)) {
                    ++segments;
                    state.live = true;
                }
            }
            if (state.live) {
                if (out.flags & CameraTrackFlags::SegmentStart) {
                    state.segment = out.segment;
                    state.referenceDetail = quality.detail;
                }
                state.points = out.points;
                state.picture = std::move(picture);
                state.sourceFrame = sourceFrame;
            }
        } else {
            // Unreadable: a dropout like a black frame.
            out.flags |= CameraTrackFlags::Dark;
            out.segment = -1;
            state = State{};
        }
        key = out.key;
        cache.frames.push_back(std::move(out));
        ++result.computed;
        report.done = result.reused + result.computed;
        report.computed = result.computed;
        if (progress) {
            progress(report);
        }
    }
    cache.nextId = nextId;
    return result;
}
