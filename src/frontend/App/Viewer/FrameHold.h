#pragma once

#include <QElapsedTimer>

// A composed picture that lacks the video of one of its layers is not shown:
// the one before stays until the decoder delivers. Not for ever - a layer that
// never comes (a broken file, more layers than decoders) is left out after
// MaximumMs, and then until a whole picture was there again.
class FrameHold final {
public:
    static constexpr int MaximumMs = 300;

    // Whether to keep the picture that is shown instead of the new one.
    bool keeps(bool complete) {
        if (complete) {
            since_.invalidate();
            return false;
        }
        if (!since_.isValid()) {
            since_.start();
        }
        return since_.elapsed() < MaximumMs;
    }

private:
    QElapsedTimer since_; // the first incomplete picture in a row
};
