#include "ScrollPanel.h"

#include "App/Theme/UiMetrics.h"

#include <QCoreApplication>
#include <QEvent>
#include <QScrollBar>

#include <algorithm>

ScrollPanel::ScrollPanel(Kind kind, QWidget* content, QWidget* parent) : QScrollArea(parent), kind_(kind) {
    setFrameShape(QFrame::NoFrame);
    setWidgetResizable(true);
    if (kind == Kind::Row) {
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    } else if (kind == Kind::Column) {
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    }
    UiMetrics::enforceNoOverlap(*content);
    setWidget(content);
}

QSize ScrollPanel::needs() const {
    // A splitter asks while the content is still on its way in.
    if (!widget()) {
        return {0, 0};
    }
    return widget()->minimumSizeHint().expandedTo(widget()->minimumSize());
}

int ScrollPanel::barHeight() const {
    return kind_ == Kind::Row && width() < needs().width() ? horizontalScrollBar()->sizeHint().height() : 0;
}

int ScrollPanel::barWidth() const {
    return kind_ == Kind::Column ? verticalScrollBar()->sizeHint().width() : 0;
}

QSize ScrollPanel::sizeHint() const {
    if (!widget()) {
        return {0, 0};
    }
    QSize content = widget()->sizeHint().expandedTo(needs());
    if (const QLayout* const layout = widget()->layout(); layout && layout->hasHeightForWidth()) {
        content.setHeight(std::max(content.height(), widget()->heightForWidth(content.width())));
    }
    return {content.width() + barWidth(), content.height() + barHeight()};
}

QSize ScrollPanel::minimumSizeHint() const {
    const QSize content = needs();
    if (kind_ == Kind::Row) {
        return {std::min(content.width(), UiMetrics::scaled(font(), UiMetrics::RowWidth)),
                content.height() + barHeight()};
    }
    return {kind_ == Kind::Column ? content.width() + barWidth()
                                  : std::min(content.width(), UiMetrics::scaled(font(), UiMetrics::PanelWidth)),
            std::min(content.height(), UiMetrics::scaled(font(), UiMetrics::PanelHeight))};
}

void ScrollPanel::follow() {
    const QSize hint = sizeHint();
    const QSize minimum = minimumSizeHint();
    if (hint != shownHint_ || minimum != shownMinimum_) {
        shownHint_ = hint;
        shownMinimum_ = minimum;
        updateGeometry();
    }
}

bool ScrollPanel::event(QEvent* event) {
    const bool handled = QScrollArea::event(event);
    if (widget() && (event->type() == QEvent::LayoutRequest || event->type() == QEvent::FontChange ||
                     event->type() == QEvent::StyleChange)) {
        follow();
    }
    return handled;
}

void ScrollPanel::resizeEvent(QResizeEvent* event) {
    QScrollArea::resizeEvent(event);
    follow(); // the bar of a row came or went
}

void ScrollPanel::showEvent(QShowEvent* event) {
    QScrollArea::showEvent(event);
    // Hidden widgets get no layout requests: what changed meanwhile (another clip
    // name) is measured now, the content first.
    if (widget()) {
        QEvent changed(QEvent::LayoutRequest);
        QCoreApplication::sendEvent(widget(), &changed);
        if (QLayout* const layout = widget()->layout()) {
            layout->invalidate();
            layout->activate(); // places everything in the size it has now
        }
    }
    follow();
}
