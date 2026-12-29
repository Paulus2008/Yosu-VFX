#pragma once

#include <QAbstractScrollArea>

#include <functional>
#include <utility>

// The scroll bars around the timeline canvas. The canvas is as large as the
// window and never moves: it draws the part the bars point to. So a timeline
// may be longer than a widget can be (four hours at 160 px a frame are 55
// million pixels), and nothing off screen costs memory.
class TimelineView final : public QAbstractScrollArea {
public:
    TimelineView(QWidget* canvas, QWidget* parent);

    // The user moved a bar.
    void setScrolledHandler(std::function<void(const QPoint&)> scrolled) { scrolled_ = std::move(scrolled); }
    // What there is and where the canvas is; tells nobody.
    void showPart(const QSize& content, const QPoint& position);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void scrollContentsBy(int dx, int dy) override;

private:
    QWidget* canvas_ = nullptr;
    std::function<void(const QPoint&)> scrolled_;
    bool showing_ = false;
};
