#pragma once

#include "Window/WindowEditor.h"
#include "backend/Color/ColorManagement.h"
#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Export/Render/VulkanExportRenderer.h"

#include <QImage>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

class ColorPanel;
class FrameGrabber;
class ViewerOverlay;

// The tools of the Color page that need more than the grade: the handles of a window
// and the colour picker in the viewer, matching to another shot, the grade as a file.
// Pictures are read in the working space at full size (FrameGrabber).
class GradeTools final {
public:
    struct Host {
        // The clip the panel shows and what it is called; -1 = none.
        std::function<int()> clip;
        std::function<QString()> clipName;
        // The clip's picture shown now with this grade; nothing while it is decoded.
        std::function<std::optional<ExportComposition>(const ColorGrade&)> compose;
        std::function<ColorTransformRequest()> color;
        std::function<bool()> linear;
        // The place on the clip; its graph lives until the next one is asked for.
        std::function<GradeFrame()> frame;
        std::function<void(const QString&)> message;
    };

    // `panel` and `grabber` live longer.
    GradeTools(ColorPanel& panel, FrameGrabber& grabber, Host host);

    // What the viewer shows over the picture; null = nothing.
    std::shared_ptr<ViewerOverlay> overlay();

    void pick(const QPointF& at);
    void takeReference();
    void match();
    void exportTable(const QString& path, int points);

private:
    // `evaluate` runs beside the GUI; what it returns only if the clip is still the same.
    void grab(const ColorGrade& grade, std::function<std::function<void()>(const QImage&)> evaluate);

    ColorPanel& panel_;
    FrameGrabber& grabber_;
    Host host_;
    WindowEditor windows_;
    std::shared_ptr<ViewerOverlay> picker_;
    QImage reference_; // working space, no larger than needed
};
