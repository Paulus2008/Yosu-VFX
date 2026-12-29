#pragma once

#include <QPointF>
#include <QWidget>

#include <functional>

// Colour balance wheel of one tone column: a hue disk with a puck at
// (x, y) in the unit disk (y up, (0, 0) = neutral; hues as ToneBalance).
// Dragging moves the puck relative to the mouse (Shift: ten times finer,
// see FineDrag); a double click asks for a reset of the colour. The disk
// stays round and grows with the widget.
class ColorWheel final : public QWidget {
public:
    using ChangedHandler = std::function<void(QPointF)>;
    using ResetHandler = std::function<void()>;

    explicit ColorWheel(QWidget* parent = nullptr);

    // Without notification; clamped into the disk.
    void setPosition(QPointF position);
    void setChangedHandler(ChangedHandler handler);
    void setResetHandler(ResetHandler handler);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    QRectF disk() const;
    void anchor(QPointF mouse, Qt::KeyboardModifiers modifiers);

    QPointF position_;
    bool dragging_ = false;
    QPointF anchorMouse_;
    QPointF anchorPosition_;
    double anchorScale_ = 1.0;
    ChangedHandler changedHandler_;
    ResetHandler resetHandler_;
};
