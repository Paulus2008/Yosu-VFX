#include "TrackKeyWriter.h"

#include <QCoreApplication>

#include <algorithm>
#include <cmath>

namespace {

constexpr double Pi = 3.14159265358979323846;
constexpr int Channels = MotionParameters::Count + 1;
constexpr int ConfidenceChannel = MotionParameters::Count;

// Gaussian filter of `values` within [begin, end) (one shot), sigma =
// radius / 2. Beyond the shot's ends the curve is continued point-symmetric
// to its end value (2 v[end] - v[mirror]): a straight path (a steady pan or
// zoom) passes unchanged, also at the ends, where a truncated or clamped
// window would bend it.
void smoothRange(std::vector<double>& values, std::size_t begin, std::size_t end, int radius) {
    if (radius <= 0 || end - begin < 3) {
        return;
    }
    const double sigma = std::max(0.5, radius / 2.0);
    std::vector<double> weights(static_cast<std::size_t>(radius) + 1);
    for (int k = 0; k <= radius; ++k) {
        weights[static_cast<std::size_t>(k)] = std::exp(-0.5 * (k / sigma) * (k / sigma));
    }
    std::vector<double> result(values.begin() + static_cast<std::ptrdiff_t>(begin),
                               values.begin() + static_cast<std::ptrdiff_t>(end));
    const auto n = static_cast<std::ptrdiff_t>(end - begin);
    for (std::ptrdiff_t i = 0; i < n; ++i) {
        double sum = 0.0;
        double weight = 0.0;
        const auto at = [&](std::ptrdiff_t j) {
            return values[begin + static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(j, 0, n - 1))];
        };
        for (int k = -radius; k <= radius; ++k) {
            const std::ptrdiff_t j = i + k;
            double value = 0.0;
            if (j < 0) {
                value = 2.0 * at(0) - at(-j);
            } else if (j >= n) {
                value = 2.0 * at(n - 1) - at(2 * (n - 1) - j);
            } else {
                value = at(j);
            }
            const double w = weights[static_cast<std::size_t>(std::abs(k))];
            sum += w * value;
            weight += w;
        }
        result[static_cast<std::size_t>(i)] = sum / weight;
    }
    std::copy(result.begin(), result.end(), values.begin() + static_cast<std::ptrdiff_t>(begin));
}

// Shots: [start, next start) split at every scene cut.
std::vector<std::size_t> shotStarts(const MotionTrack& track) {
    std::vector<std::size_t> starts{0};
    for (std::size_t i = 1; i < track.samples.size(); ++i) {
        if (track.samples[i].has(TrackFlags::SceneCut)) {
            starts.push_back(i);
        }
    }
    starts.push_back(track.samples.size());
    return starts;
}

void smooth(std::array<std::vector<double>, Channels>& channels,
            const std::vector<std::size_t>& starts, int radius, int count) {
    for (int c = 0; c < count; ++c) {
        for (std::size_t s = 0; s + 1 < starts.size(); ++s) {
            smoothRange(channels[static_cast<std::size_t>(c)], starts[s], starts[s + 1], radius);
        }
    }
}

MotionParameters parametersAt(const std::array<std::vector<double>, Channels>& channels,
                              std::size_t i) {
    MotionParameters p;
    for (int c = 0; c < MotionParameters::Count; ++c) {
        p.set(c, channels[static_cast<std::size_t>(c)][i]);
    }
    return p;
}

// Tolerance of a channel from the positional one (picture heights): what
// moves a point half a picture height from the centre by `tolerance`.
double channelTolerance(int channel, double tolerance) {
    switch (channel) {
    case 0:
    case 1: return tolerance;
    case 2: return tolerance / 0.5 * 180.0 / Pi; // degrees
    case ConfidenceChannel: return 0.05;
    default: return tolerance * 2.0; // scale, shear, perspective
    }
}

} // namespace

namespace TrackKeyWriter {

TrackCurves curves(const MotionTrack& track, const TrackKeySettings& settings) {
    TrackCurves result;
    const std::size_t n = track.samples.size();
    if (n == 0) {
        return result;
    }
    for (auto& channel : result.channels) {
        channel.resize(n);
    }
    result.frames.resize(n);
    double previousRotation = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const TrackSample& sample = track.samples[i];
        result.frames[i] = sample.frame;
        MotionParameters p = MotionParameters::fromMatrix(sample.absolute).restricted(settings.model);
        if (i > 0) {
            // Continuous rotation: no 360-degree jumps between keys.
            while (p.rotation - previousRotation > 180.0) {
                p.rotation -= 360.0;
            }
            while (p.rotation - previousRotation < -180.0) {
                p.rotation += 360.0;
            }
        }
        previousRotation = p.rotation;
        for (int c = 0; c < MotionParameters::Count; ++c) {
            result.channels[static_cast<std::size_t>(c)][i] = p.at(c);
        }
        result.channels[ConfidenceChannel][i] =
            sample.has(TrackFlags::First) ? 1.0 : static_cast<double>(sample.confidence);
    }
    const std::vector<std::size_t> starts = shotStarts(track);
    smooth(result.channels, starts, settings.smoothing, MotionParameters::Count);
    result.output.resize(n);
    if (settings.jitterOnly) {
        // Keep the smoothed camera path, put out only the shake around it:
        // J = H * S^-1 (a stabilising Transform then follows S).
        auto path = result.channels;
        smooth(path, starts, settings.stabilizeSmoothing, MotionParameters::Count);
        for (std::size_t i = 0; i < n; ++i) {
            const MotionMatrix h = parametersAt(result.channels, i).matrix();
            const std::optional<MotionMatrix> inverse = parametersAt(path, i).matrix().inverse();
            const MotionMatrix jitter = (h * (inverse ? *inverse : MotionMatrix::identity())).normalized();
            const MotionParameters p = MotionParameters::fromMatrix(jitter).restricted(settings.model);
            for (int c = 0; c < MotionParameters::Count; ++c) {
                result.channels[static_cast<std::size_t>(c)][i] = p.at(c);
            }
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        result.output[i] = parametersAt(result.channels, i).matrix();
    }
    return result;
}

std::vector<std::size_t> reduce(const std::vector<std::int64_t>& frames,
                                const std::vector<double>& values, double tolerance) {
    const std::size_t n = std::min(frames.size(), values.size());
    if (n == 0) {
        return {};
    }
    if (n == 1) {
        return {0};
    }
    std::vector<char> keep(n, 0);
    keep.front() = 1;
    keep.back() = 1;
    std::vector<std::pair<std::size_t, std::size_t>> pending{{0, n - 1}};
    while (!pending.empty()) {
        const auto [a, b] = pending.back();
        pending.pop_back();
        if (b <= a + 1) {
            continue;
        }
        const double fa = static_cast<double>(frames[a]);
        const double span = static_cast<double>(frames[b]) - fa;
        double worst = -1.0;
        std::size_t worstIndex = a;
        for (std::size_t i = a + 1; i < b; ++i) {
            const double t = span > 0.0 ? (static_cast<double>(frames[i]) - fa) / span : 0.0;
            const double line = values[a] + (values[b] - values[a]) * t;
            const double error = std::abs(values[i] - line);
            if (error > worst) {
                worst = error;
                worstIndex = i;
            }
        }
        if (worst > tolerance) {
            keep[worstIndex] = 1;
            pending.emplace_back(a, worstIndex);
            pending.emplace_back(worstIndex, b);
        }
    }
    std::vector<std::size_t> kept;
    for (std::size_t i = 0; i < n; ++i) {
        if (keep[i]) {
            kept.push_back(i);
        }
    }
    return kept;
}

int writeKeys(EffectInstance* tracker, const TrackCurves& curves, const TrackKeySettings& settings) {
    if (!tracker || curves.size() == 0) {
        return 0;
    }
    if (tracker->values.size() < static_cast<std::size_t>(TrackerValues::Count)) {
        tracker->values.resize(static_cast<std::size_t>(TrackerValues::Count), 0.0F);
    }
    int written = 0;
    for (int c = 0; c < Channels; ++c) {
        const int valueIndex = TrackerValues::FirstMotion + c;
        tracker->animation.clear(valueIndex);
        const std::vector<double>& values = curves.channels[static_cast<std::size_t>(c)];
        const double tolerance = channelTolerance(c, settings.tolerance);
        const auto [low, high] = std::minmax_element(values.begin(), values.end());
        if (*high - *low <= tolerance) {
            // Does not move (within the tolerance): a static value.
            double sum = 0.0;
            for (const double value : values) {
                sum += value;
            }
            tracker->values[static_cast<std::size_t>(valueIndex)] =
                static_cast<float>(sum / static_cast<double>(values.size()));
            continue;
        }
        for (const std::size_t index : reduce(curves.frames, values, tolerance)) {
            tracker->animation.setKey(valueIndex, curves.frames[index],
                                      static_cast<float>(values[index]));
            ++written;
        }
    }
    return written;
}

std::vector<TrackMarker> markers(const MotionTrack& track) {
    std::vector<TrackMarker> result;
    const auto tr = [](const char* text) { return QCoreApplication::translate("Tracking", text); };
    std::size_t i = 0;
    const std::size_t n = track.samples.size();
    while (i < n) {
        const TrackSample& sample = track.samples[i];
        if (sample.has(TrackFlags::SceneCut)) {
            result.push_back({sample.frame, 1, TrackMarker::Kind::SceneCut, tr("Scene cut")});
            ++i;
            continue;
        }
        if (sample.has(TrackFlags::LowConfidence)) {
            std::size_t end = i + 1;
            while (end < n && track.samples[end].has(TrackFlags::LowConfidence) &&
                   !track.samples[end].has(TrackFlags::SceneCut)) {
                ++end;
            }
            const auto frames = static_cast<std::int64_t>(end - i);
            QString reason;
            if (sample.has(TrackFlags::Dark)) {
                reason = tr("too dark");
            } else if (sample.has(TrackFlags::Blurred)) {
                reason = tr("motion blur or no detail");
            } else if (sample.has(TrackFlags::FewVectors) || sample.has(TrackFlags::FitFailed)) {
                reason = tr("too few usable vectors");
            } else {
                reason = tr("inconsistent motion");
            }
            result.push_back({sample.frame, frames, TrackMarker::Kind::LowConfidence,
                              tr("Low tracking confidence (%1 frames, %2): motion interpolated")
                                  .arg(frames)
                                  .arg(reason)});
            i = end;
            continue;
        }
        ++i;
    }
    return result;
}

double requiredCropZoom(const TrackCurves& curves, double aspect, bool stabilize) {
    const double halfWidth = 0.5 * aspect;
    const double corners[4][2] = {
        {-halfWidth, -0.5}, {halfWidth, -0.5}, {halfWidth, 0.5}, {-halfWidth, 0.5}};
    const auto covered = [&](const MotionMatrix& sampling, double zoom) {
        // Output corner c samples the input at sampling(c / zoom).
        for (const auto& corner : corners) {
            const auto mapped = sampling.map(corner[0] / zoom, corner[1] / zoom);
            if (!mapped || std::abs(mapped->first) > halfWidth + 1e-9 ||
                std::abs(mapped->second) > 0.5 + 1e-9) {
                return false;
            }
        }
        return true;
    };
    double zoom = 1.0;
    for (const MotionMatrix& output : curves.output) {
        // The Transform moves the picture by F (stabilise: F = output^-1),
        // so it samples the input at F^-1.
        std::optional<MotionMatrix> sampling = stabilize ? std::optional<MotionMatrix>(output)
                                                         : output.inverse();
        if (!sampling) {
            continue;
        }
        if (covered(*sampling, zoom)) {
            continue;
        }
        double low = zoom;
        double high = 4.0;
        if (!covered(*sampling, high)) {
            zoom = high;
            continue;
        }
        for (int step = 0; step < 40; ++step) {
            const double middle = 0.5 * (low + high);
            (covered(*sampling, middle) ? high : low) = middle;
        }
        zoom = high;
    }
    return zoom;
}

} // namespace TrackKeyWriter
