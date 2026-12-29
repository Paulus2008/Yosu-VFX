#pragma once

#include "Film.h"
#include "backend/Tracking/Analysis/TrackAnalyzer.h"
#include "backend/Tracking/Camera/CameraGeometry.h"
#include "backend/Tracking/Model/Corners.h"

#include <functional>
#include <memory>

// Pictures computed from what is in front of a camera, so that what a job makes of them
// can be compared with what is true.
namespace production {

// Smooth noise in space, 0 .. 1, and `colour` with three sizes of it.
double noise(const CameraGeometry::V3& p, double size, std::uint32_t seed);
CameraGeometry::V3 textured(const CameraGeometry::V3& p, const CameraGeometry::V3& colour, double size, std::uint32_t seed);

// The colour at a place in pixels; the mean of `each` x `each` places of a pixel.
using Seen = std::function<CameraGeometry::V3(double x, double y)>;
QImage sampled(const QSize& size, int each, const Seen& seen);      // display values
QImage sampledLight(const QSize& size, int each, const Seen& seen); // linear light: how a sensor and a composite mix it

double toLight(double display); // sRGB
double toDisplay(double light);

// The pictures a tracker of `film` reads, as its panel opens them.
std::unique_ptr<TrackFrameSource> trackedPictures(Film& film, const EffectStack& stack, int node, const TimelineClip& clip, int analysisHeight = 0);
TimelineClip clipOf(const Film& film, const QString& source, int length);
// The Planar Tracker of `stack` on `surface` (its first frame), run and written as its panel does.
void trackPlane(Film& film, EffectStack* stack, const QString& source, int length);
int planarTracker(GraphWriter& w, const Corners& surface);

} // namespace production
