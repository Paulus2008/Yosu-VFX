#include "KeyframeCurveEditor.h"

#include <QContextMenuEvent>
#include <QLineF>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace {

constexpr double PickRadius = 7.0;
constexpr double HandleLength = 36.0; // px, drawn; the slope is what counts
constexpr double VerticalMargin = 12.0;

} // namespace

KeyframeCurveEditor::KeyframeCurveEditor(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("keyframeCurveEditor"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    setToolTip(tr("Drag keys and tangents (Alt: break), double-click adds a key, right-click for interpolation"));
}

void KeyframeCurveEditor::setRange(std::int64_t firstFrame, std::int64_t frameCount) {
    first_ = firstFrame;
    count_ = std::max<std::int64_t>(0, frameCount);
    fitValues();
    update();
}

void KeyframeCurveEditor::setPlayhead(std::int64_t frame) {
    if (frame != playhead_) {
        playhead_ = frame;
        update();
    }
}

void KeyframeCurveEditor::setTrack(const KeyframeTrack& track, float minimum, float maximum) {
    track_ = track;
    minimum_ = minimum;
    maximum_ = maximum;
    fitValues();
    update();
}

void KeyframeCurveEditor::fitValues() {
    if (grabbed_.handle != Handle::None || track_.isEmpty()) {
        return;
    }
    low_ = high_ = track_.keys().front().value;
    for (std::int64_t i = 0; i < std::min<std::int64_t>(count_, 512); ++i) {
        const double v = track_.sample(static_cast<double>(first_) +
                                       static_cast<double>(i * count_) / std::min<std::int64_t>(count_, 512));
        low_ = std::min(low_, v);
        high_ = std::max(high_, v);
    }
    for (const Keyframe& key : track_.keys()) {
        low_ = std::min(low_, static_cast<double>(key.value));
        high_ = std::max(high_, static_cast<double>(key.value));
    }
    // Some air, and never a flat range.
    const double smallest = std::max(1e-3, (static_cast<double>(maximum_) - minimum_) * 0.05);
    const double air = std::max((high_ - low_) * 0.1, (smallest - (high_ - low_)) * 0.5);
    low_ -= std::max(air, 0.0);
    high_ += std::max(air, 0.0);
}

double KeyframeCurveEditor::y(double value) const {
    const double span = std::max(1.0, height() - 2.0 * VerticalMargin);
    return VerticalMargin + (high_ - value) / (high_ - low_) * span;
}

double KeyframeCurveEditor::valueAt(double y) const {
    const double span = std::max(1.0, height() - 2.0 * VerticalMargin);
    return high_ - (y - VerticalMargin) / span * (high_ - low_);
}

QPointF KeyframeCurveEditor::handlePosition(const Hit& hit) const {
    if (hit.key >= track_.keys().size()) {
        return {};
    }
    const Keyframe& key = track_.keys()[hit.key];
    const QPointF at(axis().x(static_cast<double>(key.frame)), y(key.value));
    if (hit.handle == Handle::Key || hit.handle == Handle::None) {
        return at;
    }
    // A handle of fixed screen length along the slope.
    const KeyframeTrack::Slopes slopes = track_.slopesOf(hit.key);
    const double slope = hit.handle == Handle::In ? slopes.in : slopes.out;
    const double span = std::max(1.0, height() - 2.0 * VerticalMargin);
    QPointF direction(axis().cell(), -slope / (high_ - low_) * span);
    const double length = std::hypot(direction.x(), direction.y());
    direction = length > 0.0 ? direction / length : QPointF(1.0, 0.0);
    return hit.handle == Handle::In ? at - direction * HandleLength : at + direction * HandleLength;
}

KeyframeCurveEditor::Hit KeyframeCurveEditor::hitTest(const QPointF& point) const {
    for (const Handle handle : {Handle::Key, Handle::Out, Handle::In}) {
        for (std::size_t i = 0; i < track_.keys().size(); ++i) {
            if (QLineF(handlePosition({handle, i}), point).length() <= PickRadius) {
                return {handle, i};
            }
        }
    }
    return {};
}

void KeyframeCurveEditor::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(), QColor(24, 26, 30));
    if (count_ <= 0 || track_.isEmpty()) {
        painter.setPen(QColor(120, 126, 134));
        painter.drawText(rect(), Qt::AlignCenter, tr("No animated parameter"));
        return;
    }
    painter.setRenderHint(QPainter::Antialiasing);
    const FrameAxis frames = axis();
    painter.setPen(QColor(48, 52, 58));
    for (int i = 0; i <= 4; ++i) {
        const double value = low_ + (high_ - low_) * i / 4.0;
        painter.setPen(QColor(48, 52, 58));
        painter.drawLine(QPointF(FrameAxis::Margin, y(value)), QPointF(width() - FrameAxis::Margin, y(value)));
        painter.setPen(QColor(140, 146, 154));
        // On the right: the first key of a clip sits on the left edge.
        painter.drawText(QRectF(0.0, std::max(0.0, y(value) - 16.0), width() - FrameAxis::Margin - 2, 14.0),
                         Qt::AlignRight | Qt::AlignBottom, QString::number(value, 'g', 4));
    }
    QPainterPath curve;
    const int steps = std::max(2, width());
    for (int i = 0; i <= steps; ++i) {
        const double frame = static_cast<double>(first_) - 0.5 + static_cast<double>(count_) * i / steps;
        const QPointF point(frames.x(frame), y(track_.sample(frame)));
        i == 0 ? curve.moveTo(point) : curve.lineTo(point);
    }
    painter.setPen(QPen(QColor(110, 214, 160), 1.75));
    painter.drawPath(curve);
    for (std::size_t i = 0; i < track_.keys().size(); ++i) {
        const QPointF centre = handlePosition({Handle::Key, i});
        for (const Handle handle : {Handle::In, Handle::Out}) {
            // Only where a Bezier segment uses the tangent.
            const std::size_t segment = handle == Handle::In ? i - 1 : i;
            if ((handle == Handle::In && i == 0) || segment + 1 >= track_.keys().size() ||
                track_.keys()[segment].interpolation != KeyframeInterpolation::Bezier) {
                continue;
            }
            const QPointF end = handlePosition({handle, i});
            painter.setPen(QPen(QColor(200, 204, 210, 160), 1.0));
            painter.drawLine(centre, end);
            painter.setBrush(QColor(200, 204, 210));
            painter.drawEllipse(end, 3.0, 3.0);
        }
        painter.setPen(QPen(QColor(20, 20, 20), 1.0));
        painter.setBrush(track_.keys()[i].frame == playhead_ ? QColor(240, 176, 64) : QColor(255, 255, 255));
        painter.drawRect(QRectF(centre - QPointF(4, 4), QSizeF(8, 8)));
    }
    if (playhead_ >= first_ && playhead_ < first_ + count_) {
        painter.setPen(QPen(QColor(230, 70, 60), 1.5));
        const double x = frames.x(static_cast<double>(playhead_));
        painter.drawLine(QPointF(x, 0), QPointF(x, height()));
    }
}

void KeyframeCurveEditor::mousePressEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || count_ <= 0) {
        QWidget::mousePressEvent(event);
        return;
    }
    grabbed_ = hitTest(event->position());
    pressTrack_ = track_;
    event->accept();
}

void KeyframeCurveEditor::mouseMoveEvent(QMouseEvent* event) {
    if (grabbed_.handle == Handle::None || grabbed_.key >= pressTrack_.keys().size()) {
        return;
    }
    const FrameAxis frames = axis();
    Keyframe key = pressTrack_.keys()[grabbed_.key];
    KeyframeTrack next = pressTrack_;
    if (grabbed_.handle == Handle::Key) {
        next.remove(key.frame);
        if (!(event->modifiers() & Qt::ShiftModifier)) {
            // Between its neighbours: keys never swap or replace each other.
            const auto& keys = pressTrack_.keys();
            const std::int64_t lowest = grabbed_.key > 0 ? keys[grabbed_.key - 1].frame + 1 : first_;
            const std::int64_t highest =
                grabbed_.key + 1 < keys.size() ? keys[grabbed_.key + 1].frame - 1 : first_ + count_ - 1;
            key.frame = std::max(std::min(frames.frameAt(event->position().x()), highest), lowest);
        }
        key.value = std::clamp(static_cast<float>(valueAt(event->position().y())), minimum_, maximum_);
        next.set(key);
    } else {
        const bool in = grabbed_.handle == Handle::In;
        const double direction = in ? -1.0 : 1.0;
        const double distance =
            std::max(0.05, direction * (event->position().x() - frames.x(static_cast<double>(key.frame))) /
                               frames.cell());
        const auto slope =
            static_cast<float>(direction * (valueAt(event->position().y()) - key.value) / distance);
        const KeyframeTrack::Slopes before = pressTrack_.slopesOf(grabbed_.key);
        const bool broken = key.tangents == KeyframeTangents::Broken || (event->modifiers() & Qt::AltModifier);
        key.tangents = broken ? KeyframeTangents::Broken : KeyframeTangents::Aligned;
        key.inSlope = in || !broken ? slope : static_cast<float>(before.in);
        key.outSlope = !in || !broken ? slope : static_cast<float>(before.out);
        if (!in) {
            key.interpolation = KeyframeInterpolation::Bezier;
        }
        next.set(key);
    }
    report(std::move(next));
    event->accept();
}

void KeyframeCurveEditor::mouseReleaseEvent(QMouseEvent* event) {
    grabbed_ = {};
    fitValues();
    update();
    event->accept();
}

void KeyframeCurveEditor::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || count_ <= 0 || track_.isEmpty()) {
        return;
    }
    const std::int64_t frame = axis().frameAt(event->position().x());
    if (track_.at(frame)) {
        return;
    }
    // The new key continues the segment it splits.
    KeyframeInterpolation interpolation = KeyframeInterpolation::Bezier;
    for (const Keyframe& key : track_.keys()) {
        if (key.frame < frame) {
            interpolation = key.interpolation;
        }
    }
    KeyframeTrack next = track_;
    next.set(frame, track_.valueAt(frame), interpolation);
    report(std::move(next));
}

void KeyframeCurveEditor::contextMenuEvent(QContextMenuEvent* event) {
    const Hit hit = hitTest(event->pos());
    if (hit.handle == Handle::None) {
        return;
    }
    const Keyframe key = track_.keys()[hit.key];
    QMenu menu(this);
    const auto entry = [&menu](const QString& text, bool checked, std::function<void()> run) {
        QAction* action = menu.addAction(text);
        action->setCheckable(true);
        action->setChecked(checked);
        QObject::connect(action, &QAction::triggered, &menu, [run = std::move(run)] { run(); });
    };
    menu.addSection(tr("To the next key"));
    const std::pair<KeyframeInterpolation, QString> modes[] = {
        {KeyframeInterpolation::Linear, tr("Linear")},
        {KeyframeInterpolation::Hold, tr("Step (Hold)")},
        {KeyframeInterpolation::EaseInOut, tr("Ease In / Out")},
        {KeyframeInterpolation::Bezier, tr("Bézier")}};
    for (const auto& [mode, label] : modes) {
        entry(label, key.interpolation == mode, [this, hit, mode = mode] { setInterpolation(hit.key, mode); });
    }
    menu.addSection(tr("Tangents"));
    const std::pair<KeyframeTangents, QString> kinds[] = {{KeyframeTangents::Auto, tr("Auto")},
                                                          {KeyframeTangents::Linear, tr("Linear")},
                                                          {KeyframeTangents::Flat, tr("Flat")},
                                                          {KeyframeTangents::Aligned, tr("Aligned")},
                                                          {KeyframeTangents::Broken, tr("Broken")}};
    for (const auto& [kind, label] : kinds) {
        entry(label, key.tangents == kind, [this, hit, kind = kind] { setTangents(hit.key, kind); });
    }
    menu.addSeparator();
    QObject::connect(menu.addAction(tr("Delete Key")), &QAction::triggered, &menu,
                     [this, hit] { removeKey(hit.key); });
    menu.exec(event->globalPos());
}

void KeyframeCurveEditor::setInterpolation(std::size_t index, KeyframeInterpolation interpolation) {
    if (index < track_.keys().size()) {
        Keyframe key = track_.keys()[index];
        key.interpolation = interpolation;
        KeyframeTrack next = track_;
        next.set(key);
        report(std::move(next));
    }
}

void KeyframeCurveEditor::setTangents(std::size_t index, KeyframeTangents tangents) {
    if (index >= track_.keys().size()) {
        return;
    }
    KeyframeTrack next = track_;
    Keyframe key = track_.keys()[index];
    // Setting by hand starts from the slopes shown.
    const KeyframeTrack::Slopes slopes = track_.slopesOf(index);
    key.tangents = tangents;
    key.inSlope = key.outSlope = 0.0F;
    if (tangents == KeyframeTangents::Aligned) {
        key.inSlope = key.outSlope = static_cast<float>((slopes.in + slopes.out) * 0.5);
    } else if (tangents == KeyframeTangents::Broken) {
        key.inSlope = static_cast<float>(slopes.in);
        key.outSlope = static_cast<float>(slopes.out);
    }
    // Tangents act on Bezier segments: both sides of the key become one.
    key.interpolation = KeyframeInterpolation::Bezier;
    next.set(key);
    if (index > 0) {
        Keyframe before = track_.keys()[index - 1];
        before.interpolation = KeyframeInterpolation::Bezier;
        next.set(before);
    }
    report(std::move(next));
}

void KeyframeCurveEditor::removeKey(std::size_t index) {
    if (index < track_.keys().size()) {
        KeyframeTrack next = track_;
        next.remove(track_.keys()[index].frame);
        report(std::move(next));
    }
}

void KeyframeCurveEditor::report(KeyframeTrack track) {
    if (track == track_) {
        return;
    }
    track_ = track;
    fitValues();
    update();
    if (changedHandler_) {
        changedHandler_(track);
    }
}
