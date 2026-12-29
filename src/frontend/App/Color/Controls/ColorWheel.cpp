#include "ColorWheel.h"

#include "FineDrag.h"
#include "ToneBalance.h"

#include <QConicalGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QRadialGradient>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

constexpr int GradientStops = 24;

QPointF clampToDisk(QPointF point) {
    const double length = std::hypot(point.x(), point.y());
    return length > 1.0 ? point / length : point;
}

// The colour a push in direction `radians` gives (same hues as ToneBalance).
QColor hueAt(double radians) {
    float rgb[3];
    for (int channel = 0; channel < 3; ++channel) {
        rgb[channel] = 0.5F + 0.5F * static_cast<float>(
                                         std::cos(radians - ToneBalance::hueRadians(channel)));
    }
    return QColor::fromRgbF(rgb[0], rgb[1], rgb[2]);
}

} // namespace

ColorWheel::ColorWheel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("colorWheel"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setToolTip(tr("Drag to balance the color, Shift for fine steps, double-click to reset"));
    setCursor(Qt::CrossCursor);
}

QSize ColorWheel::sizeHint() const {
    return {120, 120};
}

QSize ColorWheel::minimumSizeHint() const {
    return {64, 64};
}

void ColorWheel::setPosition(QPointF position) {
    const QPointF clamped = clampToDisk(position);
    if (clamped != position_) {
        position_ = clamped;
        update();
    }
}

void ColorWheel::setChangedHandler(ChangedHandler handler) {
    changedHandler_ = std::move(handler);
}

void ColorWheel::setResetHandler(ResetHandler handler) {
    resetHandler_ = std::move(handler);
}

QRectF ColorWheel::disk() const {
    const double side = std::max(8, std::min(width(), height()) - 8);
    return {(width() - side) / 2.0, (height() - side) / 2.0, side, side};
}

void ColorWheel::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled()) {
        painter.setOpacity(0.35);
    }
    const QRectF area = disk();
    const QPointF centre = area.center();
    const double radius = area.width() / 2.0;

    // Hue around the rim (conical gradient angles run counter-clockwise
    // from 3 o'clock, like the wheel's x/y), fading to grey in the middle.
    QConicalGradient hues(centre, 0.0);
    for (int stop = 0; stop <= GradientStops; ++stop) {
        const double share = static_cast<double>(stop) / GradientStops;
        hues.setColorAt(share, hueAt(share * 2.0 * ToneBalance::Pi));
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(hues);
    painter.drawEllipse(area);
    const QColor grey = palette().color(QPalette::Button);
    QRadialGradient fade(centre, radius);
    fade.setColorAt(0.0, grey);
    QColor rim = grey;
    rim.setAlpha(0); // full hue at the rim
    fade.setColorAt(1.0, rim);
    painter.setBrush(fade);
    painter.drawEllipse(area);

    // Rim, cross hair, puck.
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(palette().color(QPalette::Mid), 1.0));
    painter.drawEllipse(area);
    painter.setPen(QPen(palette().color(QPalette::Mid), 1.0, Qt::DotLine));
    painter.drawLine(QPointF(centre.x() - radius, centre.y()), QPointF(centre.x() + radius, centre.y()));
    painter.drawLine(QPointF(centre.x(), centre.y() - radius), QPointF(centre.x(), centre.y() + radius));
    const QPointF puck(centre.x() + position_.x() * radius, centre.y() - position_.y() * radius);
    painter.setPen(QPen(palette().color(QPalette::Base), 2.0));
    painter.setBrush(palette().color(QPalette::WindowText));
    painter.drawEllipse(puck, 5.0, 5.0);
}

void ColorWheel::anchor(QPointF mouse, Qt::KeyboardModifiers modifiers) {
    anchorMouse_ = mouse;
    anchorPosition_ = position_;
    anchorScale_ = FineDrag::scale(modifiers);
}

void ColorWheel::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    dragging_ = true;
    anchor(event->position(), event->modifiers());
    event->accept();
}

void ColorWheel::mouseMoveEvent(QMouseEvent* event) {
    if (!dragging_) {
        return;
    }
    if (FineDrag::scale(event->modifiers()) != anchorScale_) {
        anchor(event->position(), event->modifiers());
    }
    const double radius = std::max(1.0, disk().width() / 2.0);
    const QPointF delta = (event->position() - anchorMouse_) / radius * anchorScale_;
    const QPointF next = clampToDisk(anchorPosition_ + QPointF(delta.x(), -delta.y()));
    if (next != position_) {
        position_ = next;
        update();
        if (changedHandler_) {
            changedHandler_(position_);
        }
    }
    event->accept();
}

void ColorWheel::mouseReleaseEvent(QMouseEvent* event) {
    dragging_ = false; // changes were reported while dragging
    event->accept();
}

void ColorWheel::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && resetHandler_) {
        dragging_ = false;
        resetHandler_();
        event->accept();
    }
}
