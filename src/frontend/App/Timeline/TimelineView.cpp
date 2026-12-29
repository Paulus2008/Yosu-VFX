#include "TimelineView.h"

#include <QResizeEvent>
#include <QScrollBar>

#include <algorithm>

TimelineView::TimelineView(QWidget* canvas, QWidget* parent) : QAbstractScrollArea(parent), canvas_(canvas) {
    canvas_->setParent(viewport());
    canvas_->move(0, 0);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
}

void TimelineView::showPart(const QSize& content, const QPoint& position) {
    showing_ = true;
    const auto set = [](QScrollBar* bar, int length, int page, int value) {
        bar->setPageStep(page);
        bar->setSingleStep(std::max(1, page / 20));
        bar->setRange(0, std::max(0, length - page));
        bar->setValue(value);
    };
    set(horizontalScrollBar(), content.width(), viewport()->width(), position.x());
    set(verticalScrollBar(), content.height(), viewport()->height(), position.y());
    showing_ = false;
}

void TimelineView::resizeEvent(QResizeEvent*) {
    canvas_->resize(viewport()->size());
}

void TimelineView::scrollContentsBy(int, int) {
    if (!showing_ && scrolled_) {
        scrolled_({horizontalScrollBar()->value(), verticalScrollBar()->value()});
    }
}
