#pragma once

#include <QDoubleSpinBox>

// Value field of the Color page: shows the exact value, takes typed input
// (Enter commits, Esc restores the shown value) and changes the value when
// dragged horizontally with the left button (one singleStep per pixel, a
// tenth with Shift, see FineDrag). A click without dragging places the
// text cursor as usual. Emits valueChanged once per change, never again at
// the end of a drag.
class DragSpinBox final : public QDoubleSpinBox {
public:
    explicit DragSpinBox(QWidget* parent = nullptr);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    void anchor(double x, Qt::KeyboardModifiers modifiers);

    bool pressed_ = false;
    bool dragging_ = false;
    double pressX_ = 0.0;
    double anchorX_ = 0.0;
    double anchorValue_ = 0.0;
    double anchorScale_ = 1.0;
};
