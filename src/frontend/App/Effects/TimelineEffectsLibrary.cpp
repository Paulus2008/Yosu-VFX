#include "TimelineEffectsLibrary.h"

#include "App/Timeline/TimelineEffectRules.h"
#include "App/Workspace/SideRail.h"
#include "backend/Effects/Templates/StackTemplates.h"

#include <QHBoxLayout>
#include <QIcon>
#include <QListWidget>
#include <QMimeData>
#include <QStackedWidget>

#include <vector>

namespace {

constexpr int EffectIdRole = Qt::UserRole;
constexpr int MimeTypeRole = Qt::UserRole + 1;

// A list whose entries with an effect id can be dragged onto the timeline:
// transitions onto clip edges (TimelineEffectMimeType), titles and templates
// (TimelineTemplateMimeType) onto a video track or into the node graph, the Composition
// tool onto a video track as a composition clip (TimelineCompositionMimeType).
// An entry without an id is a heading.
class EffectEntryList final : public QListWidget {
public:
    explicit EffectEntryList(QWidget* parent) : QListWidget(parent) {}

protected:
    QStringList mimeTypes() const override {
        return {QLatin1String(TimelineEffectMimeType),
                QLatin1String(TimelineTemplateMimeType), QLatin1String(TimelineCompositionMimeType)};
    }

    QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override {
        if (items.isEmpty()) {
            return nullptr;
        }
        const QString id = items.constFirst()->data(EffectIdRole).toString();
        const QString mime = items.constFirst()->data(MimeTypeRole).toString();
        if (id.isEmpty() || mime.isEmpty()) {
            return nullptr;
        }
        auto* data = new QMimeData;
        data->setData(mime, id.toUtf8());
        return data;
    }
};

struct Entry {
    QString name;
    QString effectId;
    const char* mimeType = TimelineEffectMimeType; // what is dragged
    QString toolTip = QObject::tr("Drag onto a clip edge or a cut in the timeline");
};

struct Subcategory {
    TimelineEffectsLibrary::Category category;
    const char* id;
    QString name;
    QString icon;
    std::vector<Entry> entries;
};

std::vector<Entry> transitionEntries() {
    std::vector<Entry> entries;
    for (const TimelineEffect effect :
         {TimelineEffect{TimelineEffect::Kind::FadeIn}, TimelineEffect{TimelineEffect::Kind::FadeOut}}) {
        entries.push_back({effect.name(), effect.id()});
    }
    for (const TransitionKind kind : transitionKinds) {
        const TimelineEffect effect{TimelineEffect::Kind::Transition, kind};
        entries.push_back({effect.name(), effect.id()});
    }
    return entries;
}

std::vector<Entry> templateEntries(bool titles) {
    std::vector<Entry> entries;
    StackTemplates::Group group = StackTemplates::Group::Title;
    for (const StackTemplates::Entry& each : StackTemplates::all()) {
        if (StackTemplates::isTitle(each.group) != titles) {
            continue;
        }
        if (each.group != group) {
            group = each.group;
            entries.push_back({StackTemplates::groupName(group), {}, "", {}});
        }
        entries.push_back({each.name, each.id, TimelineTemplateMimeType,
                           (each.look ? QObject::tr("%1. Drag onto a clip or into its node graph")
                                      : QObject::tr("%1. Drag onto a clip, an empty place of a video track or into the node graph")).arg(each.note)});
    }
    return entries;
}

std::vector<Subcategory> subcategories() {
    using Category = TimelineEffectsLibrary::Category;
    return {
        {Category::Transition, "transition", QObject::tr("Transition"),
         QStringLiteral(":/workspace/category-transition.svg"), transitionEntries()},
        {Category::Template, "template", QObject::tr("Template"),
         QStringLiteral(":/workspace/category-template.svg"), templateEntries(false)},
        {Category::Title, "title", QObject::tr("Title"),
         QStringLiteral(":/workspace/category-title.svg"), templateEntries(true)},
        {Category::Composition, "composition", QObject::tr("Composition"),
         QStringLiteral(":/workspace/category-composition.svg"),
         {{QObject::tr("Composition"), QLatin1String(TimelineEffectsLibrary::ToolComposition), TimelineCompositionMimeType,
           QObject::tr("Drag onto a video track for a composition clip (an empty node graph "
                       "into Media Out); double-click (or Enter) to open the compositing "
                       "workspace for the clip at the playhead")}}},
    };
}

} // namespace

TimelineEffectsLibrary::TimelineEffectsLibrary(QWidget* parent)
    : QWidget(parent), rail_(new SideRail(this)), lists_(new QStackedWidget(this)) {
    setObjectName(QStringLiteral("timelineEffectsLibrary"));
    rail_->setObjectName(QStringLiteral("timelineEffectsRail"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(rail_);
    layout->addWidget(lists_, 1);

    for (const Subcategory& sub : subcategories()) {
        auto* list = new EffectEntryList(lists_);
        list->setObjectName(QStringLiteral("timelineEffects_%1").arg(QLatin1String(sub.id)));
        list->setIconSize(QSize(18, 18));
        list->setSelectionMode(QAbstractItemView::SingleSelection);
        list->setFrameShape(QFrame::NoFrame);
        list->setDragEnabled(true);
        list->setDragDropMode(QAbstractItemView::DragOnly);
        list->setDefaultDropAction(Qt::CopyAction);
        for (const Entry& entry : sub.entries) {
            if (entry.effectId.isEmpty()) {
                auto* heading = new QListWidgetItem(entry.name, list);
                heading->setFlags(Qt::NoItemFlags);
                QFont font = list->font();
                font.setBold(true);
                heading->setFont(font);
                continue;
            }
            auto* item = new QListWidgetItem(QIcon(sub.icon), entry.name, list);
            item->setData(EffectIdRole, entry.effectId);
            item->setData(MimeTypeRole, QLatin1String(entry.mimeType));
            item->setToolTip(entry.toolTip);
        }
        if (sub.category == Category::Composition) {
            connect(list, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
                openTool(item->data(EffectIdRole).toString());
            });
        }
        lists_->addWidget(list); // stack index == Category value
        rail_->addEntry(static_cast<int>(sub.category), sub.icon, sub.name,
                        QStringLiteral("timelineEffectsCategory_%1").arg(QLatin1String(sub.id)));
    }
    rail_->setHandler([this](int id) { showCategory(static_cast<Category>(id)); });
    showCategory(Category::Transition);
}

void TimelineEffectsLibrary::showCategory(Category category) {
    category_ = category;
    rail_->setCurrent(static_cast<int>(category));
    lists_->setCurrentIndex(static_cast<int>(category));
}

QListWidget* TimelineEffectsLibrary::listOf(Category category) const {
    return static_cast<QListWidget*>(lists_->widget(static_cast<int>(category)));
}

int TimelineEffectsLibrary::entryCount(Category category) const {
    const QListWidget* list = listOf(category);
    int count = 0;
    for (int row = 0; row < list->count(); ++row) {
        count += list->item(row)->flags().testFlag(Qt::ItemIsSelectable) ? 1 : 0;
    }
    return count;
}

void TimelineEffectsLibrary::setOpenHandler(OpenHandler handler) {
    openHandler_ = std::move(handler);
}

void TimelineEffectsLibrary::openTool(const QString& toolId) {
    if (openHandler_ && !toolId.isEmpty()) {
        openHandler_(toolId);
    }
}
