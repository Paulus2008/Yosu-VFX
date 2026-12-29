#pragma once

#include "ViewerOverlay.h"

#include <functional>
#include <optional>

// A crosshair under the pointer; a click reports its place, 0 .. 1 of the picture.
class PickOverlay final : public ViewerOverlay {
public:
    using ClickHandler = std::function<void(const QPointF& at, Qt::KeyboardModifiers modifiers)>;

    explicit PickOverlay(ClickHandler clicked) : clicked_(std::move(clicked)) {}

    void paint(QPainter& painter, const ViewerMapping& mapping) const override;
    bool press(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) override;
    void move(const QPointF&, const ViewerMapping&, Qt::KeyboardModifiers) override {}
    void release(const QPointF&, const ViewerMapping&) override {}
    Qt::CursorShape cursorAt(const QPointF&, const ViewerMapping&) const override { return Qt::CrossCursor; }
    bool hover(const QPointF& point, const ViewerMapping& mapping) override;

private:
    ClickHandler clicked_;
    std::optional<QPointF> at_;
};
