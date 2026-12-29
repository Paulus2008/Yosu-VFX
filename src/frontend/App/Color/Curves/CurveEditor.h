#pragma once

#include "backend/Effects/Grading/GradeCurves.h"

#include <QWidget>

#include <functional>

// One curve of a stage over its scale: the grid, for hue and saturation the colours
// they mean, the curve and its points. A press on the empty area adds a point and
// drags it, a press on a point drags it, a double or right click removes it; the
// arrow keys nudge the last one, Delete removes it.
class CurveEditor final : public QWidget {
public:
    using ChangedHandler = std::function<void(const GradeCurves&)>;

    explicit CurveEditor(QWidget* parent = nullptr);

    void setCurves(const GradeCurves& curves);
    void setKind(GradeCurveKind kind);
    GradeCurveKind kind() const { return kind_; }
    void setChangedHandler(ChangedHandler handler) { changed_ = std::move(handler); }

    // Where a place of the scale is drawn (tests).
    QPointF positionOf(const GradeCurves::Point& point) const;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    QRectF area() const;
    GradeCurves::Point pointAt(const QPointF& position) const;
    int hit(const QPointF& position) const;
    void report(GradeCurves curves);
    void removePoint(int point);

    GradeCurves curves_;
    GradeCurveKind kind_ = GradeCurveKind::Luma;
    int selected_ = -1;
    bool dragging_ = false;
    ChangedHandler changed_;
};
