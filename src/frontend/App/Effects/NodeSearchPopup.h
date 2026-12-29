#pragma once

#include "backend/Effects/Catalog/NodeSearch.h"

#include <QFrame>
#include <QPoint>
#include <QString>

#include <functional>

class QLineEdit;
class QListWidget;

// The floating node search (Tab): a text field and the ranked nodes
// (NodeSearch) at the mouse cursor. The first hit is selected; Up / Down
// move, Enter or a click picks, Esc or a click elsewhere closes.
class NodeSearchPopup final : public QFrame {
public:
    using PickHandler = std::function<void(const QString& effectId)>;

    explicit NodeSearchPopup(QWidget* parent);

    // Empties the field and shows the popup at `globalPosition`, moved onto
    // its screen where needed.
    void open(const QPoint& globalPosition, PickHandler handler);

    QLineEdit* field() const noexcept { return field_; }
    QListWidget* list() const noexcept { return list_; }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void refresh();
    // As wide as the longest entry of the catalog.
    void fitToCatalog();
    void pick();
    void step(int rows);

    QLineEdit* field_ = nullptr;
    QListWidget* list_ = nullptr;
    NodeSearch::Usage usage_;
    PickHandler handler_;
};
