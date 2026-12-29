#pragma once

#include "backend/Effects/Grading/GradeWindow.h"

#include <functional>
#include <memory>

class BezierOverlay;
class MaskOverlay;
class ViewerOverlay;

// The handles of a power window in the viewer: those of the mask nodes, at the place
// a tracker has moved the window to. An edit there becomes one of the window itself.
class WindowEditor final {
public:
    using ChangedHandler = std::function<void(const GradeWindow&)>;

    explicit WindowEditor(ChangedHandler changed) : changed_(std::move(changed)) {}

    // Null for no window. A running drag goes on. `frame.graph` has to live until the
    // next call or reset().
    std::shared_ptr<ViewerOverlay> overlayFor(const GradeWindow& window, const GradeFrame& frame);
    void reset();

private:
    ChangedHandler changed_;
    GradeWindow window_;
    GradeFrame frame_;
    std::shared_ptr<MaskOverlay> mask_;
    std::shared_ptr<BezierOverlay> path_;
};
