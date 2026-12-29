#pragma once

#include "App/Viewer/PickOverlay.h"
#include "backend/Effects/Defocus/FocusProbe.h"
#include "backend/Export/Render/VulkanExportRenderer.h"

#include <functional>
#include <memory>
#include <optional>

class FrameGrabber;

// The focus picker of the viewer: a click with the tool reads the depth there
// at full resolution (FrameGrabber) and reports the distance.
class FocusPicker final {
public:
    struct Host {
        // The probe of ZDefocus node `nodeId`; nothing if none is wired into it.
        std::function<std::optional<FocusProbe>(int nodeId)> probe;
        // The frame shown now with `graph` as the clip's; nothing while a
        // picture of it is still being decoded.
        std::function<std::optional<ExportComposition>(const EffectStack& graph)> compose;
        // The clip nodes are counted in; a pick in another one comes too late.
        std::function<int()> clip;
        std::function<void(int nodeId, float distance)> picked;
        std::function<void(const QString&)> message;
    };

    // `grabber` lives longer.
    FocusPicker(Host host, FrameGrabber& grabber) : host_(std::move(host)), grabber_(grabber) {}

    // The crosshair and click over the picture, for ZDefocus node `nodeId`.
    std::shared_ptr<ViewerOverlay> overlayFor(int nodeId);

private:
    // `at`: 0 .. 1 of the picture.
    void pick(int nodeId, const QPointF& at);

    Host host_;
    FrameGrabber& grabber_;
    std::shared_ptr<ViewerOverlay> overlay_;
    int overlayNode_ = 0;
};
