#include "CutTool.h"

#include <QIcon>
#include <QPixmap>

void CutTool::setActive(bool active) noexcept {
    active_ = active;
}

bool CutTool::isActive() const noexcept {
    return active_;
}

int CutTool::cut(TimelineModel& timeline, int frame, int trackId) const {
    if (timeline.selectClipAtFrame(frame, trackId) < 0) {
        return -1;
    }
    return timeline.splitSelectedAt(frame);
}

QCursor CutTool::cursor() const {
    const QPixmap pixmap =
        QIcon(QStringLiteral(":/timeline/tools/scissors.svg")).pixmap(24, 24);
    return QCursor(pixmap, 12, 12);
}
