#pragma once

#include "App/Timeline/TimelineModel.h"

#include <QCursor>

class CutTool final {
public:
    void setActive(bool active) noexcept;
    bool isActive() const noexcept;
    int cut(TimelineModel& timeline, int frame, int trackId) const;
    QCursor cursor() const;

private:
    bool active_ = false;
};
