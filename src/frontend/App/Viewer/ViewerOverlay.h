#pragma once

#include "backend/ImageRendering/ViewerTransform.h"

#include <QPointF>
#include <Qt>

class QPainter;

// Interactive drawing over a viewer's picture (mask handles). The viewer
// owns the geometry (ViewerMapping: letterbox, zoom, pan, device pixels)
// and passes it to every call, in widget (logical) coordinates. It paints
// the overlay on the CPU path directly and uploads it to the Vulkan
// window otherwise (VulkanVideoWindow::setOverlay).
class ViewerOverlay {
public:
    virtual ~ViewerOverlay() = default;

    virtual void paint(QPainter& painter, const ViewerMapping& mapping) const = 0;
    // True if the press grabbed a handle: move/release follow.
    virtual bool press(const QPointF& point, const ViewerMapping& mapping,
                       Qt::KeyboardModifiers modifiers) = 0;
    virtual void move(const QPointF& point, const ViewerMapping& mapping,
                      Qt::KeyboardModifiers modifiers) = 0;
    virtual void release(const QPointF& point, const ViewerMapping& mapping) = 0;
    virtual Qt::CursorShape cursorAt(const QPointF& point, const ViewerMapping& mapping) const = 0;
    // The pointer moves without a button. True: paint again (a brush outline).
    virtual bool hover(const QPointF&, const ViewerMapping&) { return false; }
};
