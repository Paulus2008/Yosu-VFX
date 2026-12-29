#include "SourceRuler.h"

#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace {
constexpr int Margin = 8;
}

SourceRuler::SourceRuler(std::function<void(int)> seek, QWidget* parent) : QWidget(parent), seek_(std::move(seek)) {
    setFixedHeight(28);
}

void SourceRuler::setRange(int frames, int in, int out) {
    frames_ = frames;
    in_ = in;
    out_ = out;
    update();
}

void SourceRuler::setPlayhead(int frame) {
    const int before = xOf(playhead_);
    playhead_ = frame;
    if (const int x = xOf(frame); x != before) {
        update(QRect(std::min(before, x) - 6, 0, std::abs(x - before) + 13, height()));
    }
}

int SourceRuler::xOf(int frame) const {
    return Margin + static_cast<int>(std::lround(static_cast<double>(frame) * (width() - 2 * Margin) / std::max(1, frames_)));
}

void SourceRuler::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(), QColor(35, 37, 41));
    if (frames_ <= 0) {
        return;
    }
    painter.fillRect(QRect(Margin, 12, width() - 2 * Margin, 8), QColor(57, 62, 70));
    painter.fillRect(QRect(QPoint(xOf(in_), 12), QPoint(std::max(xOf(in_) + 1, xOf(out_ + 1)), 19)), QColor(50, 105, 154));
    painter.fillRect(QRect(xOf(in_), 6, 2, 20), QColor(69, 181, 222));
    painter.fillRect(QRect(xOf(out_ + 1), 6, 2, 20), QColor(237, 167, 73));
    const int x = xOf(playhead_);
    painter.fillRect(QRect(x, 0, 2, height()), QColor(245, 82, 82));
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(245, 82, 82));
    painter.drawPolygon(QPolygon{QPoint(x - 5, 0), QPoint(x + 6, 0), QPoint(x + 1, 7)});
}

void SourceRuler::seekTo(double x) {
    if (frames_ > 0) {
        seek_(std::clamp(static_cast<int>((x - Margin) * frames_ / std::max(1, width() - 2 * Margin)), 0, frames_ - 1));
    }
}

void SourceRuler::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        seekTo(event->position().x());
    }
    event->ignore(); // the monitor takes the focus
}

void SourceRuler::mouseMoveEvent(QMouseEvent* event) {
    if (event->buttons() & Qt::LeftButton) {
        seekTo(event->position().x());
    }
}
