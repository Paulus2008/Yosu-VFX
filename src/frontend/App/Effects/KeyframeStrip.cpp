#include "KeyframeStrip.h"

#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

constexpr int RulerHeight = 14;

// Ruler step: the smallest of 1, 2, 5, 10, 20, 50 ... frames that keeps
// the labels at least `pixels` apart.
std::int64_t rulerStep(double pixelsPerFrame, double pixels) {
    std::int64_t step = 1;
    for (int i = 0; step * pixelsPerFrame < pixels && i < 40; ++i) {
        const int digit = i % 3;
        step = (digit == 0 ? step * 2 : digit == 1 ? step / 2 * 5 : step * 2);
    }
    return std::max<std::int64_t>(1, step);
}

} // namespace

KeyframeStrip::KeyframeStrip(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("effectKeyframeStrip"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setToolTip(tr("Keyframes of the selected node over the clip (white lines); click to move "
                  "the playhead"));
}

void KeyframeStrip::setRange(std::int64_t firstFrame, std::int64_t frameCount) {
    frameCount = std::max<std::int64_t>(0, frameCount);
    if (firstFrame == first_ && frameCount == count_) {
        return;
    }
    first_ = firstFrame;
    count_ = frameCount;
    update();
}

void KeyframeStrip::setPlayhead(std::int64_t sourceFrame) {
    if (sourceFrame != playhead_) {
        playhead_ = sourceFrame;
        update();
    }
}

void KeyframeStrip::setKeys(std::vector<std::int64_t> frames) {
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    if (frames != keys_) {
        keys_ = std::move(frames);
        update();
    }
}

void KeyframeStrip::setSeekHandler(SeekHandler handler) {
    seekHandler_ = std::move(handler);
}

double KeyframeStrip::xOfFrame(std::int64_t frame) const {
    return count_ > 0 ? axis().x(static_cast<double>(frame)) : -1.0;
}

std::int64_t KeyframeStrip::frameAt(double x) const {
    return axis().frameAt(x);
}

std::vector<double> KeyframeStrip::keyPositions() const {
    std::vector<double> positions;
    for (const std::int64_t key : keys_) {
        const std::int64_t shown = held_ == key ? heldAt_ : key;
        if (shown >= first_ && shown < first_ + count_) {
            positions.push_back(xOfFrame(shown));
        }
    }
    return positions;
}

QSize KeyframeStrip::sizeHint() const {
    return {400, 34};
}

QSize KeyframeStrip::minimumSizeHint() const {
    return {120, 34};
}

void KeyframeStrip::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(), QColor(22, 24, 27));
    const QRectF area(FrameAxis::Margin, 0.0, axis().span(), height());
    if (count_ <= 0) {
        painter.setPen(QColor(120, 126, 134));
        painter.drawText(rect(), Qt::AlignCenter, tr("No clip"));
        return;
    }
    painter.fillRect(area.adjusted(0, RulerHeight, 0, 0), QColor(36, 39, 44));

    // Ruler: frames of the clip, labelled from its source start.
    const double cell = area.width() / static_cast<double>(count_);
    const std::int64_t step = rulerStep(cell, 48.0);
    QFont font = painter.font();
    font.setPointSizeF(std::max(6.5, font.pointSizeF() - 2.0));
    painter.setFont(font);
    for (std::int64_t offset = 0; offset < count_; offset += step) {
        const double x = xOfFrame(first_ + offset);
        painter.setPen(QColor(85, 90, 98));
        painter.drawLine(QPointF(x, RulerHeight - 4), QPointF(x, RulerHeight));
        painter.setPen(QColor(140, 146, 154));
        painter.drawText(QRectF(x + 2, 0, 60, RulerHeight - 2), Qt::AlignLeft | Qt::AlignVCenter,
                         QString::number(first_ + offset));
    }

    // Keys: white lines over the body.
    painter.setPen(QPen(QColor(255, 255, 255), std::clamp(cell * 0.5, 1.0, 2.0)));
    for (const double x : keyPositions()) {
        painter.drawLine(QPointF(x, RulerHeight + 2), QPointF(x, height() - 2));
    }

    // Playhead.
    if (playhead_ >= first_ && playhead_ < first_ + count_) {
        const double x = xOfFrame(playhead_);
        painter.setPen(QPen(QColor(230, 70, 60), 1.5));
        painter.drawLine(QPointF(x, 0), QPointF(x, height()));
    }
}

void KeyframeStrip::seek(double x) {
    if (count_ > 0 && seekHandler_) {
        seekHandler_(frameAt(x));
    }
}

void KeyframeStrip::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        constexpr double Reach = 4.0;
        const double x = event->position().x();
        for (const std::int64_t key : keys_) {
            if (moveHandler_ && event->position().y() >= RulerHeight && std::abs(xOfFrame(key) - x) <= Reach &&
                (!held_ || std::abs(xOfFrame(key) - x) < std::abs(xOfFrame(*held_) - x))) {
                held_ = heldAt_ = key;
            }
        }
        if (held_) {
            event->accept();
            return;
        }
        seek(event->position().x());
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void KeyframeStrip::mouseMoveEvent(QMouseEvent* event) {
    if (held_) {
        heldAt_ = std::clamp(frameAt(event->position().x()), first_, first_ + std::max<std::int64_t>(1, count_) - 1);
        update();
        event->accept();
        return;
    }
    if (event->buttons() & Qt::LeftButton) {
        seek(event->position().x());
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void KeyframeStrip::mouseReleaseEvent(QMouseEvent* event) {
    if (const std::optional<std::int64_t> from = std::exchange(held_, std::nullopt)) {
        update();
        *from != heldAt_ ? moveHandler_(*from, heldAt_) : seek(xOfFrame(*from));
    }
    QWidget::mouseReleaseEvent(event);
}
