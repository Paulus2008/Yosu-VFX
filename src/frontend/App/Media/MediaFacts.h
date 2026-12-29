#pragma once

#include "MediaIdentity.h"
#include "backend/Geometry/PictureWindow.h"
#include "backend/Time/RationalTime.h"

#include <QString>
#include <QStringList>

#include <cstdint>

// What is known about an imported file, as it was probed. What does not apply
// is empty or 0.
struct MediaFacts {
    PictureShape picture; // the whole of it, as shown
    QString codec;
    QString colour; // empty: the file does not say
    FrameRate rate{0, 1};
    std::int64_t frameCount = 0;
    int channels = 0;
    int sampleRate = 0;
    QStringList layers;    // of an EXR; "" = the beauty
    int missingFrames = 0; // of a sequence
    MediaIdentity identity;
};
