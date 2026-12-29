#include "Footage.h"

#include "App/Tracking/PlanarTrackingController.h"
#include "App/Tracking/TrackerResults.h"
#include "backend/Concurrency/Parallel.h"
#include "backend/Tracking/Keys/PlanarKeyWriter.h"

#include <algorithm>
#include <cmath>

namespace production {

using CameraGeometry::V3;

namespace {

double hashed(int x, int y, int z, std::uint32_t seed) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393U + static_cast<std::uint32_t>(y) * 668265263U + static_cast<std::uint32_t>(z) * 1274126177U + seed * 2246822519U;
    h = (h ^ (h >> 13)) * 1274126177U;
    return static_cast<double>((h ^ (h >> 16)) & 0xFFFFFFU) / 16777215.0;
}

QImage meanOf(const QSize& size, int each, const Seen& seen, bool light) {
    QImage image(size, QImage::Format_RGB32);
    uchar* bits = image.bits();
    const auto stride = image.bytesPerLine();
    parallelFor(size.height(), [&](int from, int to) {
        for (int y = from; y < to; ++y) {
            auto* row = reinterpret_cast<QRgb*>(bits + y * stride);
            for (int x = 0; x < size.width(); ++x) {
                V3 sum;
                for (int s = 0; s < each * each; ++s) {
                    sum = sum + seen(x + (s % each + 0.5) / each, y + (s / each + 0.5) / each);
                }
                const auto byte = [&](double v) {
                    const double mean = std::clamp(v / (each * each), 0.0, 1.0);
                    return static_cast<int>(std::lround((light ? toDisplay(mean) : mean) * 255.0));
                };
                row[x] = qRgb(byte(sum.x), byte(sum.y), byte(sum.z));
            }
        }
    }, 8);
    return image;
}

} // namespace

double noise(const V3& p, double size, std::uint32_t seed) {
    const V3 q = p * (1.0 / size);
    const double cell[3] = {std::floor(q.x), std::floor(q.y), std::floor(q.z)};
    const auto ease = [](double t) { return t * t * (3.0 - 2.0 * t); };
    const double at[3] = {ease(q.x - cell[0]), ease(q.y - cell[1]), ease(q.z - cell[2])};
    double sum = 0.0;
    for (int i = 0; i < 8; ++i) {
        const int o[3] = {i & 1, (i >> 1) & 1, i >> 2};
        double weight = 1.0;
        for (int axis = 0; axis < 3; ++axis) {
            weight *= o[axis] ? at[axis] : 1.0 - at[axis];
        }
        sum += weight * hashed(static_cast<int>(cell[0]) + o[0], static_cast<int>(cell[1]) + o[1], static_cast<int>(cell[2]) + o[2], seed);
    }
    return sum;
}

V3 textured(const V3& p, const V3& colour, double size, std::uint32_t seed) {
    return colour * (0.25 + 0.45 * noise(p, size, seed) + 0.3 * noise(p, 0.45 * size, seed + 1) + 0.2 * noise(p, 0.2 * size, seed + 2));
}

QImage sampled(const QSize& size, int each, const Seen& seen) { return meanOf(size, each, seen, false); }
QImage sampledLight(const QSize& size, int each, const Seen& seen) { return meanOf(size, each, seen, true); }

double toLight(double display) { return display <= 0.04045 ? display / 12.92 : std::pow((display + 0.055) / 1.055, 2.4); }
double toDisplay(double light) { return light <= 0.0031308 ? 12.92 * light : 1.055 * std::pow(light, 1.0 / 2.4) - 0.055; }

TimelineClip clipOf(const Film& film, const QString& source, int length) {
    TimelineClip clip;
    clip.sourcePath = source.toStdString();
    clip.durationFrames = length;
    clip.sourceRate = film.rate();
    clip.sourceFrameCount = length;
    return clip;
}

std::unique_ptr<TrackFrameSource> trackedPictures(Film& film, const EffectStack& stack, int node, const TimelineClip& clip, int analysisHeight) {
    LumaFrameReader::Options options;
    QString error;
    require(TrackerResults::footageReader(stack, node, clip, film.rate(), FrameRateConversion::Nearest, film.request().mediaTimebases, &options, &error), error);
    options.analysisHeight = analysisHeight > 0 ? analysisHeight : options.analysisHeight;
    std::unique_ptr<TrackFrameSource> pictures = TrackerResults::openFootage(options, &error);
    require(pictures != nullptr, error);
    return pictures;
}

void trackPlane(Film& film, EffectStack* stack, const QString& source, int length) {
    const int node = nodeOf(*stack, "transform.planartracker");
    const TimelineClip clip = clipOf(film, source, length);
    const std::optional<PlanarJob> job = PlanarTrackingController::jobOf(*stack, node, clip, 0, {});
    require(job.has_value(), "a job for the planar tracker");
    const std::unique_ptr<TrackFrameSource> pictures = trackedPictures(film, *stack, node, clip, job->settings.analysisHeight);
    const PlanarRunResult result = runPlanarAnalysis(*job, *pictures, nullptr, {});
    require(static_cast<int>(result.frames.size()) == length && result.lost == 0, QStringLiteral("the surface is followed: %1 frames, %2 lost").arg(result.frames.size()).arg(result.lost));
    EffectInstance tracked = stack->instances()[static_cast<std::size_t>(stack->indexOfNode(node))];
    PlanarKeyWriter::write(&tracked, result);
    require(stack->setNodeData(stack->indexOfNode(node), std::move(tracked.values), std::move(tracked.animation), tracked.track), "its keys are written");
}

int planarTracker(GraphWriter& w, const Corners& surface) {
    static constexpr const char* Names[8] = {"corner0X", "corner0Y", "corner1X", "corner1Y", "corner2X", "corner2Y", "corner3X", "corner3Y"};
    const int tracker = w.after(TemplateParts::Picture, "transform.planartracker");
    for (std::size_t i = 0; i < 8; ++i) {
        w.set(tracker, Names[i], surface[i]);
    }
    return tracker;
}

} // namespace production
