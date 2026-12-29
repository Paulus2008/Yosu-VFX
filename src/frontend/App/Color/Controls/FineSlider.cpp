#include "FineSlider.h"

#include "FineDrag.h"

#include <QMouseEvent>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyleOptionSlider>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

constexpr int Steps = 10000;

} // namespace

FineSlider::FineSlider(QWidget* parent) : QSlider(Qt::Horizontal, parent) {
    QSlider::setRange(0, Steps);
    setSingleStep(Steps / 200);
    setPageStep(Steps / 20);
    // Keys and the mouse wheel go through QSlider's own int value.
    connect(this, &QSlider::valueChanged, this, [this](int step) {
        change(minimum_ + (maximum_ - minimum_) * static_cast<double>(step) / Steps);
    });
}

void FineSlider::setRange(double minimum, double maximum) {
    minimum_ = minimum;
    maximum_ = std::max(maximum, minimum + 1e-9);
    setValue(value_);
}

void FineSlider::setValue(double value) {
    value_ = std::clamp(value, minimum_, maximum_);
    const QSignalBlocker blocker(this);
    QSlider::setValue(static_cast<int>(
        std::lround((value_ - minimum_) / (maximum_ - minimum_) * Steps)));
}

void FineSlider::setChangedHandler(ChangedHandler handler) {
    changedHandler_ = std::move(handler);
}

void FineSlider::setResetHandler(ResetHandler handler) {
    resetHandler_ = std::move(handler);
}

void FineSlider::change(double value) {
    const double clamped = std::clamp(value, minimum_, maximum_);
    if (clamped == value_) {
        setValue(clamped); // keeps the handle where the value is
        return;
    }
    setValue(clamped);
    if (changedHandler_) {
        changedHandler_(value_);
    }
}

double FineSlider::span() const {
    QStyleOptionSlider option;
    initStyleOption(&option);
    const QRect groove =
        style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, this);
    const QRect handle =
        style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
    return std::max(1, groove.width() - handle.width());
}

double FineSlider::valueAt(double x) const {
    QStyleOptionSlider option;
    initStyleOption(&option);
    const QRect groove =
        style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, this);
    const QRect handle =
        style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
    const double start = groove.x() + handle.width() / 2.0;
    const double share = std::clamp((x - start) / span(), 0.0, 1.0);
    return minimum_ + (maximum_ - minimum_) * share;
}

void FineSlider::anchor(double x, Qt::KeyboardModifiers modifiers) {
    anchorX_ = x;
    anchorValue_ = value_;
    anchorScale_ = FineDrag::scale(modifiers);
}

void FineSlider::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || !isEnabled()) {
        QSlider::mousePressEvent(event);
        return;
    }
    QStyleOptionSlider option;
    initStyleOption(&option);
    const QRect handle =
        style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
    // Grab the handle where it is; elsewhere (without Shift) jump there first.
    if (!handle.contains(event->position().toPoint()) &&
        !event->modifiers().testFlag(Qt::ShiftModifier)) {
        change(valueAt(event->position().x()));
    }
    dragging_ = true;
    setSliderDown(true);
    anchor(event->position().x(), event->modifiers());
    event->accept();
}

void FineSlider::mouseMoveEvent(QMouseEvent* event) {
    if (!dragging_) {
        QSlider::mouseMoveEvent(event);
        return;
    }
    const double x = event->position().x();
    if (FineDrag::scale(event->modifiers()) != anchorScale_) {
        anchor(x, event->modifiers()); // Shift toggled: continue from here
    }
    change(anchorValue_ + (x - anchorX_) / span() * (maximum_ - minimum_) * anchorScale_);
    event->accept();
}

void FineSlider::mouseReleaseEvent(QMouseEvent* event) {
    if (!dragging_) {
        QSlider::mouseReleaseEvent(event);
        return;
    }
    // The value is already reported while dragging: nothing more here.
    dragging_ = false;
    setSliderDown(false);
    event->accept();
}

void FineSlider::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && resetHandler_) {
        dragging_ = false;
        setSliderDown(false);
        resetHandler_();
        event->accept();
        return;
    }
    QSlider::mouseDoubleClickEvent(event);
}
