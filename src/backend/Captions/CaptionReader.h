#pragma once

#include "TimedText.h"

#include <QStringList>

#include <atomic>

// Captions out of a file: SubRip and WebVTT, Scenarist (.scc, CEA-608), MacCaption
// (.mcc, CEA-608 / 708), the subtitle stream of a video, or the closed captions in its
// pictures (these are decoded one by one: a job for a worker thread).
namespace CaptionReader {

struct Result {
    TimedTexts texts;
    QString error; // empty: `texts` holds something
};

Result read(const QString& path, const std::atomic<bool>& cancelled);
// For file dialogs.
QStringList fileSuffixes();

} // namespace CaptionReader
