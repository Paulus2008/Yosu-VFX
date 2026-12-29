#pragma once

// Selects a clip the way a user does: a click on its body.

#include "App/Timeline/TimelineWidget.h"
#include "Support/TestCheck.h"

#include <QApplication>
#include <QTest>

namespace fxtest {

inline void clickClip(TimelineWidget& timeline, const TimelineClip& clip) {
    constexpr int RulerHeight = 36;
    constexpr int OriginX = 142; // the headers lie before it
    const int id = clip.id;
    const VisualRowMap& rows = timeline.rowMap();
    const std::vector<TimelineTrack>& tracks = timeline.timeline().tracks();
    int row = 0;
    while (tracks[static_cast<std::size_t>(rows.trackIndexOf(row))].id != clip.trackId) {
        ++row;
    }
    auto* canvas = timeline.findChild<QWidget*>(QStringLiteral("timelineCanvas"));
    require(canvas != nullptr && clip.startFrame == 0, "A clip at the start of the timeline can be clicked.");
    QTest::mouseClick(canvas, Qt::LeftButton, Qt::NoModifier,
                      QPoint(OriginX + 10, RulerHeight + rows.topOf(row) + rows.heightOf(row) / 2));
    QApplication::processEvents();
    const TimelineClip* selected = timeline.timeline().selectedClip();
    require(selected && selected->id == id, "A click selects the clip.");
}

} // namespace fxtest
