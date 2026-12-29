#include "NodeLibraryPanel.h"

#include "EffectNodeGraph.h"
#include "NodeUsage.h"

#include "../Theme/MatchDelegate.h"

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Catalog/NodeSearch.h"

#include <QAction>
#include <QHeaderView>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

#include <algorithm>
#include <climits>
#include <cstddef>
#include <utility>
#include <vector>

namespace {

constexpr int EffectIdRole = Qt::UserRole + 1;

QIcon categoryIcon(EffectCategory category) {
    return QIcon(QStringLiteral(":/workspace/category-%1.svg").arg(effectCategoryId(category)));
}

// Entries drag their node id into the graph.
class LibraryTree final : public QTreeWidget {
public:
    explicit LibraryTree(QWidget* parent) : QTreeWidget(parent) {
        setDragEnabled(true);
        setDragDropMode(QAbstractItemView::DragOnly);
        setDefaultDropAction(Qt::CopyAction);
        setSelectionMode(QAbstractItemView::SingleSelection);
    }

protected:
    QStringList mimeTypes() const override { return {QLatin1String(EffectNodeGraph::EffectMimeType)}; }
    QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override {
        const QString id = items.isEmpty() ? QString() : items.first()->data(0, EffectIdRole).toString();
        if (id.isEmpty()) {
            return nullptr;
        }
        auto* data = new QMimeData;
        data->setData(QLatin1String(EffectNodeGraph::EffectMimeType), id.toUtf8());
        data->setText(items.first()->text(0));
        return data;
    }
};

} // namespace

NodeLibraryPanel::NodeLibraryPanel(QWidget* parent)
    : QWidget(parent), field_(new QLineEdit(this)), status_(new QLabel(this)), tree_(new LibraryTree(this)) {
    field_->setObjectName(QStringLiteral("librarySearch"));
    field_->setPlaceholderText(tr("Search nodes …"));
    field_->setToolTip(tr("Name, category or a word like greenscreen, mrg or ibk. Enter adds the marked node, "
                          "Up / Down choose another one, Esc shows all."));
    field_->setClearButtonEnabled(true);
    field_->addAction(QIcon(QStringLiteral(":/workspace/search.svg")), QLineEdit::LeadingPosition);
    field_->installEventFilter(this);
    status_->setObjectName(QStringLiteral("librarySearchStatus"));
    status_->setWordWrap(true);
    status_->setContentsMargins(4, 0, 4, 0);
    status_->hide();
    tree_->setObjectName(QStringLiteral("effectLibrary"));
    tree_->setHeaderHidden(true);
    // As wide as its longest name; a narrower panel scrolls.
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    tree_->setIconSize(QSize(18, 18));
    tree_->setItemDelegate(new MatchDelegate(tree_));
    fill();
    tree_->expandAll();

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    layout->addWidget(field_);
    layout->addWidget(status_);
    layout->addWidget(tree_, 1);
    connect(field_, &QLineEdit::textChanged, this, [this](const QString& text) { filter(text.trimmed()); });
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this] {
        if (picked_ && !currentEffect().isEmpty()) {
            picked_();
        }
    });
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this] {
        if (currentChanged_) {
            currentChanged_();
        }
    });
}

void NodeLibraryPanel::reload() {
    const QSignalBlocker blocker(tree_);
    tree_->clear();
    folded_.clear();
    fill();
    filter(field_->text());
}

void NodeLibraryPanel::fill() {
    for (const EffectCategory category : effectCategories()) {
        if (category == EffectCategory::Transition) {
            continue;
        }
        if (EffectCatalog::instance().inCategory(category).empty()) {
            continue; // no plugins
        }
        const QIcon icon = categoryIcon(category);
        auto* group = new QTreeWidgetItem(tree_, {effectCategoryName(category)});
        group->setIcon(0, icon);
        group->setFlags(Qt::ItemIsEnabled);
        // Subcategories (EffectDefinition::group, e.g. 3D > Mesh / Light /
        // Camera / General) in the order the catalog first names them.
        std::vector<QTreeWidgetItem*> subgroups;
        const auto parentOf = [&](const QString& name) -> QTreeWidgetItem* {
            if (name.isEmpty()) {
                return group;
            }
            for (QTreeWidgetItem* known : subgroups) {
                if (known->text(0) == name) {
                    return known;
                }
            }
            auto* item = new QTreeWidgetItem(group, {name});
            item->setIcon(0, icon);
            item->setFlags(Qt::ItemIsEnabled);
            subgroups.push_back(item);
            return item;
        };
        for (const EffectDefinition* effect : EffectCatalog::instance().inCategory(category)) {
            if (effect->usesMedia()) {
                continue; // media nodes come from the Media Bin
            }
            auto* item = new QTreeWidgetItem(parentOf(effect->group()), {effect->name()});
            item->setData(0, EffectIdRole, effect->id());
            item->setIcon(0, icon);
            item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled);
            const QString use = tr("Drag into the graph to add an unconnected module, or "
                                   "double-click to add it after the selected node");
            item->setToolTip(0, effect->note().isEmpty() ? use : effect->note() + QStringLiteral("\n\n") + use);
        }
    }
}

QString NodeLibraryPanel::currentEffect() const {
    const QTreeWidgetItem* item = tree_->currentItem();
    return item && !item->isHidden() ? item->data(0, EffectIdRole).toString() : QString();
}

void NodeLibraryPanel::filter(const QString& query) {
    const bool search = !query.isEmpty();
    if (search && !searching_) {
        usage_ = NodeUsage::load();
        folded_.clear();
        for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
            if ((*it)->childCount() > 0 && !(*it)->isExpanded()) {
                folded_.push_back(*it);
            }
        }
    }
    const NodeSearch& nodes = NodeSearch::instance();
    std::vector<NodeSearch::Match> matches =
        search ? nodes.find(query, usage_, INT_MAX) : std::vector<NodeSearch::Match>();
    // A filter shows what fits: scattered letters count only without better.
    if (std::any_of(matches.begin(), matches.end(), [](const NodeSearch::Match& m) { return !m.loose; })) {
        matches.erase(std::remove_if(matches.begin(), matches.end(), [](const NodeSearch::Match& m) { return m.loose; }),
                      matches.end());
    }
    QHash<QString, const EffectDefinition*> found;
    for (const NodeSearch::Match& match : matches) {
        found.insert(match.effect->id(), match.effect);
    }

    // Groups hide with their last node: they come before their children, so
    // everything is hidden first and a match shows its way up.
    QTreeWidgetItem* best = nullptr;
    tree_->setUpdatesEnabled(false);
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        QTreeWidgetItem* item = *it;
        const QString id = item->data(0, EffectIdRole).toString();
        const EffectDefinition* match = found.value(id);
        NodeSearch::Reason reason;
        if (match) {
            reason = nodes.reason(*match, query);
        }
        item->setData(0, MatchDelegate::LettersRole, QVariant::fromValue(reason.letters));
        item->setData(0, MatchDelegate::WordRole, reason.word);
        item->setHidden(search && !match);
        if (match) {
            for (QTreeWidgetItem* group = item->parent(); group; group = group->parent()) {
                group->setHidden(false);
                group->setExpanded(true);
            }
            if (match == matches.front().effect) {
                best = item;
            }
        }
    }
    if (search) {
        tree_->setCurrentItem(best);
    } else {
        for (QTreeWidgetItem* group : std::as_const(folded_)) {
            group->setExpanded(false);
        }
        folded_.clear();
    }
    tree_->setUpdatesEnabled(true);
    if (QTreeWidgetItem* current = tree_->currentItem()) {
        tree_->scrollToItem(current);
    }
    searching_ = search;
    matches_ = static_cast<int>(matches.size());
    showStatus(query);
}

void NodeLibraryPanel::showStatus(const QString& query) {
    status_->setVisible(!query.isEmpty());
    const bool none = !query.isEmpty() && matches_ == 0;
    field_->setStyleSheet(none ? QLatin1String(MatchDelegate::NothingField) : QString());
    status_->setStyleSheet(QLatin1String(none ? MatchDelegate::NothingText : MatchDelegate::StatusText));
    if (none) {
        status_->setText(tr("No node matches “%1”. Esc shows all.").arg(query.toHtmlEscaped()));
    } else if (!query.isEmpty()) {
        const QTreeWidgetItem* current = tree_->currentItem();
        status_->setText((matches_ == 1 ? tr("1 node") : tr("%1 nodes").arg(matches_)) + QStringLiteral(" · ") +
                         tr("Enter adds <b>%1</b>").arg(current ? current->text(0).toHtmlEscaped() : QString()));
    }
}

void NodeLibraryPanel::step(int direction) {
    // All nodes shown, folded groups included; past the end it goes round.
    std::vector<QTreeWidgetItem*> nodes;
    std::ptrdiff_t at = -1;
    for (QTreeWidgetItemIterator it(tree_, QTreeWidgetItemIterator::NotHidden | QTreeWidgetItemIterator::Selectable);
         *it; ++it) {
        if (*it == tree_->currentItem()) {
            at = static_cast<std::ptrdiff_t>(nodes.size());
        }
        nodes.push_back(*it);
    }
    if (nodes.empty()) {
        return;
    }
    const auto count = static_cast<std::ptrdiff_t>(nodes.size());
    at = at < 0 ? (direction > 0 ? 0 : count - 1) : (at + direction + count) % count;
    tree_->setCurrentItem(nodes[static_cast<std::size_t>(at)]);
}

bool NodeLibraryPanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == field_ && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Down || key == Qt::Key_Up) {
            step(key == Qt::Key_Down ? 1 : -1);
            if (searching_ && !currentEffect().isEmpty()) {
                showStatus(field_->text().trimmed());
            }
            return true;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            if (searching_ && picked_ && !currentEffect().isEmpty()) {
                picked_();
            }
            return true;
        }
        if (key == Qt::Key_Escape && !field_->text().isEmpty()) {
            field_->clear();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}
