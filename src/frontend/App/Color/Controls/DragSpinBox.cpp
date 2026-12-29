#include "DragSpinBox.h"

#include "FineDrag.h"

#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>

#include <cmath>

namespace {

// Pixels before a press becomes a drag (smaller moves select text).
constexpr double DragThreshold = 3.0;

} // namespace

DragSpinBox::DragSpinBox(QWidget* parent) : QDoubleSpinBox(parent) {
    setKeyboardTracking(false); // typed text becomes the value on Enter
    setAccelerated(true);
    lineEdit()->installEventFilter(this);
    lineEdit()->setToolTip(tr("Drag horizontally to change, Shift for fine steps"));
}

void DragSpinBox::anchor(double x, Qt::KeyboardModifiers modifiers) {
    anchorX_ = x;
    anchorValue_ = value();
    anchorScale_ = FineDrag::scale(modifiers);
}

bool DragSpinBox::eventFilter(QObject* watched, QEvent* event) {
    if (watched != lineEdit() || !isEnabled()) {
        return QDoubleSpinBox::eventFilter(watched, event);
    }
    switch (event->type()) {
    case QEvent::MouseButtonPress: {
        auto* mouse = static_cast<QMouseEvent*>(event);
        if (mouse->button() == Qt::LeftButton) {
            pressed_ = true;
            dragging_ = false;
            pressX_ = mouse->position().x();
        }
        break;
    }
    case QEvent::MouseMove: {
        auto* mouse = static_cast<QMouseEvent*>(event);
        if (!pressed_) {
            break;
        }
        const double x = mouse->position().x();
        if (!dragging_) {
            if (std::abs(x - pressX_) < DragThreshold) {
                break;
            }
            dragging_ = true;
            anchor(x, mouse->modifiers());
            lineEdit()->deselect();
        }
        if (FineDrag::scale(mouse->modifiers()) != anchorScale_) {
            anchor(x, mouse->modifiers());
        }
        setValue(anchorValue_ + (x - anchorX_) * singleStep() * anchorScale_);
        return true;
    }
    case QEvent::MouseButtonRelease: {
        const bool wasDragging = dragging_;
        pressed_ = false;
        dragging_ = false;
        if (wasDragging) {
            lineEdit()->deselect();
            return true; // the value was already reported while dragging
        }
        break;
    }
    default:
        break;
    }
    return QDoubleSpinBox::eventFilter(watched, event);
}

void DragSpinBox::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) {
        // Discard the typed text: show the current value again.
        lineEdit()->setText(prefix() + textFromValue(value()) + suffix());
        lineEdit()->selectAll();
        event->accept();
        return;
    }
    QDoubleSpinBox::keyPressEvent(event);
}
