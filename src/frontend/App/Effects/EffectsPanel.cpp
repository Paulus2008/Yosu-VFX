#include "EffectsPanel.h"

#include "App/Workspace/ScrollPanel.h"

#include "EffectNodeGraph.h"
#include "NodeLibraryPanel.h"
#include "NodeSearchPopup.h"
#include "NodeUsage.h"
#include "backend/Scene3D/Graph/SceneLayers.h"
#include "backend/Effects/Kernels/OpticalFlow.h"
#include "backend/Effects/Stack/AlphaState.h"
#include "backend/Effects/Stack/SimulationGraph.h"
#include "backend/Effects/Stack/SubnetGraph.h"
#include "backend/Simulation/Fields/FieldProgram.h"
#include "backend/Effects/Templates/StackTemplates.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Channels/ChannelRouting.h"
#include "backend/Effects/Warp/WarpParameters.h"
#include "backend/ImageIO/MediaAddress.h"
#include "ChannelPanel.h"
#include "Cryptomatte/CryptomattePanel.h"
#include "EffectParameterEditor.h"
#include "CurvePlot.h"
#include "KeyframeCurvePanel.h"
#include "KeyframeStrip.h"
#include "ParameterLinkDialog.h"
#include "Roto/RotoPanel.h"
#include "WarpGridPanel.h"
#include "App/Simulation/LifeCurvePanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSplitter>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {

QPushButton* button(QWidget* parent, const QString& name, const QString& icon,
                    const QString& text, const QString& toolTip) {
    auto* result = new QPushButton(QIcon(icon), text, parent);
    result->setObjectName(name);
    result->setToolTip(toolTip);
    return result;
}

QWidget* titled(const QString& title, QWidget* body, QLayout* tools, QWidget* parent,
                QLabel** titleLabel = nullptr, QWidget* footer = nullptr) {
    auto* box = new QWidget(parent);
    auto* layout = new QVBoxLayout(box);
    layout->setContentsMargins(4, 4, 4, 4);
    auto* row = new QWidget(box);
    auto* header = new QHBoxLayout(row);
    header->setContentsMargins(0, 0, 0, 0);
    auto* label = new QLabel(title, row);
    label->setObjectName(QStringLiteral("panelTitle"));
    header->addWidget(label);
    if (titleLabel) {
        *titleLabel = label;
    }
    if (tools) {
        header->addLayout(tools, 1);
    } else {
        header->addStretch(1);
    }
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, row, box));
    layout->addWidget(body, 1);
    if (!footer) {
        return box;
    }
    // A footer wraps: the narrower the pane, the higher it gets.
    layout->addWidget(footer);
    return new ScrollPanel(ScrollPanel::Kind::Panel, box, parent);
}

// Same nodes and wires (positions and values may differ).
bool sameStructure(const EffectStack& a, const EffectStack& b) {
    if (a.size() != b.size() ||
        a.sourceOf(EffectStack::MediaOut) != b.sourceOf(EffectStack::MediaOut)) {
        return false;
    }
    for (int i = 0; i < a.size(); ++i) {
        const EffectInstance& x = a.instances()[static_cast<std::size_t>(i)];
        const EffectInstance& y = b.instances()[static_cast<std::size_t>(i)];
        if (x.effectId != y.effectId || x.enabled != y.enabled || x.nodeId != y.nodeId || x.container != y.container ||
            x.input != y.input || x.second != y.second || x.mask != y.mask ||
            x.motion != y.motion || x.docks != y.docks || x.list != y.list || x.media != y.media) { // media: the title of the node
            return false;
        }
        if (x.text != y.text && SubnetGraph::isBoundary(x)) { // its ports
            return false;
        }
        // Its switches decide which outputs the container has.
        if (x.values != y.values && SimulationGraph::opOf(a, x.nodeId) == SimulationOp::Output) {
            return false;
        }
    }
    return true;
}

// Every frame with a key of the node: those of its values and of its grid.
std::vector<std::int64_t> keyFramesOf(const EffectInstance& node) {
    std::vector<std::int64_t> frames = node.animation.keyFrames();
    if (node.grid) {
        for (const WarpGrid::Key& key : node.grid->keys()) {
            if (node.grid->hasKey(key.frame)) {
                frames.push_back(key.frame);
            }
        }
    }
    if (node.roto) {
        const std::vector<std::int64_t> shapes = node.roto->keyFrames();
        frames.insert(frames.end(), shapes.begin(), shapes.end());
    }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    return frames;
}

bool samePositions(const EffectStack& a, const EffectStack& b) {
    if (!(a.mediaInPosition() == b.mediaInPosition()) ||
        !(a.mediaOutPosition() == b.mediaOutPosition())) {
        return false;
    }
    for (int i = 0; i < a.size(); ++i) {
        const EffectInstance& x = a.instances()[static_cast<std::size_t>(i)];
        const EffectInstance& y = b.instances()[static_cast<std::size_t>(i)];
        if (x.placed != y.placed || x.x != y.x || x.y != y.y) {
            return false;
        }
    }
    return true;
}

} // namespace

EffectsPanel::EffectsPanel(QWidget* parent)
    : QWidget(parent), library_(new NodeLibraryPanel(this)), graph_(new EffectNodeGraph(this)),
      editor_(new EffectParameterEditor(this)) {
    setObjectName(QStringLiteral("effectsPanel"));
    auto* libraryTools = new QHBoxLayout;
    libraryTools->addStretch(1);
    QPushButton* add = button(this, QStringLiteral("effectAdd"), QStringLiteral(":/workspace/add.svg"),
                              tr("Add Node"), tr("Add the effect into the path after the selected node"));
    libraryTools->addWidget(add);
    connect(add, &QPushButton::clicked, this, [this] { addSelectedLibraryEffect(); });
    add->setEnabled(false);
    library_->setPickHandler([this] { addSelectedLibraryEffect(); });
    library_->setCurrentHandler([this, add] { add->setEnabled(!library_->currentEffect().isEmpty()); });

    // Node graph with the clip selector and node tools.
    auto* graphTools = new QHBoxLayout;
    target_ = new ClipTargetSelector(this);
    target_->setObjectName(QStringLiteral("effectScope"));
    scopeInfo_ = new QLabel(this);
    scopeInfo_->setObjectName(QStringLiteral("effectScopeInfo"));
    scopeInfo_->setStyleSheet(QStringLiteral("color: #9aa3ad;"));
    QPushButton* left = button(this, QStringLiteral("effectUp"), QStringLiteral(":/workspace/up.svg"),
                               QString(), tr("Move the node one step earlier on the path"));
    QPushButton* right = button(this, QStringLiteral("effectDown"),
                                QStringLiteral(":/workspace/down.svg"), QString(),
                                tr("Move the node one step later on the path"));
    QPushButton* bypass = button(this, QStringLiteral("effectBypass"), QString(), tr("Bypass"),
                                 tr("Switch the selected node off / on"));
    QPushButton* remove = button(this, QStringLiteral("effectRemove"),
                                 QStringLiteral(":/workspace/remove.svg"), tr("Delete"),
                                 tr("Delete the selected node or wire (Del)"));
    leave_ = button(this, QStringLiteral("effectLeaveContainer"), QString(), tr("\u25C0 Clip Graph"),
                    tr("Leave the container: back to the graph it lies in"));
    leave_->hide();
    connect(leave_, &QPushButton::clicked, this, [this] { graph_->leaveContainer(); });
    graphTools->addWidget(leave_);
    graphTools->addWidget(target_);
    graphTools->addWidget(scopeInfo_, 1);
    graphTools->addWidget(left);
    graphTools->addWidget(right);
    graphTools->addWidget(bypass);
    graphTools->addWidget(remove);
    graphStatus_ = new QLabel(this);
    graphStatus_->setObjectName(QStringLiteral("effectGraphStatus"));
    graphStatus_->setStyleSheet(QStringLiteral("color: #e0b060;"));
    graphStatus_->setWordWrap(true);

    const auto removeAt = [this](int index) {
        if (index >= 0 && stack_.remove(index)) {
            refreshGraph(std::min(index, stack_.size() - 1));
            notifyChanged();
        }
    };
    const auto toggleAt = [this](int index) {
        if (index < 0 || index >= stack_.size()) {
            return;
        }
        stack_.setEnabled(index, !stack_.instances()[static_cast<std::size_t>(index)].enabled);
        refreshGraph(index);
        notifyChanged();
    };
    const auto moveAlong = [this](int delta) {
        const int moved = stack_.moveAlongPath(graph_->selectedIndex(), delta);
        if (moved >= 0) {
            refreshGraph(moved);
            notifyChanged();
        }
    };
    EffectNodeGraph::Handlers handlers;
    handlers.selected = [this](int index) { showParameters(index); };
    handlers.moved = [this](const std::vector<EffectNodeGraph::NodeMove>& moves) {
        bool any = false;
        for (const EffectNodeGraph::NodeMove& move : moves) {
            const auto x = static_cast<float>(move.position.x());
            const auto y = static_cast<float>(move.position.y());
            if (move.endpoint == EffectStack::MediaIn) {
                stack_.setMediaInPosition(x, y);
            } else if (move.endpoint == EffectStack::MediaOut) {
                stack_.setMediaOutPosition(x, y);
            } else if (!stack_.setPosition(stack_.indexOfNode(move.endpoint), x, y)) {
                continue;
            }
            any = true;
        }
        if (any) {
            notifyChanged(); // one change per drag; the graph already shows it
        }
    };
    handlers.connectRequested = [this](int source, int target, int port) {
        if (!stack_.connect(source, target, port)) {
            graphStatus_->setText(tr("That connection would create a loop."));
            return;
        }
        refreshGraph(graph_->selectedIndex());
        notifyChanged();
    };
    handlers.disconnectRequested = [this](int target, int port) {
        if (stack_.disconnect(target, port)) {
            refreshGraph(graph_->selectedIndex());
            notifyChanged();
        }
    };
    handlers.bypassToggled = toggleAt;
    handlers.removeRequested = removeAt;
    handlers.dropped = [this](const QString& id, QPointF position) { addModule(id, position); };
    handlers.mediaDropped = [this](const QString& path, const QString&, QPointF position) {
        addMediaNode(path, position);
    };
    handlers.templateDropped = [this](const QString& id, QPointF position) { addTemplate(id, position); };
    handlers.actionRequested = [this](int index, EffectNodeGraph::NodeAction action) {
        runNodeAction(index, action);
    };
    handlers.viewRequested = [this](int endpoint) {
        if (viewHandler_) {
            viewHandler_(endpoint);
        }
    };
    handlers.containerChanged = [this] { leave_->setVisible(graph_->container() != 0); };
    graph_->setHandlers(std::move(handlers));
    connect(left, &QPushButton::clicked, this, [moveAlong] { moveAlong(-1); });
    connect(right, &QPushButton::clicked, this, [moveAlong] { moveAlong(1); });
    connect(bypass, &QPushButton::clicked, this,
            [this, toggleAt] { toggleAt(graph_->selectedIndex()); });
    connect(remove, &QPushButton::clicked, this, [this, removeAt] {
        if (graph_->selectedWire() != EffectNodeGraph::NoWire) {
            if (stack_.disconnect(graph_->selectedWire(), graph_->selectedWirePort())) {
                refreshGraph(-1);
                notifyChanged();
            }
            return;
        }
        removeAt(graph_->selectedIndex());
    });

    editor_->setChangedHandler([this](const std::vector<float>& values) {
        // The editor shows the values at time_: what differs was edited.
        const int index = graph_->selectedIndex();
        std::vector<float> shown = valuesAt(index);
        if (const EffectDefinition* effect = shown.empty() ? nullptr : EffectCatalog::instance().find(stack_.instances()[static_cast<std::size_t>(index)].effectId)) {
            // As the editor shows them: a curve that swings out of the range of
            // its parameter was not edited.
            shown = effect->normalizedValues(std::move(shown));
        }
        std::vector<std::pair<int, float>> edits;
        for (std::size_t i = 0; i < values.size() && i < shown.size(); ++i) {
            if (values[i] != shown[i]) {
                edits.emplace_back(static_cast<int>(i), values[i]);
            }
        }
        if (!edits.empty() && !editValues(index, edits)) {
            showParameters(index); // back to the shown values
        }
    });
    editor_->setKeyHandler([this](int first, int count) { toggleKey(first, count); });
    editor_->setLinkHandler([this](int valueIndex) { editLink(valueIndex); });
    const auto setText = [this](const QString& text) {
        editText(graph_->selectedIndex(), text); // the plot follows the expression
    };
    editor_->setTextHandler(setText);
    channels_ = new ChannelPanel(this);
    channels_->hide();
    channels_->setChangedHandler(setText);
    crypto_ = new CryptomattePanel(this);
    crypto_->hide();
    crypto_->setChangedHandler(setText);
    lifeCurves_ = new LifeCurvePanel(this);
    lifeCurves_->hide();
    lifeCurves_->setChangedHandler(setText);

    editor_->setFontHandler([this](const QString& family) {
        if (stack_.setFont(graph_->selectedIndex(), family)) {
            notifyChanged();
        }
    });

    // Keyframe tools of the selected node.
    auto* keyTools = new QHBoxLayout;
    keyTools->addStretch(1);
    QPushButton* previousKey = button(this, QStringLiteral("effectPreviousKey"), QString(),
                                      QStringLiteral("\u25C0 \u25C6"),
                                      tr("Go to the previous keyframe of this node"));
    QPushButton* nextKey = button(this, QStringLiteral("effectNextKey"), QString(),
                                  QStringLiteral("\u25C6 \u25B6"),
                                  tr("Go to the next keyframe of this node"));
    autoKey_ = new QCheckBox(tr("Auto-Key"), this);
    autoKey_->setObjectName(QStringLiteral("effectAutoKey"));
    autoKey_->setToolTip(tr("Changing an animated parameter (here or with the viewer handles) "
                            "adds a keyframe at the current frame"));
    auto* curves = new QCheckBox(tr("Curves"), this);
    curves->setObjectName(QStringLiteral("effectCurves"));
    curves->setToolTip(tr("Edit the keyframes of the selected node as curves"));
    keyTools->addWidget(curves);
    keyTools->addWidget(previousKey);
    keyTools->addWidget(nextKey);
    keyTools->addWidget(autoKey_);
    connect(previousKey, &QPushButton::clicked, this, [this] { jumpToKey(-1); });
    connect(nextKey, &QPushButton::clicked, this, [this] { jumpToKey(1); });
    // Parameters, then the plot of a Math node's curve.
    curvePlot_ = new CurvePlot(this);
    curvePlot_->hide();
    roto_ = new RotoPanel(this);
    roto_->hide();
    roto_->setHandlers({[this](const RotoPanel::Edit& edit) { editRoto(graph_->selectedIndex(), edit); },
                        [this] {
                            if (selectionHandler_) {
                                selectionHandler_(graph_->selectedIndex()); // the viewer shows it as well
                            }
                        }});
    warpPanel_ = new WarpGridPanel(this);
    warpPanel_->hide();
    WarpGridPanel::Handlers warp;
    warp.editedChanged = [this] {
        if (selectionHandler_) {
            selectionHandler_(graph_->selectedIndex()); // the viewer shows the other grid
        }
    };
    warp.toggleKey = [this] {
        const int index = graph_->selectedIndex();
        WarpGrid grid = warpGridOf(index);
        grid.toggleKey(time_);
        setWarpGrid(index, std::move(grid));
    };
    warp.smooth = [this] {
        const int index = graph_->selectedIndex();
        WarpMesh mesh = warpMesh(index);
        mesh.smoothHandles();
        setWarpMesh(index, mesh);
    };
    warp.reset = [this] {
        const int index = graph_->selectedIndex();
        const WarpMesh& source = warpGridOf(index).source();
        setWarpMesh(index, warpPanel_->edited() == WarpGridPanel::Edited::Source ? WarpMesh::regular(source.columns, source.rows)
                                                                                 : WarpMesh(source));
    };
    warpPanel_->setHandlers(std::move(warp));
    auto* parameters = new QWidget(this);
    auto* parameterLayout = new QVBoxLayout(parameters);
    parameterLayout->setContentsMargins(0, 0, 0, 0);
    mediaIn_ = new QWidget(this);
    auto* mediaInRow = new QHBoxLayout(mediaIn_);
    mediaInRow->setContentsMargins(0, 0, 0, 0);
    mediaInAlpha_ = new QComboBox(mediaIn_);
    mediaInAlpha_->setObjectName(QStringLiteral("mediaInAlpha"));
    mediaInAlpha_->addItems(alphaSettingNames());
    mediaInAlpha_->setToolTip(tr("How the alpha of this footage is stored. Auto: as its file says. It changes no "
                                 "pixel, only what the graph warns about."));
    mediaInRow->addWidget(new QLabel(tr("Alpha Mode"), mediaIn_));
    mediaInRow->addWidget(mediaInAlpha_, 1);
    connect(mediaInAlpha_, &QComboBox::currentIndexChanged, this, [this](int index) {
        stack_.setMediaInAlpha(alphaSettingOf(index));
        updateStatus();
        notifyChanged();
    });
    parameterLayout->addWidget(mediaIn_);
    parameterLayout->addWidget(editor_);
    note_ = new QLabel(this);
    note_->setObjectName(QStringLiteral("effectNote"));
    note_->setWordWrap(true);
    note_->setStyleSheet(QStringLiteral("color: #9aa3ad; border-left: 2px solid #3177be; padding: 2px 8px;"));
    parameterLayout->addWidget(note_);
    parameterLayout->addWidget(curvePlot_);
    parameterLayout->addWidget(roto_);
    parameterLayout->addWidget(warpPanel_);
    parameterLayout->addWidget(channels_);
    parameterLayout->addWidget(crypto_);
    parameterLayout->addWidget(lifeCurves_);
    parameterLayout_ = parameterLayout;
    parameterLayout->addStretch(1);
    auto* scroll = new ScrollPanel(ScrollPanel::Kind::Panel, parameters, this);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(titled(tr("Library"), library_, libraryTools, splitter));
    splitter->addWidget(titled(tr("Nodes"), graph_, graphTools, splitter, nullptr, graphStatus_));
    splitter->addWidget(titled(tr("Parameters"), scroll, keyTools, splitter, &parameterTitle_));
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 3);
    splitter->setStretchFactor(2, 2);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 2, 4, 2);
    layout->addWidget(splitter, 1);
    // The curves of the selected node, on the time line's frame axis.
    curvePanel_ = new KeyframeCurvePanel(this);
    curvePanel_->hide();
    connect(curves, &QCheckBox::toggled, curvePanel_, &QWidget::setVisible);
    curvePanel_->setChangedHandler([this](int valueIndex, const KeyframeTrack& track) {
        const int index = graph_->selectedIndex();
        if (index < 0 || index >= stack_.size()) {
            return;
        }
        const EffectInstance& node = stack_.instances()[static_cast<std::size_t>(index)];
        EffectAnimation animation = node.animation;
        animation.setTrack(valueIndex, track);
        if (stack_.setNodeData(index, node.values, std::move(animation), node.track)) {
            showParameters(index);
            notifyChanged();
        }
    });
    layout->addWidget(curvePanel_);
    // The key time line of the selected node over the whole clip.
    keyStrip_ = new KeyframeStrip(this);
    keyStrip_->setSeekHandler([this](qint64 sourceFrame) {
        if (jumpHandler_) {
            jumpHandler_(sourceFrame);
        } else {
            setTime(sourceFrame);
        }
    });
    layout->addWidget(keyStrip_);
    EffectNodeGraph::autoPlace(stack_);
    refreshGraph(-1);
}

void EffectsPanel::setStack(const EffectStack& stack) {
    EffectStack incoming = stack;
    const bool structure = sameStructure(incoming, stack_);
    if (structure) {
        // Keep the places the graph shows for nodes the caller has none for.
        for (int i = 0; i < incoming.size(); ++i) {
            const EffectInstance& shown = stack_.instances()[static_cast<std::size_t>(i)];
            if (!incoming.instances()[static_cast<std::size_t>(i)].placed && shown.placed) {
                incoming.setPosition(i, shown.x, shown.y);
            }
        }
        if (!incoming.mediaInPosition().placed && stack_.mediaInPosition().placed) {
            incoming.setMediaInPosition(stack_.mediaInPosition().x, stack_.mediaInPosition().y);
        }
        if (!incoming.mediaOutPosition().placed && stack_.mediaOutPosition().placed) {
            incoming.setMediaOutPosition(stack_.mediaOutPosition().x, stack_.mediaOutPosition().y);
        }
    }
    EffectNodeGraph::autoPlace(incoming);
    const bool rebuild = !structure || !samePositions(incoming, stack_);
    const int selected = graph_->selectedIndex();
    stack_ = std::move(incoming);
    if (!rebuild) {
        showParameters(selected);
        return;
    }
    refreshGraph(stack_.isEmpty() ? -1 : std::clamp(selected, 0, stack_.size() - 1));
    if (!structure) {
        graph_->frameAll(); // another graph (clip): show all of it
    }
}

void EffectsPanel::setChangedHandler(ChangedHandler handler) {
    changedHandler_ = std::move(handler);
}

void EffectsPanel::setTargets(const ClipTargets& targets) {
    target_->setTargets(targets);
    scopeInfo_->setText(targets.description);
    hasClip_ = targets.currentClipId >= 0;
    graph_->setEnabled(hasClip_);
    updateStatus();
}

void EffectsPanel::setTargetHandler(TargetHandler handler) {
    target_->setHandler(std::move(handler));
}

bool EffectsPanel::fitsHere(const QString& effectId) {
    const EffectDefinition* definition = EffectCatalog::instance().find(effectId);
    const std::optional<SimulationOp> op = definition ? definition->simulationOp() : std::nullopt;
    const bool inside = SimulationGraph::opOf(stack_, graph_->container()) == SimulationOp::Subnet;
    if (effectId == SubnetGraph::InputId || effectId == SubnetGraph::OutputId || (inside && effectId == SubnetGraph::ContainerId)) {
        graphStatus_->setText(effectId == SubnetGraph::ContainerId ? tr("A VFX Subnet cannot lie in a simulation.")
                                                                   : tr("A VFX Subnet has one Subnet Input and one Subnet Output."));
        return false;
    }
    if (!op || (op == SimulationOp::Subnet ? !inside : inside && op != SimulationOp::Output)) {
        return true;
    }
    graphStatus_->setText(op == SimulationOp::Subnet   ? tr("A Simulation Subnet cannot lie in another one.")
                          : inside                     ? tr("A Simulation Subnet has one Sim Output.")
                                                       : tr("\"%1\" belongs into a Simulation Subnet: double-click one to enter it.").arg(definition->name()));
    return false;
}

int EffectsPanel::addModule(const QString& effectId, QPointF position) {
    EffectInstance instance = EffectStack::instanceOf(effectId);
    return instance.effectId.isEmpty() || !fitsHere(effectId) ? -1 : addPlaced(std::move(instance), position);
}

int EffectsPanel::addTemplate(const QString& presetId, QPointF position) {
    graph_->openContainer(0); // a title is a picture
    const EffectStack title = StackTemplates::stack(presetId, picture_, rate_, clipStart_);
    const int index = stack_.addNodes(title);
    if (index < 0) {
        return -1;
    }
    stack_.setPosition(index, static_cast<float>(position.x()), static_cast<float>(position.y()));
    EffectNodeGraph::autoPlace(stack_); // the nodes that feed it
    refreshGraph(index);
    notifyChanged();
    return index;
}

int EffectsPanel::createNode(const QString& effectId, QPointF position) {
    EffectInstance instance = EffectStack::instanceOf(effectId);
    if (instance.effectId.isEmpty() || !fitsHere(effectId)) {
        return -1;
    }
    const std::vector<int> marked = graph_->markedEndpoints();
    const int selected = graph_->selectedIndex();
    const int feed = selected >= 0       ? firstOutputOf(selected)
                     : !marked.empty() ? marked.front()
                                       : EffectStack::Unconnected;
    return addPlaced(std::move(instance), position, feed);
}

// The output of a node that a new one behind it takes.
int EffectsPanel::firstOutputOf(int index) const {
    const int node = stack_.instances()[static_cast<std::size_t>(index)].nodeId;
    const std::vector<EffectStack::Output> outputs = stack_.outputsOf(node);
    return outputs.empty() ? node : outputs.front().endpoint;
}

void EffectsPanel::setFootageAlpha(FootageAlpha alpha) {
    footageAlpha_ = std::move(alpha);
    updateStatus();
}

void EffectsPanel::openNodeSearch() {
    if (!hasClip_ || !graph_->isVisible()) {
        return;
    }
    if (!search_) {
        search_ = new NodeSearchPopup(this);
    }
    const QPoint cursor = QCursor::pos();
    const QWidget* view = graph_->viewport();
    const QPoint inView = view->mapFromGlobal(cursor);
    // Opened from the viewer: the node goes into the middle of the view.
    const bool over = view->rect().contains(inView);
    const QPointF position = graph_->mapToScene(over ? inView : view->rect().center());
    search_->open(cursor, [this, position](const QString& id) { createNode(id, position); });
}

int EffectsPanel::addPlaced(EffectInstance instance, QPointF position, int feed) {
    NodeUsage::count(instance.effectId);
    instance.x = static_cast<float>(position.x());
    instance.y = static_cast<float>(position.y());
    instance.placed = true;
    instance.container = graph_->container();
    const int index = stack_.addUnconnected(std::move(instance));
    EffectNodeGraph::autoPlace(stack_); // what a new container holds
    if (feed != EffectStack::Unconnected && feed != EffectStack::MediaOut) {
        const int node = stack_.instances()[static_cast<std::size_t>(index)].nodeId;
        if (const int port = stack_.bestPort(feed, node); port >= 0) {
            stack_.connect(feed, node, port);
        }
    }
    refreshGraph(index);
    notifyChanged();
    return index;
}

void EffectsPanel::addSelectedLibraryEffect() {
    const QString id = library_->currentEffect();
    EffectInstance instance = EffectStack::instanceOf(id);
    if (instance.effectId.isEmpty() || !fitsHere(id)) {
        return;
    }
    NodeUsage::count(id);
    const int selected = graph_->selectedIndex();
    int at = -1;
    const bool offPath = graph_->container() != 0 || EffectCatalog::instance().find(id)->simulationOp().has_value();
    if (offPath) {
        // There is no picture path to go into: behind the selected node.
        instance.container = graph_->container();
        at = stack_.addUnconnected(std::move(instance));
        const int node = stack_.instances()[static_cast<std::size_t>(at)].nodeId;
        const int source = selected >= 0 ? firstOutputOf(selected) : static_cast<int>(EffectStack::Unconnected);
        if (const int port = selected >= 0 ? stack_.bestPort(source, node) : -1; port >= 0) {
            stack_.connect(source, node, port);
        }
    } else if (selected >= 0 && !stack_.isRendered(selected)) {
        // After an unconnected module: fed by it, off the path like it.
        at = stack_.addUnconnected(std::move(instance));
        stack_.connect(stack_.instances()[static_cast<std::size_t>(selected)].nodeId,
                       stack_.instances()[static_cast<std::size_t>(at)].nodeId);
    } else {
        // Into the path: before the node that follows the selected one,
        // else in front of Media Out.
        const std::vector<int> path = stack_.renderPath();
        const auto found = std::find(path.begin(), path.end(), selected);
        if (selected >= 0 && found != path.end() && found + 1 != path.end()) {
            at = *(found + 1);
            stack_.insert(at, std::move(instance));
        } else {
            stack_.insert(stack_.size(), std::move(instance));
            at = stack_.size() - 1;
        }
    }
    EffectNodeGraph::autoPlace(stack_);
    refreshGraph(at);
    notifyChanged();
}

void EffectsPanel::refreshGraph(int select) {
    graph_->setStack(stack_, select);
    leave_->setVisible(graph_->container() != 0); // it may be gone
    showParameters(graph_->selectedIndex());
    updateStatus();
}

void EffectsPanel::updateStatus() {
    int openNode = -1;
    const EffectStack::OutputState state = stack_.outputState(&openNode);
    if (!hasClip_) {
        graphStatus_->setText(tr("No video clip at the playhead: move the playhead onto a clip "
                                 "or pick one in the clip selector."));
    } else if (state == EffectStack::OutputState::MediaOutOpen) {
        graphStatus_->setText(tr("Media Out is not connected: the viewer and the export show "
                                 "nothing (transparent). Wire a node or Media In into Media Out."));
    } else if (state == EffectStack::OutputState::InputOpen) {
        const int index = stack_.indexOfNode(openNode);
        const EffectDefinition* definition =
            index >= 0 ? EffectCatalog::instance().find(stack_.instances()[static_cast<std::size_t>(index)].effectId)
                       : nullptr;
        graphStatus_->setText(
            definition
                ? tr("A required input of \"%1\" is open: Media Out shows nothing (transparent) "
                     "until it is wired.").arg(definition->name())
                : tr("A required input on the way to Media Out is open: Media Out shows nothing "
                     "(transparent) until it is wired."));
    } else if (const std::vector<AlphaWarning> warnings = alphaWarnings(stack_, footageAlpha_); !warnings.empty()) {
        graphStatus_->setText(warnings.size() == 1
                                  ? tr("Alpha: %1").arg(warnings.front().text)
                                  : tr("Alpha: %1 (and %n more)", nullptr, static_cast<int>(warnings.size()) - 1)
                                        .arg(warnings.front().text));
    } else {
        graphStatus_->clear();
    }
}

void EffectsPanel::showParameters(int index) {
    const int notify = index >= 0 && index < stack_.size() ? index : -1;
    // Nothing selected: the settings of the clip's own footage.
    mediaIn_->setVisible(notify < 0 && hasClip_);
    const EffectDefinition* shown =
        notify < 0 ? nullptr
                   : EffectCatalog::instance().find(stack_.instances()[static_cast<std::size_t>(notify)].effectId);
    note_->setText(shown ? shown->note() : QString());
    note_->setVisible(!note_->text().isEmpty());
    if (notify < 0) {
        parameterTitle_->setText(hasClip_ ? tr("Parameters — Media In") : tr("Parameters"));
        const QSignalBlocker blocker(mediaInAlpha_);
        mediaInAlpha_->setCurrentIndex(static_cast<int>(stack_.mediaInAlpha()));
        editor_->clear();
        for (QWidget* tools : std::initializer_list<QWidget*>{curvePlot_, roto_, warpPanel_, channels_, lifeCurves_}) {
            tools->hide();
        }
    } else {
        const EffectInstance& instance = stack_.instances()[static_cast<std::size_t>(index)];
        const EffectDefinition* effect = EffectCatalog::instance().find(instance.effectId);
        QString name = effect ? effect->name() : QString();
        if (!instance.media.isEmpty()) {
            name = tr("%1 (%2)").arg(name, MediaAddress::displayName(instance.media));
        }
        parameterTitle_->setText(effect ? tr("Parameters — %1").arg(name) : tr("Parameters"));
        const std::vector<float> values = instance.valuesAt(time_);
        // A Math node: its curve at this frame on a scale (or the error);
        // Pixel Math: only the error of its formula.
        QString error;
        std::optional<MathCurve> shape;
        if (effect) {
            shape = effect->curve(effect->normalizedValues(values), instance.text, &error, contextHere().mathFrame());
        }
        if (effect && effect->simulationOp() == SimulationOp::FieldExpression) {
            std::string wrong;
            if (!FieldProgram::compile(instance.text.toStdString(), &wrong)) {
                error = tr("The expression cannot be read: %1. The field is 0.").arg(QString::fromStdString(wrong));
            }
        }
        const bool curve = effect && effect->outputStream() == EffectStream::Curve;
        const bool shown = curve || !error.isEmpty();
        if (shown) {
            curvePlot_->setCurve(std::move(shape), error);
        }
        curvePlot_->setVisible(shown);
        const RotoContent roto = effect ? effect->rotoContent() : RotoContent::None;
        if (roto != RotoContent::None) {
            roto_->setDocument(roto, *rotoDocument(index), time_);
        }
        roto_->setVisible(roto != RotoContent::None);
        const bool grid = effect && effect->usesGrid();
        if (grid) {
            warpPanel_->setKeys(instance.grid && instance.grid->hasKey(time_), instance.grid && instance.grid->isAnimated());
        }
        warpPanel_->setVisible(grid);
        const ChannelRole role = effect ? effect->channelRole() : ChannelRole::None;
        if (isRouted(role)) {
            channels_->setNode(role, instance.text, layerNames());
        }
        channels_->setVisible(isRouted(role));
        if (role == ChannelRole::Crypto) {
            crypto_->setNode(instance.text, layerNames());
        }
        crypto_->setVisible(role == ChannelRole::Crypto);
        const bool ages = effect && effect->simulationOp() == SimulationOp::Age;
        if (ages) {
            lifeCurves_->setText(instance.text);
        }
        lifeCurves_->setVisible(ages);
        std::vector<QString> links(values.size());
        const auto nodes = mathNodes();
        for (const ParameterLink& link : instance.links.all()) {
            QString text = link.expression.isEmpty() ? QStringLiteral("value") : link.expression;
            for (const auto& [id, nodeName] : nodes) {
                if (id == link.node) {
                    text = tr("%1 through %2").arg(text, nodeName);
                }
            }
            if (link.valueIndex >= 0 && link.valueIndex < static_cast<int>(links.size())) {
                links[static_cast<std::size_t>(link.valueIndex)] = text;
            }
        }
        std::vector<EffectParameterEditor::KeyState> states(values.size());
        for (std::size_t i = 0; i < states.size(); ++i) {
            const int valueIndex = static_cast<int>(i);
            states[i] = instance.animation.hasKey(valueIndex, time_)
                ? EffectParameterEditor::KeyState::Keyed
                : instance.animation.isAnimated(valueIndex)
                    ? EffectParameterEditor::KeyState::Animated
                    : EffectParameterEditor::KeyState::Static;
        }
        editor_->setEffect(effect, {values, instance.text, instance.font, std::move(states), std::move(links), {}, stack_.slotsOf(instance.nodeId)});
    }
    // The strip shows the keys of exactly this node (none: no lines).
    keyStrip_->setKeys(notify >= 0
                           ? keyFramesOf(stack_.instances()[static_cast<std::size_t>(notify)])
                           : std::vector<std::int64_t>{});
    keyStrip_->setPlayhead(time_);
    curvePanel_->setNode(notify >= 0 ? &stack_.instances()[static_cast<std::size_t>(notify)] : nullptr);
    curvePanel_->editor()->setPlayhead(time_);
    if (notify != notifiedSelection_) {
        notifiedSelection_ = notify;
        if (selectionHandler_) {
            selectionHandler_(notify);
        }
    }
}

void EffectsPanel::notifyChanged() {
    updateStatus();
    if (changedHandler_) {
        changedHandler_(stack_);
    }
}

int EffectsPanel::addMediaNode(const QString& path, QPointF position) {
    if (path.isEmpty()) {
        return -1;
    }
    // A media node that waits for its picture (a title) takes it.
    for (int index = 0; index < stack_.size(); ++index) {
        const EffectInstance& node = stack_.instances()[static_cast<std::size_t>(index)];
        const EffectDefinition* effect = EffectCatalog::instance().find(node.effectId);
        if (effect && effect->usesMedia() && node.media.isEmpty() && node.container == graph_->container()) {
            stack_.setMedia(index, path);
            refreshGraph(index);
            notifyChanged();
            return index;
        }
    }
    // The reference: the media id of the bin item (no copy, no import).
    EffectInstance instance = EffectStack::instanceOf(QStringLiteral("composite.media"));
    instance.media = path;
    return addPlaced(std::move(instance), position);
}

void EffectsPanel::setTime(qint64 sourceFrame) {
    if (sourceFrame == time_) {
        return;
    }
    time_ = sourceFrame;
    showParameters(graph_->selectedIndex());
}

void EffectsPanel::setAutoKey(bool on) {
    autoKey_->setChecked(on);
}

bool EffectsPanel::autoKey() const {
    return autoKey_->isChecked();
}

int EffectsPanel::selectedIndex() const {
    return graph_->selectedIndex();
}

void EffectsPanel::setViewHandler(ViewHandler handler) {
    viewHandler_ = std::move(handler);
}

void EffectsPanel::selectNode(int index) {
    if (index < 0 || index >= stack_.size() || index == graph_->selectedIndex()) {
        return;
    }
    graph_->openContainer(stack_.instances()[static_cast<std::size_t>(index)].container);
    graph_->setStack(stack_, index);
    showParameters(index);
}

void EffectsPanel::setSelectionHandler(SelectionHandler handler) {
    selectionHandler_ = std::move(handler);
}

void EffectsPanel::setJumpHandler(JumpHandler handler) {
    jumpHandler_ = std::move(handler);
}

std::vector<float> EffectsPanel::valuesAt(int index) const {
    if (index < 0 || index >= stack_.size()) {
        return {};
    }
    return stack_.instances()[static_cast<std::size_t>(index)].valuesAt(time_);
}

void EffectsPanel::reloadLibrary() {
    library_->reload();
    refreshGraph(graph_->selectedIndex());
    showParameters(graph_->selectedIndex());
}

bool EffectsPanel::editText(int index, const QString& text) {
    if (!stack_.setText(index, text)) {
        return false;
    }
    if (index == graph_->selectedIndex()) {
        showParameters(index);
    }
    notifyChanged();
    return true;
}

bool EffectsPanel::editValues(int index, const std::vector<std::pair<int, float>>& edits) {
    if (index < 0 || index >= stack_.size() || edits.empty()) {
        return false;
    }
    // All or nothing: one refused value refuses the whole edit.
    EffectStack edited = stack_;
    for (const auto& [valueIndex, value] : edits) {
        if (edited.editValue(index, valueIndex, value, time_, autoKey()) == KeyedEdit::Rejected) {
            showRefusal();
            return false;
        }
    }
    const bool rebuild = !sameStructure(edited, stack_);
    stack_ = std::move(edited);
    graphStatus_->clear();
    if (rebuild) {
        refreshGraph(index);
    } else {
        showParameters(index);
    }
    notifyChanged();
    return true;
}

bool EffectsPanel::toggleKey(int valueIndex, int count) {
    const int index = graph_->selectedIndex();
    if (index < 0 || index >= stack_.size() || count < 1) {
        return false;
    }
    // A group (a colour) keys together: a key of any of them here removes
    // them all here, else every float gets a key.
    const EffectAnimation& animation = stack_.instances()[static_cast<std::size_t>(index)].animation;
    bool keyed = false;
    for (int i = valueIndex; i < valueIndex + count; ++i) {
        keyed = keyed || animation.hasKey(i, time_);
    }
    for (int i = valueIndex; i < valueIndex + count; ++i) {
        if (stack_.instances()[static_cast<std::size_t>(index)].animation.hasKey(i, time_) == keyed) {
            stack_.toggleKey(index, i, time_);
        }
    }
    showParameters(index);
    notifyChanged();
    return true;
}

bool EffectsPanel::jumpToKey(int direction) {
    const int index = graph_->selectedIndex();
    if (index < 0 || index >= stack_.size()) {
        return false;
    }
    const std::vector<std::int64_t> keys = keyFramesOf(stack_.instances()[static_cast<std::size_t>(index)]);
    const auto here = direction < 0 ? std::lower_bound(keys.begin(), keys.end(), time_) : std::upper_bound(keys.begin(), keys.end(), time_);
    if (direction < 0 ? here == keys.begin() : here == keys.end()) {
        return false;
    }
    const std::int64_t key = direction < 0 ? *(here - 1) : *here;
    if (jumpHandler_) {
        jumpHandler_(key); // the owner moves the playhead and calls setTime()
    } else {
        setTime(key);
    }
    return true;
}

void EffectsPanel::showRefusal() {
    graphStatus_->setText(tr("This parameter is animated and has no keyframe at this frame: set "
                             "one with its diamond, or turn on Auto-Key."));
}

void EffectsPanel::setClipRange(qint64 firstSourceFrame, qint64 frameCount) {
    clipStart_ = firstSourceFrame;
    keyStrip_->setRange(firstSourceFrame, frameCount);
    roto_->setRange(firstSourceFrame, frameCount);
    curvePanel_->editor()->setRange(firstSourceFrame, frameCount);
}

void EffectsPanel::setFormat(const FrameRate& rate, const QSize& picture) {
    rate_ = rate;
    picture_ = picture;
}

EffectContext EffectsPanel::contextHere() const {
    EffectContext context;
    context.frame = context.sourceFrame = time_;
    context.rate = rate_;
    context.pictureSize = picture_;
    context.pictureAspect = picture_.isEmpty() ? 0.0F : static_cast<float>(picture_.width()) / static_cast<float>(picture_.height());
    return context;
}

std::shared_ptr<const RotoDocument> EffectsPanel::rotoDocument(int index) const {
    if (index < 0 || index >= stack_.size()) {
        return nullptr;
    }
    const EffectInstance& node = stack_.instances()[static_cast<std::size_t>(index)];
    const EffectDefinition* effect = EffectCatalog::instance().find(node.effectId);
    const RotoContent content = effect ? effect->rotoContent() : RotoContent::None;
    return content == RotoContent::None ? nullptr
           : node.roto                  ? node.roto
                                        : std::make_shared<const RotoDocument>(content == RotoContent::Shapes ? RotoDocument::ellipse() : RotoDocument());
}

RotoMotion EffectsPanel::rotoMotion(int index) const {
    const EffectContext context = contextHere();
    return RotoMotion::at(stack_.motionInto(index, context), context.pictureAspect > 0.0F ? static_cast<double>(context.pictureAspect) : 16.0 / 9.0);
}

bool EffectsPanel::editRoto(int index, const std::function<void(RotoDocument&, const RotoMotion&)>& edit) {
    const std::shared_ptr<const RotoDocument> before = rotoDocument(index);
    if (!before) {
        return false;
    }
    auto after = std::make_shared<RotoDocument>(*before);
    edit(*after, rotoMotion(index));
    if (*after == *before || !stack_.setRoto(index, std::move(after))) {
        return false;
    }
    showParameters(graph_->selectedIndex());
    notifyChanged();
    return true;
}

WarpGrid EffectsPanel::warpGridOf(int index) const {
    const std::vector<float> values = valuesAt(index);
    const auto whole = [&values](int at) { return static_cast<int>(values[static_cast<std::size_t>(at)] + 0.5F); };
    const std::shared_ptr<const WarpGrid>& held = stack_.instances()[static_cast<std::size_t>(index)].grid;
    WarpGrid grid = held ? *held : WarpGrid(whole(GridValues::Columns), whole(GridValues::Rows));
    grid.resize(whole(GridValues::Columns), whole(GridValues::Rows));
    return grid;
}

bool EffectsPanel::setWarpGrid(int index, WarpGrid grid) {
    if (!stack_.setGrid(index, std::make_shared<const WarpGrid>(std::move(grid)))) {
        return false;
    }
    showParameters(graph_->selectedIndex());
    notifyChanged();
    return true;
}

WarpMesh EffectsPanel::warpMesh(int index) const {
    const WarpGrid grid = warpGridOf(index);
    return warpPanel_->edited() == WarpGridPanel::Edited::Source ? grid.source() : grid.destination(time_);
}

bool EffectsPanel::setWarpMesh(int index, const WarpMesh& mesh) {
    WarpGrid grid = warpGridOf(index);
    if (warpPanel_->edited() == WarpGridPanel::Edited::Source) {
        grid.setSource(mesh);
    } else {
        if (grid.isAnimated() && !grid.hasKey(time_) && !autoKey()) {
            showRefusal();
            return false;
        }
        grid.setDestination(mesh, time_);
    }
    return setWarpGrid(index, std::move(grid));
}

void EffectsPanel::setFootageLayers(const QStringList& layers) {
    if (layers != footageLayers_) {
        footageLayers_ = layers;
        showParameters(graph_->selectedIndex());
    }
}

QStringList EffectsPanel::layerNames() const {
    QStringList names{ChannelRouting::Rgba};
    names.append(footageLayers_);
    for (const EffectInstance& node : stack_.instances()) {
        const EffectDefinition* effect = EffectCatalog::instance().find(node.effectId);
        if (effect && (effect->id() == QLatin1String("scene3d.render") || effect->simulationOp() == SimulationOp::Subnet)) {
            for (const SceneLayerInfo& layer : SceneLayers) {
                names.append(QLatin1String(layer.name));
            }
        }
        if (effect && effect->channelRole() == ChannelRole::Flow) {
            for (const char* made : OpticalFlow::LayerNames) {
                names.append(QLatin1String(made));
            }
        }
        if (effect && effect->channelRole() == ChannelRole::Shuffle) {
            for (const QString& made : ChannelRouting::Shuffle::parse(node.text).out) {
                if (made != ChannelRouting::Nothing) {
                    names.append(made);
                }
            }
        }
    }
    names.removeAll(QString());
    names.removeDuplicates();
    return names;
}

bool EffectsPanel::setLink(const ParameterLink& link) {
    const int index = graph_->selectedIndex();
    if (!stack_.setLink(index, link)) {
        graphStatus_->setText(tr("That link is not possible (it would create a loop)."));
        return false;
    }
    showParameters(index);
    notifyChanged();
    return true;
}

std::vector<std::pair<int, QString>> EffectsPanel::mathNodes() const {
    std::vector<std::pair<int, QString>> nodes;
    for (const EffectInstance& node : stack_.instances()) {
        const EffectDefinition* effect = EffectCatalog::instance().find(node.effectId);
        if (effect && effect->outputStream() == EffectStream::Curve && node.container == graph_->container()) {
            nodes.emplace_back(node.nodeId, tr("%1 #%2").arg(effect->name()).arg(node.nodeId));
        }
    }
    return nodes;
}

void EffectsPanel::editLink(int valueIndex) {
    const int index = graph_->selectedIndex();
    if (index < 0 || index >= stack_.size()) {
        return;
    }
    const EffectInstance& node = stack_.instances()[static_cast<std::size_t>(index)];
    const EffectDefinition* effect = EffectCatalog::instance().find(node.effectId);
    QString label;
    int first = 0;
    for (const EffectParameter& parameter : effect ? effect->parameters() : std::vector<EffectParameter>{}) {
        if (first == valueIndex) {
            label = parameter.label;
        }
        first += parameter.floatCount();
    }
    const ParameterLink* current = node.links.find(valueIndex);
    auto nodes = mathNodes();
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(),
                               [&node](const auto& entry) { return entry.first == node.nodeId; }),
                nodes.end());
    ParameterLinkDialog dialog(label, current ? *current : ParameterLink{valueIndex, {}, 0}, nodes, this);
    if (dialog.exec() == QDialog::Accepted) {
        setLink(dialog.link());
    }
}

bool EffectsPanel::runNodeAction(int index, EffectNodeGraph::NodeAction action) {
    if (index < 0 || index >= stack_.size()) {
        return false;
    }
    int select = index;
    if (action == EffectNodeGraph::NodeAction::Group) {
        select = stack_.group(graph_->markedEndpoints());
        if (select < 0) {
            return false;
        }
        EffectNodeGraph::autoPlace(stack_); // its two ends
    } else if (action == EffectNodeGraph::NodeAction::Ungroup) {
        if (!stack_.ungroup(index)) {
            return false;
        }
        select = -1;
        EffectNodeGraph::separate(stack_);
    } else if (action == EffectNodeGraph::NodeAction::SwapInputs) {
        if (!stack_.swapInputs(index)) {
            return false;
        }
    } else {
        // The node over / behind what Media Out shows, through a new Merge.
        const int nodeId = stack_.instances()[static_cast<std::size_t>(index)].nodeId;
        select = stack_.composite(nodeId, action == EffectNodeGraph::NodeAction::MergeBehind);
        if (select < 0) {
            return false;
        }
    }
    refreshGraph(select);
    notifyChanged();
    return true;
}

void EffectsPanel::addNodeTools(QWidget* tools) {
    // Before the closing stretch, under the curve plot.
    parameterLayout_->insertWidget(parameterLayout_->count() - 1, tools);
}
