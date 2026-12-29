#include "MatchDelegate.h"

#include <QApplication>
#include <QPainter>
#include <QStyle>
#include <QTextLayout>

#include <climits>
#include <utility>

namespace {

const QColor MatchText(255, 255, 255);
const QColor MatchBack(49, 119, 190, 150);
const QColor SelectedMatchBack(255, 255, 255, 80);
const QColor WordText(140, 144, 152);
const QString WordGap = QStringLiteral("   ");

} // namespace

void MatchDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const {
    const auto letters = index.data(LettersRole).value<QList<int>>();
    const QString word = index.data(WordRole).toString();
    if (letters.isEmpty() && word.isEmpty()) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }
    QStyleOptionViewItem item = option;
    initStyleOption(&item, index);
    const QStyle* style = item.widget ? item.widget->style() : QApplication::style();
    const int margin = style->pixelMetric(QStyle::PM_FocusFrameHMargin, &item, item.widget) + 1;
    const QRect area = style->subElementRect(QStyle::SE_ItemViewItemText, &item, item.widget)
                           .adjusted(margin, 0, 0, 0)
                           .intersected(item.rect);
    const QString name = std::exchange(item.text, QString());
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, item.widget);

    const bool selected = item.state.testFlag(QStyle::State_Selected);
    QList<QTextLayout::FormatRange> formats;
    for (const int at : letters) {
        if (!formats.isEmpty() && formats.back().start + formats.back().length == at) {
            ++formats.back().length;
            continue;
        }
        QTextLayout::FormatRange range;
        range.start = at;
        range.length = 1;
        range.format.setForeground(MatchText);
        range.format.setBackground(selected ? SelectedMatchBack : MatchBack);
        formats.push_back(range);
    }
    QString text = name;
    if (!word.isEmpty()) {
        QTextLayout::FormatRange range;
        text += WordGap + word;
        range.start = static_cast<int>(name.size());
        range.length = static_cast<int>(text.size() - name.size());
        range.format.setForeground(selected ? MatchText : WordText);
        formats.push_back(range);
    }
    QTextLayout layout(text, item.font);
    layout.setFormats(formats);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    line.setLineWidth(INT_MAX / 256);
    layout.endLayout();
    painter->save();
    painter->setClipRect(area);
    painter->setPen(item.palette.color(selected ? QPalette::HighlightedText : QPalette::Text));
    layout.draw(painter, QPointF(area.left(), area.top() + (area.height() - line.height()) / 2.0));
    painter->restore();
}

// With the word beside the name, so that a column as wide as its contents shows it.
QSize MatchDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const {
    QSize size = QStyledItemDelegate::sizeHint(option, index);
    if (const QString word = index.data(WordRole).toString(); !word.isEmpty()) {
        size.rwidth() += option.fontMetrics.horizontalAdvance(WordGap + word);
    }
    return size;
}
