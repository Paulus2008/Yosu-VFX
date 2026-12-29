#pragma once

#include "backend/Effects/Channels/ChannelRouting.h"

#include <QWidget>

#include <functional>

// The matrix of a Shuffle: a row for each output channel, a column for each
// input channel and the constants 0 and 1. One widget for all 80 crossings: a
// click connects, dragging down connects row by row, the arrow keys and Space
// do the same.
class RoutingMatrix final : public QWidget {
public:
    using ChangedHandler = std::function<void(int output, int source)>;

    explicit RoutingMatrix(QWidget* parent = nullptr);

    void setRouting(const ChannelRouting::Shuffle& routing);
    void setChangedHandler(ChangedHandler handler) { changedHandler_ = std::move(handler); }
    QRect cellRect(int output, int source) const;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    void measure();
    void connectAt(const QPoint& point);
    void route(int output, int source);

    ChannelRouting::Shuffle routing_;
    ChangedHandler changedHandler_;
    int cell_ = 0;
    int gap_ = 0;   // between the two layers and before the constants
    int names_ = 0; // width of the row names
    int column_ = 0;
    int row_ = 0;
    int dragged_ = -1; // the column a drag stays in
};
