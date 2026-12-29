#pragma once

#include "ClipTargetSelector.h"
#include "EffectNodeGraph.h"
#include "backend/Effects/Stack/AlphaState.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <QWidget>

#include <functional>

class ChannelPanel;
class CryptomattePanel;
class LifeCurvePanel;
class CurvePlot;
class RotoPanel;
class WarpGridPanel;
class KeyframeCurvePanel;
class EffectParameterEditor;
class KeyframeStrip;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class NodeLibraryPanel;
class NodeSearchPopup;
class QVBoxLayout;

// Effects page (VFX): the library with its search (left, NodeLibraryPanel), the node graph of
// one clip (middle: Media In → nodes → Media Out) and the parameters of the
// selected node (right). The graph always belongs to a single clip (the
// topmost at the playhead, or the one chosen in the clip selector); there
// are no timeline-wide effects. Library entries are dragged into the graph
// as unconnected modules, or added into the path after the selected node
// (double-click, "Add Node"). Transitions are not here: they live on the
// cuts and clip ends of the Edit page. Every change is reported as the
// whole new stack.
//
// Keyframes: Number and Color parameters are animated per node (EffectAnimation) on
// the clip's source frames (setTime: the frame at the playhead). The
// diamond of a parameter sets / deletes the key at that frame; editing an
// animated parameter changes its key there, or adds one with Auto-Key,
// else it is refused with a hint. Previous / next key jump the playhead
// (jump handler). Stills and videos dropped from the Media Bin become
// media nodes (composite.media) that reference the bin item. Below it all,
// the key time line (KeyframeStrip) spans the edited clip and marks the
// selected node's keys with white lines.
//
// "Curves" opens the curve editor (KeyframeCurvePanel) above that time line,
// "f" on a parameter its expression or Math node (ParameterLinkDialog). Roto
// and RotoPaint show their layers under the parameters (RotoPanel), a Grid
// Warp the tools of its grid (WarpGridPanel), Shuffle and Channel Copy their
// routing (ChannelPanel).
//
// A Math node (Curve output) shows its function under the parameters
// (CurvePlot), evaluated at the current frame. The graph's context menu
// combines an image node with the output (a new Merge, over or behind) or
// swaps a merge's inputs (runNodeAction). A double-click on a Simulation Subnet
// opens the graph inside it; what is added then goes there, a button leads back.
class EffectsPanel final : public QWidget {
public:
    using ChangedHandler = std::function<void(const EffectStack&)>;
    using TargetHandler = ClipTargetSelector::Handler;
    using SelectionHandler = std::function<void(int index)>;
    using JumpHandler = std::function<void(qint64 sourceFrame)>;

    explicit EffectsPanel(QWidget* parent = nullptr);

    // Rebuilds the graph only when nodes or wires change; parameter edits
    // and moves keep the controls (in-place update).
    void setStack(const EffectStack& stack);
    const EffectStack& stack() const noexcept { return stack_; }
    void setChangedHandler(ChangedHandler handler);
    // Clip selector: what the page edits.
    void setTargets(const ClipTargets& targets);
    void setTargetHandler(TargetHandler handler);
    // Adds `effectId` as an unconnected module at a scene position (what a
    // drop from the library does). Returns its storage index, or -1.
    int addModule(const QString& effectId, QPointF position);
    // Adds the nodes of a title or template (StackTemplates), its last one at `position`.
    // Returns the index of that one, or -1.
    int addTemplate(const QString& presetId, QPointF position);
    // The node search (Tab) at the mouse cursor: the picked node is created
    // there (else in the middle of the graph's view) and fed by the selected
    // node (createNode).
    void openNodeSearch();
    // Adds `effectId` at a scene position and wires the output of the
    // selected node (or pool) into its fitting input (EffectStack::bestPort;
    // Merge: Background). One change, so one undo step. -1 if refused.
    int createNode(const QString& effectId, QPointF position);
    // Adds a media node for the bin item `path` (unconnected), or gives it to
    // one that has no picture yet. -1 if refused.
    int addMediaNode(const QString& path, QPointF position);

    // The key time of the edited clip: its source frame at the playhead
    // (EffectContext::sourceFrame). Parameters show their values there.
    void setTime(qint64 sourceFrame);
    // What `time`, `width` and `height` of expressions are (curve plot).
    void setFormat(const FrameRate& rate, const QSize& picture);
    // The edited clip on the key time line below the panel: first source
    // frame (in-point) and length in frames.
    void setClipRange(qint64 firstSourceFrame, qint64 frameCount); // templates begin there, too
    // The node graph (selection and navigation shortcuts act on it).
    EffectNodeGraph* graph() const noexcept { return graph_; }
    qint64 time() const noexcept { return time_; }
    // The layers of the files the graph reads, for the lists of Shuffle and
    // Channel Copy.
    void setFootageLayers(const QStringList& layers);
    // What the files of the clip and of the media say about their alpha.
    void setFootageAlpha(FootageAlpha alpha);
    void setAutoKey(bool on);
    bool autoKey() const;
    int selectedIndex() const;
    void setSelectionHandler(SelectionHandler handler);
    // Selects node `index` (graph and parameters) as a click would.
    void selectNode(int index);
    // "View in Node Viewer" of the graph's context menu: the endpoint (node
    // id, Media In, Media Out); a drag out of the graph goes to the Node
    // Viewer directly (EffectNodeGraph::NodeMimeType).
    using ViewHandler = std::function<void(int endpoint)>;
    void setViewHandler(ViewHandler handler);
    void setJumpHandler(JumpHandler handler);
    // The values of node `index` at the current time.
    std::vector<float> valuesAt(int index) const;
    // Keyframe-aware edits of node `index` at the current time (the viewer's
    // handles use it like the parameter editor). False if refused (an
    // animated value without a key here and Auto-Key off).
    bool editValues(int index, const std::vector<std::pair<int, float>>& edits);
    // After the catalog has other nodes.
    void reloadLibrary();
    // The text of the node, as its editor would set it.
    bool editText(int index, const QString& text);
    // Sets / deletes the key of `count` values from `valueIndex` of the
    // selected node at once (a colour: 3).
    bool toggleKey(int valueIndex, int count = 1);
    // The context-menu commands of the graph on node `index`.
    bool runNodeAction(int index, EffectNodeGraph::NodeAction action);
    CurvePlot* curvePlot() const noexcept { return curvePlot_; }
    RotoPanel* roto() const noexcept { return roto_; }
    // What Roto or RotoPaint node `index` holds, and how its tracker moves it
    // at the current time.
    std::shared_ptr<const RotoDocument> rotoDocument(int index) const;
    RotoMotion rotoMotion(int index) const;
    bool editRoto(int index, const std::function<void(RotoDocument&, const RotoMotion&)>& edit);
    // The grid the viewer edits of Grid Warp node `index` (that of the panel's
    // choice, the destination at this frame).
    WarpMesh warpMesh(int index) const;
    // False if refused (keys, but none here and Auto-Key off).
    bool setWarpMesh(int index, const WarpMesh& mesh);
    // What drives a value of the selected node (EffectStack::setLink).
    bool setLink(const ParameterLink& link);
    // Extra tools under the parameters (the tracker's analysis panel); the
    // owner shows / hides it with the selection.
    void addNodeTools(QWidget* tools);
    // Moves to the previous (-1) / next (+1) key of the selected node.
    bool jumpToKey(int direction);

private:
    void addSelectedLibraryEffect();
    // Adds `instance` at a scene position, fed by endpoint `feed` where that
    // fits (else unconnected), selects it, notifies.
    int addPlaced(EffectInstance instance, QPointF position, int feed = EffectStack::Unconnected);
    // False, with the reason in the status: a node of a simulation outside of one, or
    // a container in a container.
    bool fitsHere(const QString& effectId);
    int firstOutputOf(int index) const;
    EffectContext contextHere() const;
    void refreshGraph(int select);
    void showParameters(int index);
    QStringList layerNames() const;
    // The grid of node `index` with the points its values ask for.
    WarpGrid warpGridOf(int index) const;
    bool setWarpGrid(int index, WarpGrid grid);
    void updateStatus();
    void notifyChanged();
    void showRefusal();
    void editLink(int valueIndex);
    std::vector<std::pair<int, QString>> mathNodes() const;

    NodeSearchPopup* search_ = nullptr; // created on first use
    NodeLibraryPanel* library_ = nullptr;
    EffectNodeGraph* graph_ = nullptr;
    EffectParameterEditor* editor_ = nullptr;
    QLabel* note_ = nullptr; // EffectDefinition::note
    QWidget* mediaIn_ = nullptr; // settings of Media In, shown while no node is selected
    QComboBox* mediaInAlpha_ = nullptr;
    FootageAlpha footageAlpha_;
    ClipTargetSelector* target_ = nullptr;
    QPushButton* leave_ = nullptr; // out of a container
    QLabel* scopeInfo_ = nullptr;
    QLabel* graphStatus_ = nullptr;
    QLabel* parameterTitle_ = nullptr;
    EffectStack stack_;
    bool hasClip_ = false;
    ChangedHandler changedHandler_;
    SelectionHandler selectionHandler_;
    ViewHandler viewHandler_;
    JumpHandler jumpHandler_;
    QCheckBox* autoKey_ = nullptr;
    KeyframeStrip* keyStrip_ = nullptr;
    CurvePlot* curvePlot_ = nullptr;
    KeyframeCurvePanel* curvePanel_ = nullptr;
    RotoPanel* roto_ = nullptr;
    WarpGridPanel* warpPanel_ = nullptr;
    ChannelPanel* channels_ = nullptr;
    CryptomattePanel* crypto_ = nullptr;
    LifeCurvePanel* lifeCurves_ = nullptr;
    QStringList footageLayers_;
    FrameRate rate_{24, 1};
    QSize picture_;
    QVBoxLayout* parameterLayout_ = nullptr;
    qint64 time_ = 0;
    qint64 clipStart_ = 0; // source frame
    int notifiedSelection_ = -2;
};
