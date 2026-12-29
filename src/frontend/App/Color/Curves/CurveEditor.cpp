#include "CurveEditor.h"

#include "App/Theme/UiMetrics.h"

#include <QKeyEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <cmath>

namespace {

constexpr double PointRadius = 4.5;
constexpr double GrabRadius = 10.0;
constexpr float Nudge = 1.0F / 256.0F;

QColor traceColour(GradeCurveKind kind) {
    switch (kind) {
    case GradeCurveKind::Red: return {235, 86, 86};
    case GradeCurveKind::Green: return {92, 200, 110};
    case GradeCurveKind::Blue: return {96, 146, 245};
    default: return {232, 232, 232};
    }
}

// The scale of a curve that is not one of tones, as colours.
QLinearGradient scaleOf(GradeCurveKind kind, const QRectF& area) {
    QLinearGradient gradient(area.topLeft(), area.topRight());
    if (GradeCurves::isPeriodic(kind)) {
        for (int step = 0; step <= 12; ++step) {
            gradient.setColorAt(step / 12.0, QColor::fromHsvF(static_cast<float>(step % 12) / 12.0F, 0.65F, 0.75F));
        }
    } else if (kind == GradeCurveKind::LumaSaturation) {
        gradient.setColorAt(0.0, QColor(16, 16, 16));
        gradient.setColorAt(1.0, QColor(190, 190, 190));
    } else {
        gradient.setColorAt(0.0, QColor(110, 110, 110));
        gradient.setColorAt(1.0, QColor(200, 60, 60));
    }
    return gradient;
}

} // namespace

CurveEditor::CurveEditor(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("gradeCurveEditor"));
    setFocusPolicy(Qt::ClickFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void CurveEditor::setCurves(const GradeCurves& curves) {
    curves_ = curves;
    selected_ = selected_ < static_cast<int>(curves_.points(kind_).size()) ? selected_ : -1;
    update();
}

void CurveEditor::setKind(GradeCurveKind kind) {
    kind_ = kind;
    selected_ = -1;
    dragging_ = false;
    update();
}

QSize CurveEditor::sizeHint() const { return {UiMetrics::scaled(font(), 24.0), UiMetrics::scaled(font(), 14.0)}; }
QSize CurveEditor::minimumSizeHint() const { return {UiMetrics::scaled(font(), 12.0), UiMetrics::scaled(font(), 8.0)}; }

QRectF CurveEditor::area() const {
    const double margin = GrabRadius * 0.6;
    return QRectF(rect()).adjusted(margin, margin, -margin, -margin);
}

QPointF CurveEditor::positionOf(const GradeCurves::Point& point) const {
    const QRectF a = area();
    return {a.left() + static_cast<double>(point.x) * a.width(), a.bottom() - static_cast<double>(point.y) * a.height()};
}

GradeCurves::Point CurveEditor::pointAt(const QPointF& position) const {
    const QRectF a = area();
    return {static_cast<float>((position.x() - a.left()) / a.width()), static_cast<float>((a.bottom() - position.y()) / a.height())};
}

int CurveEditor::hit(const QPointF& position) const {
    const GradeCurves::Points& points = curves_.points(kind_);
    int nearest = -1;
    double best = GrabRadius;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const QPointF away = positionOf(points[i]) - position;
        if (const double distance = std::hypot(away.x(), away.y()); distance <= best) {
            best = distance;
            nearest = static_cast<int>(i);
        }
    }
    return nearest;
}

void CurveEditor::report(GradeCurves curves) {
    if (curves == curves_) {
        return;
    }
    curves_ = std::move(curves);
    update();
    if (changed_) {
        changed_(GradeCurves(curves_)); // may come back through setCurves()
    }
}

void CurveEditor::removePoint(int point) {
    GradeCurves curves = curves_;
    if (curves.remove(kind_, point)) {
        selected_ = -1;
        dragging_ = false;
        report(std::move(curves));
    }
}

void CurveEditor::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    const QRectF a = area();
    const bool enabled = isEnabled();
    painter.fillRect(a, palette().color(QPalette::Base));
    if (!GradeCurves::isTone(kind_)) {
        painter.setOpacity(enabled ? 0.45 : 0.15);
        painter.fillRect(a, scaleOf(kind_, a));
        painter.setOpacity(1.0);
    }
    QColor grid = palette().color(QPalette::Mid);
    grid.setAlpha(150);
    painter.setPen(QPen(grid, 1.0));
    for (int line = 0; line <= 4; ++line) {
        const double share = line / 4.0;
        painter.drawLine(QPointF(a.left() + share * a.width(), a.top()), QPointF(a.left() + share * a.width(), a.bottom()));
        painter.drawLine(QPointF(a.left(), a.top() + share * a.height()), QPointF(a.right(), a.top() + share * a.height()));
    }
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(grid, 1.0, Qt::DashLine));
    painter.drawLine(positionOf({0.0F, GradeCurves::neutral(kind_, 0.0F)}), positionOf({1.0F, GradeCurves::neutral(kind_, 1.0F)}));

    const std::vector<GradeCurves::Point> curve = curves_.sampled(kind_, std::max(2, static_cast<int>(a.width() / 2.0)));
    QPainterPath path;
    for (std::size_t i = 0; i < curve.size(); ++i) {
        const QPointF at = positionOf({curve[i].x, std::clamp(curve[i].y, 0.0F, 1.0F)});
        i == 0 ? path.moveTo(at) : path.lineTo(at);
    }
    const QColor colour = enabled ? traceColour(kind_) : palette().color(QPalette::Disabled, QPalette::Text);
    painter.setPen(QPen(QColor(0, 0, 0, 150), 3.5));
    painter.drawPath(path);
    painter.setPen(QPen(colour, 1.75));
    painter.drawPath(path);
    const GradeCurves::Points& points = curves_.points(kind_);
    for (std::size_t i = 0; i < points.size(); ++i) {
        painter.setPen(QPen(QColor(15, 15, 15), 1.0));
        painter.setBrush(static_cast<int>(i) == selected_ ? QColor(255, 196, 64) : colour);
        painter.drawEllipse(positionOf(points[i]), PointRadius, PointRadius);
    }
}

void CurveEditor::mousePressEvent(QMouseEvent* event) {
    const int point = hit(event->position());
    if (event->button() == Qt::RightButton) {
        removePoint(point);
        return;
    }
    if (event->button() != Qt::LeftButton) {
        return;
    }
    selected_ = point;
    if (point < 0) {
        GradeCurves curves = curves_;
        const GradeCurves::Point at = pointAt(event->position());
        selected_ = curves.insert(kind_, {std::clamp(at.x, 0.0F, 1.0F), at.y});
        report(std::move(curves));
    }
    dragging_ = selected_ >= 0;
    update();
}

void CurveEditor::mouseMoveEvent(QMouseEvent* event) {
    if (dragging_ && (event->buttons() & Qt::LeftButton)) {
        GradeCurves curves = curves_;
        curves.move(kind_, selected_, pointAt(event->position()));
        report(std::move(curves));
    }
}

void CurveEditor::mouseReleaseEvent(QMouseEvent*) { dragging_ = false; }

void CurveEditor::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        removePoint(hit(event->position()));
    }
}

void CurveEditor::keyPressEvent(QKeyEvent* event) {
    if (selected_ < 0) {
        QWidget::keyPressEvent(event);
        return;
    }
    GradeCurves::Point to = curves_.points(kind_)[static_cast<std::size_t>(selected_)];
    const float step = event->modifiers() & Qt::ShiftModifier ? 8.0F * Nudge : Nudge;
    switch (event->key()) {
    case Qt::Key_Left: to.x -= step; break;
    case Qt::Key_Right: to.x += step; break;
    case Qt::Key_Up: to.y += step; break;
    case Qt::Key_Down: to.y -= step; break;
    case Qt::Key_Delete:
    case Qt::Key_Backspace: removePoint(selected_); return;
    default: QWidget::keyPressEvent(event); return;
    }
    GradeCurves curves = curves_;
    curves.move(kind_, selected_, to);
    report(std::move(curves));
}
