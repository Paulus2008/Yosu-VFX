#pragma once

#include "TimelineModel.h"

#include <QColor>
#include <QIcon>

#include <array>

class QWidget;

// The colours markers and clips can be given; index = their `colour` - 1.
struct TimelinePaint {
    const char* name; // to translate in "QObject"
    QRgb colour;

    QIcon icon() const;
};
const std::array<TimelinePaint, 8>& timelinePaints();

// Colour of a marker on the timeline: the one chosen for it, else by kind.
QColor markerColour(const ClipMarker& marker);

enum class MarkerEdit { Cancelled, Changed, Removed };
// Asks for note, colour and duration of `marker` (Shift+M).
MarkerEdit editMarkerDialog(QWidget* parent, ClipMarker& marker, const FrameRate& rate);
