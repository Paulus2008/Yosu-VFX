#include "MotionTrack.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>

namespace {

// The delta parameters between two trusted neighbours, linearly in their
// parameter space (rotation and scale interpolate well there).
MotionMatrix interpolated(const MotionMatrix& before, const MotionMatrix& after, double t) {
    const MotionParameters a = MotionParameters::fromMatrix(before);
    const MotionParameters b = MotionParameters::fromMatrix(after);
    MotionParameters p;
    for (int i = 0; i < MotionParameters::Count; ++i) {
        p.set(i, a.at(i) + (b.at(i) - a.at(i)) * t);
    }
    return p.matrix();
}

bool trusted(const TrackSample& sample, float minimumConfidence) {
    return sample.has(TrackFlags::Measured) && !sample.has(TrackFlags::SceneCut) &&
           (sample.confidence >= minimumConfidence || sample.has(TrackFlags::Duplicate)) &&
           sample.delta.isFinite();
}

} // namespace

const TrackSample* MotionTrack::at(std::int64_t frame) const {
    if (samples.empty() || frame < firstFrame() || frame > lastFrame()) {
        return nullptr;
    }
    const auto index = static_cast<std::size_t>(frame - firstFrame());
    if (index < samples.size() && samples[index].frame == frame) {
        return &samples[index];
    }
    const auto found = std::lower_bound(
        samples.begin(), samples.end(), frame,
        [](const TrackSample& sample, std::int64_t value) { return sample.frame < value; });
    return found != samples.end() && found->frame == frame ? &*found : nullptr;
}

TrackSample* MotionTrack::at(std::int64_t frame) {
    return const_cast<TrackSample*>(static_cast<const MotionTrack*>(this)->at(frame));
}

void MotionTrack::resolve(float minimumConfidence) {
    const std::size_t count = samples.size();
    if (count == 0) {
        return;
    }
    for (TrackSample& sample : samples) {
        sample.flags &= ~TrackFlags::Resolved;
    }
    // 1. The applied delta of every pair.
    std::vector<std::size_t> good;
    for (std::size_t i = 0; i < count; ++i) {
        TrackSample& sample = samples[i];
        if (sample.has(TrackFlags::First)) {
            sample.applied = MotionMatrix::identity();
            continue;
        }
        if (trusted(sample, minimumConfidence)) {
            sample.applied = sample.delta.normalized();
            good.push_back(i);
            continue;
        }
        if (!sample.has(TrackFlags::SceneCut)) {
            sample.flags |= TrackFlags::LowConfidence;
        }
        sample.flags |= TrackFlags::Interpolated;
        sample.applied = MotionMatrix::identity();
    }
    for (std::size_t i = 0; i < count; ++i) {
        TrackSample& sample = samples[i];
        if (!sample.has(TrackFlags::Interpolated) || sample.has(TrackFlags::SceneCut)) {
            continue; // trusted, or a cut: it holds
        }
        // Trusted neighbours within the same shot (cuts end the search).
        std::optional<std::size_t> before;
        std::optional<std::size_t> after;
        for (std::size_t j = i; j-- > 0;) {
            if (j + 1 < i && samples[j + 1].has(TrackFlags::SceneCut)) {
                break; // a cut lies between j and i
            }
            if (samples[j].has(TrackFlags::First)) {
                break; // no measured pair before this one
            }
            if (!samples[j].has(TrackFlags::Interpolated)) {
                before = j;
                break;
            }
        }
        for (std::size_t j = i + 1; j < count; ++j) {
            if (samples[j].has(TrackFlags::SceneCut)) {
                break;
            }
            if (!samples[j].has(TrackFlags::Interpolated)) {
                after = j;
                break;
            }
        }
        if (before && after) {
            const double t = static_cast<double>(i - *before) / static_cast<double>(*after - *before);
            sample.applied = interpolated(samples[*before].applied, samples[*after].applied, t);
        } else if (before) {
            sample.applied = samples[*before].applied; // keep the last velocity
        } else if (after) {
            sample.applied = samples[*after].applied;
        }
        // No neighbour at all: identity (hold).
    }
    // 2. Accumulate from the reference frame.
    const std::int64_t reference = std::clamp(referenceFrame, firstFrame(), lastFrame());
    const auto referenceIndex = static_cast<std::size_t>(
        std::distance(samples.begin(),
                      std::lower_bound(samples.begin(), samples.end(), reference,
                                       [](const TrackSample& sample, std::int64_t value) {
                                           return sample.frame < value;
                                       })));
    const std::size_t r = std::min(referenceIndex, count - 1);
    samples[r].absolute = MotionMatrix::identity();
    for (std::size_t i = r + 1; i < count; ++i) {
        samples[i].absolute = (samples[i].applied * samples[i - 1].absolute).normalized();
    }
    for (std::size_t i = r; i-- > 0;) {
        // absolute(i + 1) = applied(i + 1) * absolute(i)
        const std::optional<MotionMatrix> inverse = samples[i + 1].applied.inverse();
        samples[i].absolute =
            ((inverse ? *inverse : MotionMatrix::identity()) * samples[i + 1].absolute).normalized();
    }
}

MotionMatrix MotionTrack::absoluteAt(std::int64_t frame) const {
    if (samples.empty()) {
        return MotionMatrix::identity();
    }
    if (const TrackSample* sample = at(std::clamp(frame, firstFrame(), lastFrame()))) {
        return sample->absolute;
    }
    return MotionMatrix::identity();
}

void MotionTrack::rescale(const FrameRate& from, const FrameRate& to) {
    if (!from.isValid() || !to.isValid() || from == to) {
        return;
    }
    std::vector<TrackSample> moved;
    for (TrackSample sample : samples) {
        sample.frame = from.rescaleFrames(sample.frame, to);
        sample.key = 0; // measured on the old frame grid: analyse again
        if (!moved.empty() && moved.back().frame == sample.frame) {
            moved.back() = sample;
        } else {
            moved.push_back(sample);
        }
    }
    samples = std::move(moved);
    referenceFrame = from.rescaleFrames(referenceFrame, to);
    rate = to;
}

QJsonObject MotionTrack::toJson() const {
    QJsonArray array;
    for (const TrackSample& sample : samples) {
        const MotionMatrix delta = sample.delta.normalized();
        QJsonArray entry{static_cast<double>(sample.frame), static_cast<double>(sample.confidence),
                         static_cast<double>(sample.flags & ~TrackFlags::Resolved),
                         QString::number(sample.key, 16)};
        for (std::size_t i = 0; i < 8; ++i) {
            entry.append(delta.m[i]);
        }
        array.append(entry);
    }
    return QJsonObject{{QStringLiteral("version"), 1},
                       {QStringLiteral("rate"), QString::fromStdString(rate.id())},
                       {QStringLiteral("model"), static_cast<int>(model)},
                       {QStringLiteral("reference"), static_cast<double>(referenceFrame)},
                       {QStringLiteral("aspect"), aspect},
                       {QStringLiteral("source"), source},
                       {QStringLiteral("samples"), array}};
}

MotionTrack MotionTrack::fromJson(const QJsonObject& object) {
    MotionTrack track;
    track.rate = FrameRate::fromId(object.value(QStringLiteral("rate")).toString().toStdString(),
                                   FrameRate{24, 1});
    track.model = motionModelFromIndex(object.value(QStringLiteral("model")).toInt(1));
    track.referenceFrame =
        static_cast<std::int64_t>(object.value(QStringLiteral("reference")).toDouble(0.0));
    track.source = object.value(QStringLiteral("source")).toString();
    track.aspect = object.value(QStringLiteral("aspect")).toDouble(16.0 / 9.0);
    if (!(track.aspect > 0.01 && track.aspect < 100.0)) {
        track.aspect = 16.0 / 9.0;
    }
    for (const QJsonValue& value : object.value(QStringLiteral("samples")).toArray()) {
        const QJsonArray entry = value.toArray();
        if (entry.size() < 12) {
            continue;
        }
        TrackSample sample;
        sample.frame = static_cast<std::int64_t>(entry[0].toDouble());
        sample.confidence = static_cast<float>(entry[1].toDouble());
        sample.flags = static_cast<std::uint32_t>(entry[2].toDouble()) & ~TrackFlags::Resolved;
        sample.key = entry[3].toString().toULongLong(nullptr, 16);
        for (int i = 0; i < 8; ++i) {
            sample.delta.m[static_cast<std::size_t>(i)] = entry[4 + i].toDouble();
        }
        sample.delta.m[8] = 1.0;
        if (!track.samples.empty() && sample.frame <= track.samples.back().frame) {
            continue; // unsorted or duplicate entries of a damaged file
        }
        track.samples.push_back(sample);
    }
    return track;
}
