#include "RotoPanel.h"

#include "App/Theme/UiMetrics.h"
#include "ShapeProperties.h"
#include "StrokeProperties.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QSignalBlocker>
#include <QToolButton>
#include <QTreeWidget>

#include <algorithm>

namespace {

constexpr int LayerRole = Qt::UserRole;     // the layer
constexpr int ItemRole = Qt::UserRole + 1;  // the shape or stroke; -1: the layer itself

QString tr(const char* text) { return QCoreApplication::translate("RotoPanel", text); }

QString layerName(const RotoDocument& document, int index) {
    const QString& name = document.layers[static_cast<std::size_t>(index)].name;
    return name.isEmpty() ? tr("Layer %1").arg(index + 1) : name;
}

QString itemName(const RotoDocument& document, bool strokes, int index) {
    const auto i = static_cast<std::size_t>(index);
    if (!strokes) {
        const QString& name = document.shapes[i].name;
        return name.isEmpty() ? tr("Shape %1").arg(index + 1) : name;
    }
    const RotoStroke& stroke = document.strokes[i];
    if (!stroke.name.isEmpty()) {
        return stroke.name;
    }
    switch (stroke.tool) {
    case RotoStroke::Tool::Erase: return tr("Erase %1").arg(index + 1);
    case RotoStroke::Tool::Clone: return tr("Clone %1").arg(index + 1);
    case RotoStroke::Tool::Reveal: return tr("Reveal %1").arg(index + 1);
    default: return tr("Paint %1").arg(index + 1);
    }
}

} // namespace

RotoPanel::RotoPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("rotoPanel"));
    const auto tool = [this](const char* name, const QString& text, const QString& tip) {
        auto* button = new QToolButton(this);
        button->setObjectName(QLatin1String(name));
        button->setText(text);
        button->setToolTip(tip);
        return button;
    };
    QToolButton* addLayer = tool("rotoAddLayer", tr("+ Layer"), tr("Add a layer; new shapes and strokes go onto the selected one"));
    addShape_ = tool("rotoAddShape", tr("+ Shape"), tr("Add a closed shape"));
    addPath_ = tool("rotoAddPath", tr("+ Open Path"), tr("Add an open path; Shift + click in the viewer continues it"));
    remove_ = tool("rotoRemove", tr("Remove"), tr("Remove the selected layer, shape or stroke"));
    tree_ = new QTreeWidget(this);
    tree_->setObjectName(QStringLiteral("rotoTree"));
    tree_->setColumnCount(2);
    tree_->setHeaderLabels({tr("Name"), tr("Tracker")});
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    tree_->setToolTip(tr("The box beside a name: seen. Tracker: moved by what is wired into the Tracker input.\nDouble-click renames."));
    tree_->setFixedHeight(UiMetrics::scaled(font(), 9.0));
    subject_ = new QLabel(this);
    subject_->setObjectName(QStringLiteral("rotoSubject"));
    subject_->setWordWrap(true);
    layerOf_ = new QComboBox(this);
    layerOf_->setObjectName(QStringLiteral("rotoLayerOf"));
    layerOf_->setToolTip(tr("The layer it lies on"));
    shape_ = new ShapeProperties(this);
    stroke_ = new StrokeProperties(this);
    help_ = new QLabel(this);
    help_->setWordWrap(true);
    help_->setStyleSheet(QStringLiteral("color: #9aa3ad;"));

    auto* grid = new QGridLayout(this);
    grid->setContentsMargins(4, 4, 4, 4);
    grid->addWidget(addShape_, 0, 0);
    grid->addWidget(addPath_, 0, 1);
    grid->addWidget(addLayer, 1, 0);
    grid->addWidget(remove_, 1, 1);
    grid->addWidget(tree_, 2, 0, 1, 3);
    grid->addWidget(subject_, 3, 0, 1, 3);
    grid->addWidget(layerOf_, 4, 0, 1, 3);
    grid->addWidget(shape_, 5, 0, 1, 3);
    grid->addWidget(stroke_, 6, 0, 1, 3);
    grid->addWidget(help_, 7, 0, 1, 3);
    grid->setColumnStretch(2, 1);

    connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* entry) {
        if (!entry) {
            return;
        }
        layer_ = entry->data(0, LayerRole).toInt();
        const int item = entry->data(0, ItemRole).toInt();
        onLayer_ = item < 0;
        if (item >= 0 || strokes()) {
            item_ = item;
            point_ = 0;
            if (item >= 0 && strokes()) {
                stroke_->setStroke(document_.strokes[static_cast<std::size_t>(item)]);
            }
        }
        refresh();
        if (handlers_.selected) {
            handlers_.selected();
        }
    });
    connect(tree_, &QTreeWidget::itemChanged, this, &RotoPanel::itemChanged);
    connect(addLayer, &QToolButton::clicked, this, [this] {
        layer_ = static_cast<int>(document_.layers.size());
        onLayer_ = true;
        edit([](RotoDocument& document, const RotoMotion&) { document.layers.emplace_back(); });
    });
    connect(addShape_, &QToolButton::clicked, this, [this] { addShape(BezierPath::ellipse(0.5F, 0.5F, 0.15F, 0.15F).shapes.front()); });
    connect(addPath_, &QToolButton::clicked, this, [this] {
        BezierShape path;
        path.closed = false;
        path.points = {{0.35F, 0.5F, 0, 0, 0.1F, -0.1F}, {0.65F, 0.5F, -0.1F, 0.1F, 0, 0}};
        addShape(std::move(path));
    });
    connect(remove_, &QToolButton::clicked, this, [this] { removeSelected(); });
    connect(layerOf_, &QComboBox::currentIndexChanged, this, [this](int layer) {
        if (item_ < 0 || layer < 0) {
            return;
        }
        layer_ = layer;
        editBound([strokes = strokes(), layer, item = static_cast<std::size_t>(item_)](RotoDocument& document) {
            (strokes ? document.strokes[item].layer : document.shapes[item].layer) = layer;
        });
    });
    shape_->setChangeHandler([this](const ShapeProperties::Change& change) {
        if (item_ >= 0 && item_ < count()) {
            editBound([change, item = static_cast<std::size_t>(item_)](RotoDocument& document) { change(document.shapes[item]); });
        }
    });
    stroke_->setChangedHandler([this](const RotoStroke& changed) {
        if (item_ < 0) {
            if (handlers_.selected) {
                handlers_.selected(); // the brush in the viewer
            }
            return;
        }
        edit([changed, item = static_cast<std::size_t>(item_)](RotoDocument& document, const RotoMotion&) {
            RotoStroke& stroke = document.strokes[item];
            RotoStroke next = changed;
            next.points = stroke.points;
            next.name = stroke.name;
            next.layer = stroke.layer;
            next.visible = stroke.visible;
            next.follow = stroke.follow;
            stroke = std::move(next);
        });
    });
}

int RotoPanel::count() const { return static_cast<int>(strokes() ? document_.strokes.size() : document_.shapes.size()); }

void RotoPanel::setRange(std::int64_t first, std::int64_t count) { shape_->setRange(first, count); }

const RotoStroke& RotoPanel::brush() const { return stroke_->stroke(); }

void RotoPanel::setBrushTool(RotoStroke::Tool tool) {
    if (item_ < 0 || brush().tool == tool) {
        RotoStroke brush = stroke_->stroke();
        brush.tool = tool;
        stroke_->setStroke(brush);
        return;
    }
    // Another tool is for the next stroke, not for the selected one.
    RotoStroke brush = stroke_->stroke();
    brush.tool = tool;
    select(-1);
    stroke_->setStroke(brush);
}

void RotoPanel::addStroke(RotoStroke stroke) {
    onLayer_ = false;
    stroke.layer = layer_;
    stroke.name.clear();
    stroke.visible = true;
    if (stroke.range == RotoStroke::Range::Single) {
        stroke.first = stroke.last = frame_;
    }
    item_ = count();
    edit([stroke](RotoDocument& document, const RotoMotion& motion) { document.appendShown(stroke, motion); });
    stroke_->setStroke(stroke);
    refresh();
}

void RotoPanel::setDocument(RotoContent content, const RotoDocument& document, std::int64_t frame) {
    const bool other = content != content_;
    content_ = content;
    frame_ = frame;
    if (other) {
        layer_ = 0;
        point_ = 0;
        item_ = strokes() ? -1 : 0;
    }
    const auto names = [](const RotoDocument& of) {
        QStringList list;
        for (int i = 0; i < static_cast<int>(of.layers.size()); ++i) {
            const RotoLayer& layer = of.layers[static_cast<std::size_t>(i)];
            list << layerName(of, i) + QString::number(layer.visible) + QString::number(layer.follow);
        }
        for (int i = 0; i < static_cast<int>(of.shapes.size()); ++i) {
            const RotoShape& shape = of.shapes[static_cast<std::size_t>(i)];
            list << itemName(of, false, i) + QString::number(shape.layer * 4 + (shape.visible ? 1 : 0) + (shape.follow ? 2 : 0));
        }
        for (int i = 0; i < static_cast<int>(of.strokes.size()); ++i) {
            const RotoStroke& stroke = of.strokes[static_cast<std::size_t>(i)];
            list << itemName(of, true, i) + QString::number(stroke.layer * 4 + (stroke.visible ? 1 : 0) + (stroke.follow ? 2 : 0));
        }
        return list;
    };
    const bool structure = other || tree_->topLevelItemCount() == 0 || names(document) != names(document_);
    document_ = document;
    layer_ = std::clamp(layer_, 0, static_cast<int>(document_.layers.size()) - 1);
    item_ = std::clamp(item_, strokes() ? -1 : 0, std::max(strokes() ? -1 : 0, count() - 1));
    if (structure) {
        rebuild(); // a drag in the viewer leaves the tree alone
    }
    if (strokes() && item_ >= 0) {
        stroke_->setStroke(document_.strokes[static_cast<std::size_t>(item_)]);
    }
    refresh();
}

void RotoPanel::select(int item, int point) {
    item_ = std::clamp(item, strokes() ? -1 : 0, std::max(strokes() ? -1 : 0, count() - 1));
    point_ = std::max(point, 0);
    onLayer_ = item_ < 0;
    if (item_ >= 0 && item_ < count()) {
        const auto i = static_cast<std::size_t>(item_);
        layer_ = strokes() ? document_.strokes[i].layer : document_.shapes[i].layer;
        if (strokes()) {
            stroke_->setStroke(document_.strokes[i]);
        }
    }
    refresh();
}

void RotoPanel::rebuild() {
    const QSignalBlocker quiet(tree_);
    const QSignalBlocker quietLayers(layerOf_);
    tree_->clear();
    layerOf_->clear();
    const auto fill = [](QTreeWidgetItem* entry, const QString& name, bool visible, bool follow, int layer, int item) {
        entry->setText(0, name);
        entry->setFlags(entry->flags() | Qt::ItemIsUserCheckable | Qt::ItemIsEditable);
        entry->setCheckState(0, visible ? Qt::Checked : Qt::Unchecked);
        entry->setCheckState(1, follow ? Qt::Checked : Qt::Unchecked);
        entry->setData(0, LayerRole, layer);
        entry->setData(0, ItemRole, item);
    };
    for (int l = 0; l < static_cast<int>(document_.layers.size()); ++l) {
        const RotoLayer& layer = document_.layers[static_cast<std::size_t>(l)];
        auto* entry = new QTreeWidgetItem(tree_);
        fill(entry, layerName(document_, l), layer.visible, layer.follow, l, -1);
        layerOf_->addItem(layerName(document_, l));
    }
    for (int i = 0; i < count(); ++i) {
        const auto at = static_cast<std::size_t>(i);
        const int layer = strokes() ? document_.strokes[at].layer : document_.shapes[at].layer;
        const bool visible = strokes() ? document_.strokes[at].visible : document_.shapes[at].visible;
        const bool follow = strokes() ? document_.strokes[at].follow : document_.shapes[at].follow;
        fill(new QTreeWidgetItem(tree_->topLevelItem(layer)), itemName(document_, strokes(), i), visible, follow, layer, i);
    }
    tree_->expandAll();
}

void RotoPanel::refresh() {
    const bool selected = item_ >= 0 && item_ < count();
    {
        const QSignalBlocker quiet(tree_);
        const QSignalBlocker quietLayers(layerOf_);
        const auto item = static_cast<std::size_t>(item_);
        const int own = !selected ? layer_ : strokes() ? document_.strokes[item].layer : document_.shapes[item].layer;
        QTreeWidgetItem* current = tree_->topLevelItem(onLayer_ ? layer_ : own);
        for (int i = 0; current && !onLayer_ && i < current->childCount(); ++i) {
            if (current->child(i)->data(0, ItemRole).toInt() == item_) {
                current = current->child(i);
                break;
            }
        }
        tree_->setCurrentItem(current);
        layerOf_->setCurrentIndex(own);
    }
    addShape_->setVisible(!strokes());
    addPath_->setVisible(!strokes());
    layerOf_->setEnabled(selected);
    remove_->setEnabled(onLayer_ ? document_.layers.size() > 1 : selected && (strokes() || count() > 1));
    subject_->setText(selected ? itemName(document_, strokes(), item_) : strokes() ? tr("Brush of the next stroke") : tr("No shape"));
    shape_->setVisible(!strokes() && selected);
    stroke_->setVisible(strokes());
    stroke_->setToolEditable(selected); // that of the brush is chosen in the viewer
    if (!strokes() && selected) {
        shape_->setShape(document_.shapes[static_cast<std::size_t>(item_)], point_, frame_);
    }
    help_->setText(strokes() ? tr("Viewer: paint with a tool of the viewer bar; Edit selects and moves strokes.")
                             : tr("Viewer: drag points, handles and the blue feather handle. Ctrl + click inserts or removes a point."));
}

void RotoPanel::itemChanged(QTreeWidgetItem* entry, int column) {
    const auto layer = static_cast<std::size_t>(entry->data(0, LayerRole).toInt());
    const int item = entry->data(0, ItemRole).toInt();
    const bool visible = entry->checkState(0) == Qt::Checked;
    const bool follow = entry->checkState(1) == Qt::Checked;
    // Renamed only if it is another name than the one made up for it.
    const QString shown = item < 0 ? layerName(document_, static_cast<int>(layer)) : itemName(document_, strokes(), item);
    const bool renamed = column == 0 && entry->text(0) != shown;
    const QString name = entry->text(0).trimmed();
    const auto change = [=, strokes = strokes()](RotoDocument& document) {
        const auto set = [&](auto& target) {
            target.visible = visible;
            target.follow = follow;
            if (renamed) {
                target.name = name;
            }
        };
        if (item < 0) {
            set(document.layers[layer]);
        } else if (strokes) {
            set(document.strokes[static_cast<std::size_t>(item)]);
        } else {
            set(document.shapes[static_cast<std::size_t>(item)]);
        }
    };
    // Later: the edit builds the tree again, and `entry` is still in use here.
    QMetaObject::invokeMethod(this, [this, change] { editBound(change); }, Qt::QueuedConnection);
}

void RotoPanel::addShape(BezierShape shape) {
    item_ = count();
    point_ = 0;
    onLayer_ = false;
    edit([shape = std::move(shape), layer = layer_](RotoDocument& document, const RotoMotion&) {
        document.shapes.emplace_back(shape);
        document.shapes.back().layer = layer;
    });
}

void RotoPanel::removeSelected() {
    if (onLayer_) {
        editBound([layer = layer_](RotoDocument& document) { document.removeLayer(layer); });
        return;
    }
    if (item_ < 0 || item_ >= count()) {
        return;
    }
    const int item = item_;
    item_ = strokes() ? -1 : std::max(0, item - 1);
    onLayer_ = strokes();
    edit([strokes = strokes(), item](RotoDocument& document, const RotoMotion&) {
        if (strokes) {
            document.strokes.erase(document.strokes.begin() + item);
        } else {
            document.shapes.erase(document.shapes.begin() + item);
        }
    });
}

void RotoPanel::edit(const Edit& edit) {
    if (handlers_.edit) {
        handlers_.edit(edit);
    }
}

void RotoPanel::editBound(const std::function<void(RotoDocument&)>& change) {
    edit([change](RotoDocument& document, const RotoMotion& motion) { document.bind(change, motion); });
}
