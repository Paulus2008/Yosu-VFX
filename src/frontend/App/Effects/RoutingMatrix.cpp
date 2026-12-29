#include "RoutingMatrix.h"

#include "App/Theme/UiMetrics.h"

#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <array>

using ChannelRouting::Shuffle;

namespace {

const std::array<QColor, 4> ChannelColours{QColor(232, 92, 84), QColor(98, 196, 110), QColor(92, 146, 238), QColor(200, 204, 210)};

QString sourceName(int source) {
    return source == Shuffle::Zero ? QStringLiteral("0") : source == Shuffle::One ? QStringLiteral("1")
                                                                                  : ChannelRouting::channelNames()[source % 4];
}

} // namespace

RoutingMatrix::RoutingMatrix(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("routingMatrix"));
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    setToolTip(tr("Rows: the channels that come out. Columns: what feeds them (four channels of In 1, four of In 2, 0 and 1)."));
    measure();
}

void RoutingMatrix::measure() {
    cell_ = UiMetrics::scaled(font(), 1.15);
    gap_ = UiMetrics::scaled(font(), 0.4);
    names_ = UiMetrics::textWidth(font(), QStringLiteral("G")) + gap_;
    updateGeometry();
}

QRect RoutingMatrix::cellRect(int output, int source) const {
    return {names_ + source * cell_ + (source / 4) * gap_, (output + 1) * cell_ + (output / 4) * gap_, cell_, cell_};
}

QSize RoutingMatrix::sizeHint() const {
    const QRect last = cellRect(Shuffle::Outputs - 1, Shuffle::Routes - 1);
    return {last.x() + last.width(), last.y() + last.height()};
}

void RoutingMatrix::setRouting(const Shuffle& routing) {
    routing_ = routing;
    update();
}

void RoutingMatrix::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QColor text = palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled, QPalette::WindowText);
    painter.setPen(text);
    for (int source = 0; source < Shuffle::Routes; ++source) {
        painter.drawText(cellRect(-1, source), Qt::AlignCenter, sourceName(source));
    }
    for (int output = 0; output < Shuffle::Outputs; ++output) {
        const QColor& colour = ChannelColours[static_cast<std::size_t>(output % 4)];
        const QRect first = cellRect(output, 0);
        painter.setPen(text);
        painter.drawText(QRect(0, first.y(), names_, cell_), Qt::AlignCenter, sourceName(output % 4));
        for (int source = 0; source < Shuffle::Routes; ++source) {
            const QRectF box = QRectF(cellRect(output, source)).adjusted(2.5, 2.5, -2.5, -2.5);
            const bool on = routing_.route[static_cast<std::size_t>(output)] == source;
            painter.setPen(QPen(hasFocus() && output == row_ && source == column_ ? palette().color(QPalette::Highlight)
                                                                                 : QColor(96, 104, 114),
                                hasFocus() && output == row_ && source == column_ ? 2.0 : 1.0));
            painter.setBrush(on ? colour : QColor(0, 0, 0, 40));
            painter.drawRoundedRect(box, 3.0, 3.0);
        }
    }
}

void RoutingMatrix::connectAt(const QPoint& point) {
    for (int output = 0; output < Shuffle::Outputs; ++output) {
        for (int source = 0; source < Shuffle::Routes; ++source) {
            if (cellRect(output, source).contains(point)) {
                dragged_ = source;
                route(output, source);
                return;
            }
        }
    }
}

void RoutingMatrix::route(int output, int source) {
    row_ = output;
    column_ = source;
    update();
    if (routing_.route[static_cast<std::size_t>(output)] == source) {
        return;
    }
    routing_.route[static_cast<std::size_t>(output)] = source;
    if (changedHandler_) {
        changedHandler_(output, source);
    }
}

void RoutingMatrix::mousePressEvent(QMouseEvent* event) {
    dragged_ = -1;
    connectAt(event->position().toPoint());
}

void RoutingMatrix::mouseMoveEvent(QMouseEvent* event) {
    if (dragged_ >= 0) {
        // Stays in its column, whatever the hand does.
        connectAt({cellRect(0, dragged_).center().x(), event->position().toPoint().y()});
    }
}

void RoutingMatrix::keyPressEvent(QKeyEvent* event) {
    const auto step = [this](int columns, int rows) {
        column_ = std::clamp(column_ + columns, 0, Shuffle::Routes - 1);
        row_ = std::clamp(row_ + rows, 0, Shuffle::Outputs - 1);
        update();
    };
    switch (event->key()) {
    case Qt::Key_Left: step(-1, 0); break;
    case Qt::Key_Right: step(1, 0); break;
    case Qt::Key_Up: step(0, -1); break;
    case Qt::Key_Down: step(0, 1); break;
    case Qt::Key_Space: route(row_, column_); break;
    default: QWidget::keyPressEvent(event);
    }
}

void RoutingMatrix::changeEvent(QEvent* event) {
    if (event->type() == QEvent::FontChange) {
        measure();
    }
    QWidget::changeEvent(event);
}
