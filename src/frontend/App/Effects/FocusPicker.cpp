#include "FocusPicker.h"

#include "App/Viewer/FrameGrabber.h"

#include <QCoreApplication>

std::shared_ptr<ViewerOverlay> FocusPicker::overlayFor(int nodeId) {
    if (!overlay_ || overlayNode_ != nodeId) {
        overlayNode_ = nodeId;
        overlay_ = std::make_shared<PickOverlay>([this, nodeId](const QPointF& at, Qt::KeyboardModifiers) { pick(nodeId, at); });
    }
    return overlay_;
}

void FocusPicker::pick(int nodeId, const QPointF& at) {
    const std::optional<FocusProbe> probe = host_.probe(nodeId);
    if (!probe) {
        host_.message(QCoreApplication::translate("FocusPicker", "Nothing is wired into this node."));
        return;
    }
    grabber_.grab(
        [this, graph = probe->graph]() -> std::optional<FrameGrabber::Frame> {
            std::optional<ExportComposition> frame = host_.compose(graph);
            if (!frame) {
                return std::nullopt;
            }
            frame->data = true; // the number itself, whatever the alpha
            return FrameGrabber::Frame{std::move(*frame), std::nullopt};
        },
        [this, nodeId, clip = host_.clip(), probe = *probe, at](const QImage& picture) -> std::function<void()> {
            const std::optional<float> distance = probe.distanceAt(picture, at);
            return [this, nodeId, clip, distance] {
                if (clip != host_.clip()) {
                    return;
                }
                if (distance) {
                    host_.picked(nodeId, *distance);
                } else {
                    host_.message(QCoreApplication::translate("FocusPicker", "There is no depth at this place."));
                }
            };
        },
        [this] { host_.message(QCoreApplication::translate("FocusPicker", "The depth of this frame is not available.")); });
}
