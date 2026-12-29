#pragma once

// Internal to TimelineModel, whose functions are in several files.

#include "TimelineModel.h"

// Every frame of the clip in another timebase; edges that met still meet.
void rescaleClip(TimelineClip& clip, const FrameRate& from, const FrameRate& to);

class TimelineModel::Edit final {
public:
    explicit Edit(TimelineModel& model) noexcept : model_(model) {
        ++model_.openEdits_;
        model_.lanesOutdated_ = true;
    }
    ~Edit() {
        --model_.openEdits_;
        model_.lanesOutdated_ = true;
    }
    Edit(const Edit&) = delete;
    Edit& operator=(const Edit&) = delete;

private:
    TimelineModel& model_;
};
