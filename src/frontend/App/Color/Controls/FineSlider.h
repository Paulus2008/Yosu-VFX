#pragma once

#include <QSlider>

#include <functional>

// Horizontal slider over a float range for the Color page. A press jumps
// to the position (or grabs the handle), dragging then moves relative to
// it; with Shift the drag is ten times finer (FineDrag), switching Shift
// mid-drag does not jump. A double click asks for a reset. Looks like any
// slider of the theme (it is a QSlider).
class FineSlider final : public QSlider {
public:
    using ChangedHandler = std::function<void(double)>;
    using ResetHandler = std::function<void()>;

    explicit FineSlider(QWidget* parent = nullptr);

    void setRange(double minimum, double maximum);
    // Without notification.
    void setValue(double value);
    // Called for every change by the user (mouse, keys, wheel).
    void setChangedHandler(ChangedHandler handler);
    void setResetHandler(ResetHandler handler);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    double valueAt(double x) const;
    double span() const;
    void change(double value);
    void anchor(double x, Qt::KeyboardModifiers modifiers);

    double minimum_ = 0.0;
    double maximum_ = 1.0;
    double value_ = 0.0;
    bool dragging_ = false;
    double anchorX_ = 0.0;
    double anchorValue_ = 0.0;
    double anchorScale_ = 1.0;
    ChangedHandler changedHandler_;
    ResetHandler resetHandler_;
};
