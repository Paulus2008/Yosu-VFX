#pragma once

#include "MediaMatcher.h"

#include <QImage>
#include <QStringList>

#include <atomic>

// Files as the MediaMatcher and the eye compare them. Reads the disk: for a
// worker (BackgroundTask).
namespace OriginalProbe {

// Nothing if it is no film, sound or picture that can be read.
std::optional<MediaMatcher::Original> read(const QString& path);
// Of all that can be read; `done` counts along.
std::vector<MediaMatcher::Original> read(const QStringList& paths, const std::atomic<bool>& cancelled, std::atomic<int>* done);
// Films, sounds and picture sequences below a folder.
QStringList filesIn(const QString& folder, const std::atomic<bool>& cancelled);

// How much two pictures show the same: 1 the same, about 0 something else.
// Brightness, contrast, size and a crop of the sides do not matter.
double likeness(const QImage& a, const QImage& b);

} // namespace OriginalProbe
