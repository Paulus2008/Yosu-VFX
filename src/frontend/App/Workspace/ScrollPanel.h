#pragma once

#include <QScrollArea>

// Small outside, complete inside: the content keeps the size its texts and
// controls need, the panel may be narrower and then scrolls. Splitters, docks
// and the main window see only the small outer minimum, so growing content
// (more tracks, a longer name, a larger font) never pushes the window open.
//
//   Panel  scrolls both ways (docks, workspace pages, dialog pages)
//   Row    scrolls sideways and is always as high as its content (tool bars,
//          the channel strips of the mixer)
//   Column scrolls up and down and is always as wide as its content (the
//          speakers of the mixer)
class ScrollPanel final : public QScrollArea {
public:
    enum class Kind { Panel, Row, Column };

    // Takes ownership of `content`, whose layout has to be set already.
    ScrollPanel(Kind kind, QWidget* content, QWidget* parent = nullptr);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    bool event(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    // The smallest size of the content without overlaps.
    QSize needs() const;
    // Height of the scroll bar of a row, while it is shown.
    int barHeight() const;
    // Width of the scroll bar of a column, always kept free: its height alone
    // must not change its width.
    int barWidth() const;
    // Tells the parent's layout when the outer sizes changed.
    void follow();

    Kind kind_;
    QSize shownHint_;
    QSize shownMinimum_;
};
