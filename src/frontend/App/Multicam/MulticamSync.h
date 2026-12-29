#pragma once

#include "backend/Time/RationalTime.h"

#include <QString>
#include <QStringList>

#include <atomic>
#include <optional>
#include <vector>

// Puts recordings of one event on one time. Any thread; Sound reads the files
// (several at once) and takes seconds for hours of material.
namespace MulticamSync {

enum class Method { Timecode, Marker, Sound, Start };

struct Source {
    QString path;
    QString timecode; // of the first frame, empty: none
    FrameRate rate{0, 1};
    bool sound = false;
    std::optional<qint64> markerUs; // from the first frame to its marker (a clap)
    qint64 lengthUs = 0; // 0: unknown
};
struct Result {
    std::vector<qint64> offsetsUs; // of the first frames, against each other
    QStringList unsure; // paths laid at the start because nothing was found
};

// The sources that lie beside all the others: cameras whose clocks were never
// set to one another. One of unknown length touches every one.
QStringList apart(const std::vector<Source>& sources, const std::vector<qint64>& offsetsUs);

// Every source has a timecode.
bool canUseTimecode(const std::vector<Source>& sources);
bool canUseMarkers(const std::vector<Source>& sources); // the same
// `done`: sounds read so far, for a display.
Result offsets(const std::vector<Source>& sources, Method method, const std::atomic<bool>& cancelled, std::atomic<int>* done = nullptr);

} // namespace MulticamSync
