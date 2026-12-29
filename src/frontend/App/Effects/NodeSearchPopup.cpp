#include "NodeSearchPopup.h"

#include "NodeUsage.h"

#include "App/Theme/UiMetrics.h"

#include "backend/Effects/Catalog/EffectCatalog.h"

#include <QGuiApplication>
#include <QIcon>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QScreen>
#include <QScrollBar>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {
constexpr int VisibleRows = 10;
constexpr double RowLines = 1.5; // row height in line heights

QString entryText(const EffectDefinition& effect) {
    return QStringLiteral("%1   ·   %2").arg(effect.name(), effectCategoryName(effect.category()));
}
} // namespace

NodeSearchPopup::NodeSearchPopup(QWidget* parent)
    : QFrame(parent, Qt::Popup), field_(new QLineEdit(this)), list_(new QListWidget(this)) {
    setObjectName(QStringLiteral("nodeSearch"));
    setStyleSheet(QStringLiteral(
        "#nodeSearch { background-color: #252a32; border: 1px solid #5aa9e6; }"
        "#nodeSearch QLineEdit { background-color: #1d2126; color: #ffffff; border: 0; padding: 6px; }"
        "#nodeSearch QListWidget { background-color: #252a32; color: #e3e7ec; border: 0; }"
        "#nodeSearch QListWidget::item:selected { background-color: #2f4b69; color: #ffffff; }"));
    field_->setObjectName(QStringLiteral("nodeSearchField"));
    field_->setPlaceholderText(tr("Search nodes (name, tag, mrg, ibk …)"));
    field_->installEventFilter(this);
    list_->setObjectName(QStringLiteral("nodeSearchList"));
    list_->setFocusPolicy(Qt::NoFocus); // typing goes on in the field
    list_->setUniformItemSizes(true);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(1, 1, 1, 1);
    layout->setSpacing(0);
    layout->addWidget(field_);
    layout->addWidget(list_);
    connect(field_, &QLineEdit::textChanged, this, [this] { refresh(); });
    connect(list_, &QListWidget::itemClicked, this, [this] { pick(); });
}

void NodeSearchPopup::open(const QPoint& globalPosition, PickHandler handler) {
    handler_ = std::move(handler);
    usage_ = NodeUsage::load();
    field_->clear();
    refresh();
    fitToCatalog();
    QPoint corner = globalPosition;
    const QScreen* screen = QGuiApplication::screenAt(globalPosition);
    if (screen || (screen = QGuiApplication::primaryScreen())) {
        const QRect area = screen->availableGeometry();
        corner.setX(std::clamp(corner.x(), area.left(), std::max(area.left(), area.right() - width())));
        corner.setY(std::clamp(corner.y(), area.top(), std::max(area.top(), area.bottom() - height())));
    }
    QFrame::move(corner);
    show();
    field_->setFocus(Qt::PopupFocusReason);
}

void NodeSearchPopup::fitToCatalog() {
    int longest = UiMetrics::textWidth(field_->font(), field_->placeholderText());
    for (const EffectCategory category : effectCategories()) {
        for (const EffectDefinition* effect : EffectCatalog::instance().inCategory(category)) {
            longest = std::max(longest, UiMetrics::textWidth(list_->font(), entryText(*effect)));
        }
    }
    setFixedSize(longest + list_->iconSize().width() + list_->verticalScrollBar()->sizeHint().width() +
                     UiMetrics::scaled(font(), 2.5),
                 field_->sizeHint().height() + VisibleRows * UiMetrics::scaled(list_->font(), RowLines) + 4);
}

void NodeSearchPopup::refresh() {
    list_->clear();
    const int rowHeight = UiMetrics::scaled(list_->font(), RowLines);
    for (const NodeSearch::Match& match : NodeSearch::instance().find(field_->text(), usage_, 40)) {
        const EffectDefinition& effect = *match.effect;
        auto* item = new QListWidgetItem(
            QIcon(QStringLiteral(":/workspace/category-%1.svg").arg(effectCategoryId(effect.category()))),
            entryText(effect), list_);
        item->setData(Qt::UserRole, effect.id());
        item->setSizeHint(QSize(0, rowHeight));
    }
    list_->setCurrentRow(0);
}

void NodeSearchPopup::step(int rows) {
    if (list_->count() > 0) {
        list_->setCurrentRow(std::clamp(list_->currentRow() + rows, 0, list_->count() - 1));
    }
}

void NodeSearchPopup::pick() {
    const QListWidgetItem* item = list_->currentItem();
    if (!item) {
        return; // nothing matches: the field stays open
    }
    const QString id = item->data(Qt::UserRole).toString();
    // Closed first: the handler rebuilds the graph below it.
    hide();
    if (const PickHandler handler = std::exchange(handler_, nullptr)) {
        handler(id);
    }
}

bool NodeSearchPopup::eventFilter(QObject* watched, QEvent* event) {
    if (watched == field_ && event->type() == QEvent::KeyPress) {
        switch (static_cast<QKeyEvent*>(event)->key()) {
        case Qt::Key_Down: step(1); return true;
        case Qt::Key_Up: step(-1); return true;
        case Qt::Key_PageDown: step(VisibleRows); return true;
        case Qt::Key_PageUp: step(-VisibleRows); return true;
        case Qt::Key_Return:
        case Qt::Key_Enter: pick(); return true;
        case Qt::Key_Tab:
        case Qt::Key_Escape: hide(); return true;
        default: break;
        }
    }
    return QFrame::eventFilter(watched, event);
}
