#pragma once

#include <QStyledItemDelegate>

// Marks the letters by which a search found an entry, and shows the word that matched
// instead of the name; entries without a match role look as always. With it, how the
// search fields look that use it.
class MatchDelegate final : public QStyledItemDelegate {
public:
    enum Role {
        LettersRole = Qt::UserRole + 2, // QList<int>: positions in the name that matched
        WordRole = Qt::UserRole + 3     // the search word that matched instead of the name
    };
    static constexpr const char* NothingField = "border-color: #e0b060;";
    static constexpr const char* NothingText = "color: #e0b060;";
    static constexpr const char* StatusText = "color: #9aa3ad;";

    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
};
