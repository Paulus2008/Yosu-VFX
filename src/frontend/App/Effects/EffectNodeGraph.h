#pragma once

#include "backend/Effects/Stack/EffectStack.h"

#include <QColor>
#include <QGraphicsView>

#include <functional>
#include <utility>
#include <vector>

class EffectNodeItem;
class EffectWireItem;
class QGraphicsPathItem;
class QGraphicsRectItem;
class QMimeData;

// Node view of one clip's effect graph. Media In (the clip's source) and
// Media Out (what the timeline shows) are the start and end pools; effect
// nodes sit anywhere in between and are wired port to port:
//  - drag a node (or a pool) to move it; the position is saved,
//  - drag on the empty canvas: a selection rectangle marks every node it
//    touches (Shift / Ctrl adds; Shift / Ctrl-click toggles one node);
//    dragging a marked node moves the whole group by the same offset, the
//    wires stay; Del removes every marked node; the first marked effect
//    node shows its parameters,
//  - navigation: hold the middle button (wheel) to pan, turn the wheel to
//    zoom around the cursor (MinZoom..MaxZoom); frameAll fits the graph
//    (a new clip is framed); the shortcuts call the same public slots,
//  - drag from an output port to an input port (or the other way round) to
//    connect; an input takes one wire, an output feeds any number,
//  - auto-snap: drop the wire anywhere on a node's body and it clips into
//    the fitting input (EffectStack::bestPort: a mask into the mask port,
//    an image into the first free image port); while dragging, the node
//    and the port it will snap into are highlighted,
//  - nodes show one input port per EffectPort (Merge: Background,
//    Foreground, Mask; effects: Input + Mask; mask generators only the
//    Falloff curve; Math nodes, Background and media nodes none); mask
//    ports and wires are drawn yellow, curve ports and wires green (a curve
//    only connects to a curve port),
//  - click a wire to select it, Del removes it; click a node to select it,
//    Del removes the node (its input is bridged to what it fed),
//  - the node's dot (or a double-click) bypasses it; a double-click on a
//    Simulation Subnet enters it: the view then shows the graph inside
//    (openContainer), with Media In at its left and no Media Out; on a VFX Subnet as
//    well, there the Subnet Input and Output are the two ends; a wire dropped on their
//    "+" makes a port,
//  - Ctrl+G puts the marked nodes into a VFX Subnet,
//  - a node with several outputs has a named port for each,
//  - drop a library entry to add an unconnected module at that place,
//  - drop a still or video from the Media Bin to add a media node there
//    (composite.media; audio is refused),
//  - right-click a node: put an image node (media, Background) over or
//    behind what Media Out shows (a new Merge, EffectStack::composite), or
//    swap Background and Foreground of a merge (EffectStack::swapInputs),
// Nodes Media Out does not depend on are drawn dashed. All edits are
// reported through the handlers; the owner changes the stack and calls
// setStack().
class EffectNodeGraph final : public QGraphicsView {
public:
    // Mime type of a library drag: the effect id as UTF-8.
    static const char* const EffectMimeType;
    // Mime type of a Media Bin drag (besides its file URLs): media type
    // ("image", "video", "audio") and the media id (path), see encodeMedia.
    static const char* const MediaMimeType;
    static QByteArray encodeMedia(const QString& path, const QString& type);
    // False if `data` holds no media of the bin.
    static bool decodeMedia(const QMimeData* data, QString* path, QString* type);
    // Mime type of a node dragged out of the graph (into the Node Viewer):
    // the endpoint (node id, MediaIn, MediaOut) as decimal text.
    static const char* const NodeMimeType;
    static QByteArray encodeNode(int endpoint);
    // False if `data` holds no node of a graph.
    static bool decodeNode(const QMimeData* data, int* endpoint);
    // Node commands of the context menu.
    enum class NodeAction { MergeOver, MergeBehind, SwapInputs, Group, Ungroup };
    // Selection value for "no wire selected".
    static constexpr int NoWire = -100;
    static constexpr qreal MinZoom = 0.2;
    static constexpr qreal MaxZoom = 3.0;
    // One moved endpoint (node id, MediaIn, MediaOut) and its new place.
    struct NodeMove {
        int endpoint;
        QPointF position;
    };

    struct Handlers {
        std::function<void(int)> selected;                  // storage index, -1 = none
        std::function<void(const std::vector<NodeMove>&)> moved; // one drag (a node or a group)
        std::function<void(int, int, int)> connectRequested; // source, target endpoint, port
        std::function<void(int, int)> disconnectRequested;  // target endpoint, port
        std::function<void(int)> bypassToggled;             // storage index
        std::function<void(int)> removeRequested;           // storage index
        std::function<void(const QString&, QPointF)> dropped; // effect id, scene position
        // A still or video from the Media Bin (path = media id, type, scene
        // position); audio is refused before it gets here.
        std::function<void(const QString&, const QString&, QPointF)> mediaDropped;
        // A title or template of the effects library (StackTemplates id, scene position).
        std::function<void(const QString&, QPointF)> templateDropped;
        std::function<void(int, NodeAction)> actionRequested; // storage index, command
        // The endpoint (node id, MediaIn, MediaOut) to show in the Node
        // Viewer: context menu "View in Node Viewer" (a drag out of the
        // graph carries NodeMimeType instead).
        std::function<void(int)> viewRequested;
        std::function<void()> containerChanged; // another graph is shown
    };

    explicit EffectNodeGraph(QWidget* parent = nullptr);
    ~EffectNodeGraph() override;

    // Places every node and pool without a position: a fresh graph in columns
    // from left to right as its wires run, nodes without any in a row below, a
    // node added into a placed graph right of its input (pushing what it
    // feeds to the right). Distances follow the real sizes of the nodes.
    static void autoPlace(EffectStack& stack);
    // Moves nodes that stand on each other apart, to the right; false if
    // there were none. For stacks from a project file: placed for the node
    // sizes of an older version or of another font.
    static bool separate(EffectStack& stack);

    void setHandlers(Handlers handlers);
    // The stack must be placed (autoPlace).
    void setStack(const EffectStack& stack, int selected);
    // The graph shown: that inside container `nodeId` (a Simulation or VFX Subnet), or the
    // main one (0).
    void openContainer(int nodeId);
    // One level up: the graph the container shown lies in.
    void leaveContainer();
    int container() const noexcept { return container_; }
    // What the caches of the containers are (NodeContent::Baked ...): they say so.
    using CacheStates = std::vector<std::pair<int, std::size_t>>; // node id, status
    void setCacheStates(const CacheStates& states);
    int selectedIndex() const noexcept { return selected_; }
    // Target endpoint and port of the selected wire, or NoWire.
    int selectedWire() const noexcept { return selectedWire_; }
    int selectedWirePort() const noexcept { return selectedWirePort_; }
    int nodeCount() const noexcept { return static_cast<int>(nodes_.size()); }
    int wireCount() const noexcept { return static_cast<int>(wires_.size()); }

    // Selection: every marked endpoint (the group a drag moves), all / none.
    std::vector<int> markedEndpoints() const;
    void selectAll();
    void clearSelection();
    // Navigation. zoomAt keeps the scene point under `viewportPos` in place;
    // the steps (shortcuts) zoom around the middle and pan by a fixed step
    // (dx, dy in -1..1, the direction the view looks to).
    qreal zoom() const noexcept { return zoom_; }
    void zoomAt(qreal factor, const QPointF& viewportPos);
    void zoomBy(qreal factor);
    void zoomIn();
    void zoomOut();
    void resetZoom();
    void pan(const QPointF& viewportDelta);
    void panStep(int dx, int dy);
    void frameAll();
    bool isPanning() const noexcept { return panning_; }
    // Not the huge canvas: the graph takes the room it is given.
    QSize sizeHint() const override { return minimumSizeHint(); }
    // Scene positions (tests, drag simulation): node `index` (top left),
    // the middle of a node's body, the port of an endpoint (node id or one of
    // its outputs, MediaIn, MediaOut; `port` = input port) and the middle of the wire
    // into `port` of `target`.
    QPointF nodePosition(int index) const;
    QPointF nodeCentre(int endpoint) const;
    QPointF portPosition(int endpoint, bool output, int port = EffectPorts::Main) const;
    QPointF wireMidpoint(int target, int port = EffectPorts::Main) const;
    // The frame of a node and the space each of its texts takes (title, port
    // names, status, dock names): they never touch each other or a port.
    QRectF nodeBody(int endpoint) const;
    std::vector<QRectF> textAreas(int endpoint) const;
    // Where a wire dragged out of an output (`fromOutput`) or an input of
    // `from` would connect if released at `scenePos` (tests and the
    // highlight): the other endpoint and its input port, or false.
    bool snapTarget(int from, bool fromOutput, int fromPort, const QPointF& scenePos,
                    int* endpoint, int* port) const;
    // The colour of a port and its wires by stream: masks yellow (inputs,
    // mask outputs and their wires alike), curves green, motion violet,
    // camera tracks pink, particles orange, volumes teal, pictures grey.
    static QColor portColour(EffectStream stream);
    // The tooltip of the port at `scenePos` (EffectCatalog::portHint /
    // outputHint: what it takes, from which sources; for a yellow Mask port
    // which formats carry alpha), empty off any port.
    QString portToolTip(const QPointF& scenePos) const;
    // While a wire is dragged: whether the port at the endpoint would take
    // it (a ring in its colour; the others fade). Normal when no drag runs.
    enum class PortState { Normal, Compatible, Incompatible };
    PortState portState(int endpoint, bool output, int port = EffectPorts::Main) const;
    // A node dragged this far out of the view (viewport position) leaves
    // the graph as a NodeMimeType drag (Node Viewer) instead of moving.
    static constexpr qreal DragOutMargin = 12.0;
    bool isDragOut(const QPointF& viewportPos) const;

    // Called by the items.
    void nodeClicked(EffectNodeItem* node, Qt::KeyboardModifiers modifiers);
    void nodeDragged(EffectNodeItem* node);
    void nodeReleased(EffectNodeItem* node);
    void nodeBypassClicked(EffectNodeItem* node);
    void nodeDoubleClicked(EffectNodeItem* node);
    void wireClicked(EffectWireItem* wire);

protected:
    bool event(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    bool viewportEvent(QEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void drawBackground(QPainter* painter, const QRectF& rect) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    struct PortHit {
        EffectNodeItem* node = nullptr;
        bool output = false;
        int port = EffectPorts::Main; // input port index, or number of the output
        int source() const; // the endpoint of the output
    };
    using Snap = PortHit; // where a pending wire would land

    PortHit portAt(const QPointF& scenePos) const;
    EffectNodeItem* nodeAt(const QPointF& scenePos) const;
    // Starts the drag out of the graph when the grabbed node left the view.
    bool startNodeDragOut(const QPointF& viewportPos);
    Snap snapAt(const PortHit& from, const QPointF& scenePos) const;
    void showSnap(const Snap& snap);
    // Drag feedback: the colour of the dragged stream, the ports that take it.
    QColor dragColour(const PortHit& from) const;
    void markCompatible(const PortHit& from);
    void clearCompatible();
    EffectNodeItem* itemOf(int endpoint) const;
    void updateWires();
    // Marks: the drawn state of every item follows marked_.
    bool isMarked(const EffectNodeItem* node) const;
    int primaryOfMarks() const; // first marked effect node, -1
    void showMarks();
    void markIn(const QRectF* area, std::vector<EffectNodeItem*> base); // nullptr = all
    void endMarquee();
    void finishMarquee();
    void endPan();
    // Viewport <-> scene (fractional, through the view transform).
    QPointF toScene(const QPointF& viewportPos) const;
    QPointF toViewport(const QPointF& scenePos) const;
    void setSelection(int node, int wire, int wirePort = EffectPorts::Main);
    bool isContainer(int endpoint) const; // it has a graph inside
    bool canGroup() const;
    int indexOf(const EffectNodeItem* node) const; // storage index
    EffectNodeItem* itemAtIndex(int index) const;
    void finishConnection(const QPointF& scenePos);

    QGraphicsScene* scene_ = nullptr;
    EffectNodeItem* input_ = nullptr;
    EffectNodeItem* output_ = nullptr;
    std::vector<EffectNodeItem*> nodes_; // of the graph shown, by storage index
    std::vector<EffectWireItem*> wires_;
    int container_ = 0;
    CacheStates cacheStates_;
    int selected_ = -1;
    int selectedWire_ = NoWire;
    int selectedWirePort_ = EffectPorts::Main;
    // The shown stack: ports, streams and auto-connection.
    EffectStack stack_;
    // Connection being dragged out of a port, and where it would snap.
    PortHit dragFrom_;
    EffectNodeItem* highlighted_ = nullptr;
    QGraphicsPathItem* pendingWire_ = nullptr;
    // Marked group (selection rectangle, Shift / Ctrl-click), the open
    // rectangle and what it adds to, a click into a group.
    std::vector<EffectNodeItem*> marked_;
    QGraphicsRectItem* marquee_ = nullptr;
    QPointF marqueeOrigin_;
    std::vector<EffectNodeItem*> marqueeBase_;
    bool collapseOnRelease_ = false;
    bool movingGroup_ = false;
    // Navigation.
    qreal zoom_ = 1.0;
    bool panning_ = false;
    QPointF panLast_;
    bool frameWhenShown_ = false;
    Handlers handlers_;
};
