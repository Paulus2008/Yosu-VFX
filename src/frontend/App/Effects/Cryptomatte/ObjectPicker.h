#pragma once

#include "App/Viewer/PickOverlay.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Export/Render/VulkanExportRenderer.h"
#include "backend/ImageIO/Cryptomatte.h"

#include <functional>
#include <memory>
#include <optional>

class FrameGrabber;

// The picker of a Cryptomatte node: a click finds the pixel of the file under it,
// through every transform before the node, and reads there which object it is.
class ObjectPicker final {
public:
    struct Host {
        std::function<EffectStack()> stack;
        // The frame shown now with `graph` as the clip's.
        std::function<std::optional<ExportComposition>(const EffectStack& graph)> compose;
        std::function<int()> clip;
        // `adds`: Shift was held.
        std::function<void(int nodeId, const Cryptomatte::Selection::Object& object, bool adds)> picked;
        std::function<void(const QString&)> message;
    };

    // `grabber` lives longer.
    ObjectPicker(Host host, FrameGrabber& grabber) : host_(std::move(host)), grabber_(grabber) {}

    std::shared_ptr<ViewerOverlay> overlayFor(int nodeId);

private:
    void pick(int nodeId, const QPointF& at, bool adds);

    Host host_;
    FrameGrabber& grabber_;
    std::shared_ptr<ViewerOverlay> overlay_;
    int overlayNode_ = 0;
};
