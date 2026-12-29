#pragma once

#include "backend/Simulation/LifeCurves.h"

#include <QWidget>

#include <functional>

// What the panel tells of its handles: which one is selected, and whether the user let
// go of it (only then it is an edit).
using LifeEdit = std::function<void(int selected, bool done)>;

// One curve over the life (0 birth, 1 death) with its keys. Works on the curves of the
// panel, which outlive it.
class LifeCurvePlot final : public QWidget {
public:
    LifeCurvePlot(LifeCurves& curves, LifeEdit edited, QWidget* parent);
    void show(LifeCurves::Track track, int selected);
    // Where a value lies (tests); in widget coordinates.
    QPointF pointOf(float at, float value) const;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    QRectF area() const;
    int keyAt(const QPointF& point) const;
    void fitRange();

    LifeCurves& curves_;
    LifeEdit edited_;
    LifeCurves::Track track_ = LifeCurves::Scale;
    int selected_ = -1;
    bool dragging_ = false;
    float low_ = 0.0F; // of the values shown; stays while a key is dragged
    float high_ = 1.0F;
};

// The colour ramp with its stops below.
class LifeRampBar final : public QWidget {
public:
    LifeRampBar(LifeCurves& curves, LifeEdit edited, QWidget* parent);
    void show(int selected);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    QRectF area() const;
    int stopAt(const QPointF& point) const;

    LifeCurves& curves_;
    LifeEdit edited_;
    int selected_ = -1;
    bool dragging_ = false;
};
