#pragma once

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "EffectChain.h"
#include "CameraBakeHistory.h"
#include "EffectKeyframes.h"
#include "ParameterLinks.h"
#include "backend/Effects/Roto/RotoDocument.h"
#include "backend/Effects/Warp/WarpGrid.h"
#include "backend/Tracking/Model/MotionTrack.h"
#include "backend/Tracking/Camera/CameraTrackData.h"

#include <QHash>
#include <QJsonArray>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

// One effect node of a clip's graph: catalog id, parameter values
// (EffectDefinition order, Color = 3 floats), an on/off switch (bypass)
// and its place in the graph. Plain data, saved in the project.
struct EffectInstance {
    QString effectId;
    std::vector<float> values;
    bool enabled = true;
    // Graph: unique id within the stack (> 0; 0 = not assigned yet, the
    // stack assigns one) and what feeds each input port
    // (EffectStack::MediaIn, a node id or EffectStack::Unconnected):
    // `input` the main port (Background of a merge), `second` the second
    // picture (Foreground of a merge), `mask` the mask port. Ports the
    // effect does not have stay Unconnected. The position in the node view
    // is only meaningful when `placed`.
    int nodeId = 0;
    // The container the node lies in (a Simulation Subnet or a VFX Subnet, which may lie
    // in another one); 0 = the graph itself.
    int container = 0;
    int input = -1;
    int second = -1;
    int mask = -1;
    // The Motion port (EffectPorts::Motion): a tracker node feeding a
    // Transform or Merge node.
    int motion = -1;
    // The nodes one template brought in share a number of their own; 0: added one by one.
    int part = 0;
    // The docks of Render 3D (EffectPorts::MeshDock, LightDock, CameraDock):
    // the managers docked below it.
    std::array<int, 3> docks{-1, -1, -1};
    // Of a growing list of inputs (EffectDefinition::inputList): what feeds the ports from
    // EffectPorts::Count on, up to the last one in use.
    std::vector<int> list;
    float x = 0.0F;
    float y = 0.0F;
    bool placed = false;
    // Media nodes (EffectDefinition::usesMedia): the project media id, i.e.
    // the path of the item in the Media Bin. Empty for every other node.
    QString media;
    // The Text parameter of the effect (EffectParameter::Kind::Text: the
    // expression of a Math node); empty for effects without one.
    QString text;
    // The Font parameter (EffectParameter::Kind::Font); empty: the font of
    // the system.
    QString font;
    // Keyframes of animated floats (index into `values`), on the exact
    // frame grid of EffectContext::sourceFrame. Floats without keys use
    // `values`.
    EffectAnimation animation;
    // Expressions driving floats of `values`, evaluated after the keyframes.
    ParameterLinks links;
    // The shapes or strokes of a Roto or RotoPaint node (null = the ellipse a
    // Roto node starts with, or no strokes).
    std::shared_ptr<const RotoDocument> roto;
    // The grid of a GridWarp node (null = the regular one: nothing moves).
    std::shared_ptr<const WarpGrid> grid;
    // Tracker nodes: the measured motion of the clip (the analysis cache,
    // saved with the project as "track"). The keys on the node's result
    // values are written from it; rendering only reads the keys. Shared and
    // immutable like the stack itself; null = not analysed.
    std::shared_ptr<const MotionTrack> track;
    // Camera Tracker (3D) nodes: features, solve and aligned camera
    // (CameraTrackAnalysis, saved as "cameraTrack"); a Camera 3D wired to
    // the node's output reads the aligned camera. Null = not analysed.
    std::shared_ptr<const CameraTrackAnalysis> cameraTrack;
    // Camera Tracker (3D) nodes: what Bake to Keyframes replaced, newest
    // last (CameraBakeHistory, saved as "bakeHistory"), for Undo Bake. Kept
    // across analyses, Clear and project saves; null = nothing to undo.
    std::shared_ptr<const CameraBakeHistory> bakeHistory;

    // `values` with the animation evaluated at `frame` (sourceFrame), complete
    // also for a node saved before its effect got more parameters.
    std::vector<float> valuesAt(std::int64_t frame) const;
    // Gives such a node its missing values (before an edit by index).
    void completeValues();
    // Sets float `index` to `value` as seen at `frame`: a static float
    // changes `values`; an animated one updates its key at `frame`, adds
    // one there with `autoKey`, else the edit is rejected.
    KeyedEdit editValue(int index, float value, std::int64_t frame, bool autoKey);
    // Adds a key for float `index` at `frame` with the value shown there,
    // or removes the key there. True if a key exists afterwards.
    bool toggleKey(int index, std::int64_t frame);

    // The source of port `port` (EffectPorts), -1 for an unknown port.
    int inputAt(int port) const noexcept {
        return port == EffectPorts::Main ? input
               : port == EffectPorts::Second ? second
               : port == EffectPorts::Mask ? mask
               : port == EffectPorts::Motion ? motion
               : isDock(port)                ? docks[static_cast<std::size_t>(port - EffectPorts::MeshDock)]
               : port >= EffectPorts::Count && port < portCount() ? list[static_cast<std::size_t>(port - EffectPorts::Count)]
                                                                  : -1;
    }
    // Ports from here on are open.
    int portCount() const noexcept { return EffectPorts::Count + static_cast<int>(list.size()); }
    void disconnectAll() noexcept {
        input = second = mask = motion = -1;
        docks.fill(-1);
        list.clear();
    }
    void setInputAt(int port, int source) {
        if (port == EffectPorts::Main) {
            input = source;
        } else if (port == EffectPorts::Second) {
            second = source;
        } else if (port == EffectPorts::Mask) {
            mask = source;
        } else if (port == EffectPorts::Motion) {
            motion = source;
        } else if (isDock(port)) {
            docks[static_cast<std::size_t>(port - EffectPorts::MeshDock)] = source;
        } else if (port >= EffectPorts::Count) {
            list.resize(static_cast<std::size_t>(std::max(portCount(), port + 1) - EffectPorts::Count), -1);
            list[static_cast<std::size_t>(port - EffectPorts::Count)] = source;
            while (!list.empty() && list.back() == -1) {
                list.pop_back();
            }
        }
    }
    static constexpr bool isDock(int port) noexcept {
        return port >= EffectPorts::MeshDock && port <= EffectPorts::CameraDock;
    }

    bool operator==(const EffectInstance& other) const {
        return effectId == other.effectId && values == other.values && enabled == other.enabled &&
               nodeId == other.nodeId && container == other.container && part == other.part && input == other.input && second == other.second &&
               mask == other.mask && motion == other.motion && docks == other.docks && list == other.list &&
               placed == other.placed &&
               media == other.media && text == other.text && font == other.font && animation == other.animation &&
               links == other.links &&
               (roto == other.roto || (roto && other.roto && *roto == *other.roto)) &&
               (grid == other.grid || (grid && other.grid && *grid == *other.grid)) &&
               (track == other.track || (track && other.track && *track == *other.track)) &&
               (cameraTrack == other.cameraTrack ||
                (cameraTrack && other.cameraTrack && *cameraTrack == *other.cameraTrack)) &&
               (bakeHistory == other.bakeHistory ||
                (bakeHistory && other.bakeHistory && *bakeHistory == *other.bakeHistory)) &&
               (!placed || (x == other.x && y == other.y));
    }
};

// Position of the Media In / Media Out pool in the node view.
struct EffectGraphPoint {
    float x = 0.0F;
    float y = 0.0F;
    bool placed = false;

    bool operator==(const EffectGraphPoint& other) const {
        return placed == other.placed && (!placed || (x == other.x && y == other.y));
    }
};

// The effect graph of one clip, in the working colour space between the
// input -> working and the working -> output transform.
//
// Media In (the clip's source) and Media Out (what the timeline shows) are
// the fixed start and end. Every node has one output and the input ports
// its effect declares (EffectDefinition::inputPorts): usually a main image
// input plus an optional mask; a merge has Background, Foreground and Mask;
// mask generators only an optional Falloff (a Curve from a Math node, never a
// picture: canConnect keeps the two apart). An output may feed any number of inputs, an
// input takes one connection. What Media Out depends on (through every
// port) is rendered; nodes it does not depend on (freshly dropped modules,
// dead branches) are kept but cost nothing. If Media Out or a required
// port on the way is open, Media Out shows a transparent picture, never the
// unprocessed clip or an earlier result: what is shown is always what the
// wiring says (outputState(), isConnected()).
//
// chain() compiles the graph into a stack program of compute passes for
// one frame (EffectChain.h); the GPU runs it in the viewer and in the
// export. A node that feeds several inputs is computed once per frame
// (Store / Load). Unknown ids (projects from newer versions) are kept but
// skipped.
//
// The serial operations (append, insert, move, remove) keep their old
// meaning on a plain chain: insert(i) places the node at position i of the
// path, move() reorders it, remove() bridges the gap.
class EffectStack final {
public:
    // Endpoints of a connection besides node ids.
    static constexpr int MediaIn = 0;
    static constexpr int MediaOut = -2;
    static constexpr int Unconnected = -1;
    // A node with several outputs (a Simulation Subnet) has an endpoint for each:
    // its id + output * OutputStep. The first one is the id itself, and whoever
    // looks up a node by an endpoint gets the node.
    static constexpr int OutputStep = 1 << 20;
    static constexpr int endpointOf(int nodeId, int output) noexcept { return nodeId + output * OutputStep; }
    static constexpr int nodeOfEndpoint(int endpoint) noexcept { return endpoint > 0 ? endpoint % OutputStep : endpoint; }
    static constexpr int outputOfEndpoint(int endpoint) noexcept { return endpoint > 0 ? endpoint / OutputStep : 0; }

    // A new node of `effectId` with default values and default text (not
    // connected, no id yet); an empty effectId if the id is unknown.
    static EffectInstance instanceOf(const QString& effectId);
    // Adds an effect with default values at the end of the path (before
    // Media Out); false for unknown ids.
    bool append(const QString& effectId);
    void append(EffectInstance instance);
    // Inserts before the node at storage index `index` (clamped to
    // 0 .. size()), linked into the path at that node.
    void insert(int index, EffectInstance instance);
    // Adds a node with no connections (a module dropped into the graph). A new
    // container gets what it needs inside (SimulationGraph::contentsOfNew).
    // Returns its storage index.
    int addUnconnected(EffectInstance instance);
    // Adds the nodes of `other` with the wires between them and those from Media In.
    // Returns the storage index of its output node (-1: none).
    int addNodes(const EffectStack& other);
    // The same, behind this graph: what `other` takes from Media In is what went into
    // Media Out here, and its own output goes there now.
    void appendGraph(const EffectStack& other);
    // The outputs of a node: endpoint, name (empty: it has only one), stream.
    struct Output {
        int endpoint = Unconnected;
        QString label;
        EffectStream stream = EffectStream::Image;
    };
    std::vector<Output> outputsOf(int nodeId) const;
    // The nodes that lie in `container`; storage indices.
    std::vector<int> nodesIn(int container) const;
    // A Simulation Subnet at `context`: what it simulates and the frame wanted, for
    // its bake. Null for other nodes. `node`: the row of it in the recipe.
    std::shared_ptr<const SceneRecipe> simulationOf(int nodeId, const EffectContext& context, std::size_t* node) const;
    // Storage index of node `nodeId` (or of an endpoint of it), or -1.
    int indexOfNode(int nodeId) const;
    // Puts nodes of one graph into a new VFX container (SubnetGraph.h) that takes their
    // place: every wire into and out of the group gets a port, the picture stays the
    // same. Returns its storage index; -1: nothing that can be grouped.
    int group(const std::vector<int>& nodeIds);
    // The other way round: what lies in the container takes its place.
    bool ungroup(int index);
    // This graph without VFX containers: every wire goes where it leads, the nodes keep
    // their storage indices. With a context the containers baked for it are replaced by
    // their pictures. What renders a graph works on this.
    EffectStack flattened(const EffectContext* context = nullptr) const;
    bool hasContainers() const;
    // The identity of what VFX container `nodeId` puts out (SubnetGraph::identityOf).
    std::uint64_t containerIdentity(int nodeId, const EffectContext& context) const;
    // Removes a node; whatever it fed is fed by its input instead. A container goes
    // with everything in it.
    bool remove(int index);
    // Storage reorder; on a plain chain the path follows.
    bool move(int from, int to);
    // Swaps the node with its neighbour on the path (delta -1 = earlier,
    // +1 = later), positions included. Returns its new storage index, or -1.
    int moveAlongPath(int index, int delta);
    bool setEnabled(int index, bool enabled);
    bool setValues(int index, std::vector<float> values);
    // The Text parameter of node `index` (EffectInstance::text).
    bool setText(int index, QString text);
    bool setFont(int index, QString family);
    // The picture a media node shows (EffectInstance::media).
    bool setMedia(int index, QString media);
    // Every media node that shows `media` shows `replacement`. True if any did.
    bool replaceMedia(const QHash<QString, QString>& names);
    // Values, keys and analysis cache of node `index` at once (the tracker
    // writing its result); id, ports and position stay.
    bool setNodeData(int index, std::vector<float> values, EffectAnimation animation,
                     std::shared_ptr<const MotionTrack> track);
    // The analysis of a Camera Tracker (3D) node `index` (null clears it).
    bool setCameraTrack(int index, std::shared_ptr<const CameraTrackAnalysis> analysis);
    bool setBakeHistory(int index, std::shared_ptr<const CameraBakeHistory> history);
    bool setPosition(int index, float x, float y);
    // Links float link.valueIndex of node `index` to an expression and / or a
    // Math node (an empty link removes it). False for an unknown node or
    // value, a node that is no Math node, or a loop.
    bool setLink(int index, const ParameterLink& link);
    // The shapes or strokes of a Roto or RotoPaint node.
    bool setRoto(int index, std::shared_ptr<const RotoDocument> roto);
    // One node on its own, its ports open: its passes with the values, keys and links
    // of the frame, px in those of the picture. False if they are rejected.
    static bool appendNode(const EffectInstance& node, EffectContext context, EffectChain* chain);
    // The motion of tracker `nodeId` at a frame, wired or not; none for another
    // node or a bypassed one.
    std::optional<MotionMatrix> motionOf(int nodeId, const EffectContext& context) const;
    // The motion of the tracker on the Motion port of node `index`; none while
    // it is open.
    std::optional<MotionMatrix> motionInto(int index, const EffectContext& context) const;
    // The grid of a GridWarp node.
    bool setGrid(int index, std::shared_ptr<const WarpGrid> grid);
    // Every value of `node` at a frame as its effect gets it: keyframes,
    // then links, completed and clamped (without EffectContext::pixelScale).
    std::vector<float> valuesOf(const EffectInstance& node, const EffectContext& context) const;
    // Keyframe-aware edit of float `valueIndex` of node `index` at `frame`
    // (EffectInstance::editValue); Rejected for an unknown node.
    KeyedEdit editValue(int index, int valueIndex, float value, std::int64_t frame, bool autoKey);
    bool toggleKey(int index, int valueIndex, std::int64_t frame);
    // Every key of every node moved to another timeline rate (the stack's
    // frames are frames of the timeline rate).
    EffectStack rescaled(const FrameRate& from, const FrameRate& to) const;
    // EffectAnimation::moveKeys() on every node.
    EffectStack withKeysMoved(const std::function<std::int64_t(std::int64_t)>& place) const;
    // True if a node has keys.
    bool isAnimated() const;

    // Composites node `nodeId` (an image, e.g. a media or Background node)
    // with what Media Out shows: a new Merge goes in front of Media Out, the
    // node as its Background (`behind`) or Foreground, the former output on
    // the other input. Returns the merge's storage index, or -1.
    int composite(int nodeId, bool behind);
    // Swaps Background and Foreground of node `index` (its Main and Second
    // image inputs). False if it has no two image inputs.
    bool swapInputs(int index);

    // Connections. `source` is MediaIn or a node id, `target` a node id or
    // MediaOut, `port` one of the target's input ports (EffectPorts; Media
    // Out has only Main). Rejected (false) for unknown endpoints or ports
    // and cycles (but through a delayed port); an input that is already connected
    // is replaced.
    bool connect(int source, int target, int port = EffectPorts::Main);
    // Removes the connection into `port` of `target` (node id or MediaOut).
    bool disconnect(int target, int port = EffectPorts::Main);
    // What feeds `port` of `target`: MediaIn, a node id or Unconnected.
    int sourceOf(int target, int port = EffectPorts::Main) const;
    bool canConnect(int source, int target, int port = EffectPorts::Main) const;
    // Auto-connection (a wire dropped on a node's body): the port of
    // `target` that `source` should go into, or -1 if none fits. A mask
    // stream goes to the mask port; an image to the first free image port
    // (Main, then Second), else into Main. Ports that would form a loop are
    // skipped.
    int bestPort(int source, int target) const;
    // Input ports of node `nodeId` (Main only for Media Out and unknown
    // effects).
    std::vector<EffectPort> portsOf(int target) const;
    // Of a node with a growing list of inputs: how many it shows, those in use and one
    // more; 0: it has no such list.
    int slotsOf(int nodeId) const;
    // Stream that `endpoint` (MediaIn or a node id) puts out.
    EffectStream streamOf(int endpoint) const;

    const EffectGraphPoint& mediaInPosition() const noexcept { return mediaIn_; }
    const EffectGraphPoint& mediaOutPosition() const noexcept { return mediaOut_; }
    // How the alpha of Media In is to be read (Stack/AlphaState.h).
    AlphaSetting mediaInAlpha() const noexcept { return mediaInAlpha_; }
    void setMediaInAlpha(AlphaSetting setting) noexcept { mediaInAlpha_ = setting; }
    void setMediaInPosition(float x, float y);
    void setMediaOutPosition(float x, float y);

    // Storage indices of the main path (the main input of every node from
    // Media Out back to Media In or a generator), Media In side first.
    // *connected = isConnected().
    std::vector<int> renderPath(bool* connected = nullptr) const;
    bool isConnected() const;
    // Why Media Out shows nothing: MediaOutOpen (no wire into Media Out),
    // InputOpen (a required port on the way is open, or a loop; *openNode =
    // the node with the open port, -1 if none can be named). Anything but
    // Connected renders a transparent picture (chain()).
    enum class OutputState { Connected, MediaOutOpen, InputOpen };
    OutputState outputState(int* openNode = nullptr) const;
    // Storage indices of every node Media Out depends on (empty if not
    // connected).
    std::vector<int> renderedNodes() const;
    // The scene that really arrives at Media Out: the enabled Render 3D
    // node on the rendered path nearest to Media Out whose Scene port
    // carries a valid 3D subgraph, as its recipe (values at this frame,
    // render options of that node; cards as SceneOp::Card rows). Null when
    // the graph is not connected or no scene reaches the end. The viewer's
    // 3D mode is offered exactly when this is non-null. Docked managers are
    // resolved into it; a gap (Camera Manager without a slot, tracked camera
    // without a solve here) never empties it: the view holds the nearest
    // solved camera or the scene's own (only the 2D picture is empty).
    // *renderNode: the Render 3D node's id.
    std::shared_ptr<const SceneRecipe> sceneAtOutput(const EffectContext& context,
                                                     int* renderNode = nullptr) const;
    // The samples that arrive at Media Out: of a deep node, Deep To Image or
    // Render 3D there. Null if it gets a picture that has none.
    std::shared_ptr<const DeepRecipe> deepAtOutput(const EffectContext& context) const;
    // The scene node `endpoint` puts out, as the 3D view shows it (gaps
    // held like sceneAtOutput; no render options). Null for other nodes.
    std::shared_ptr<const SceneRecipe> sceneOfNode(const EffectContext& context, int endpoint) const;
    // True if node `index` is rendered.
    bool isRendered(int index) const;

    bool isEmpty() const noexcept { return instances_.empty(); }
    // Nothing a clip would have to keep: no node, no setting of Media In.
    bool isDefault() const noexcept { return isEmpty() && mediaInAlpha() == AlphaSetting::Auto; }
    int size() const noexcept { return static_cast<int>(instances_.size()); }
    const std::vector<EffectInstance>& instances() const noexcept { return instances_; }

    // True if an enabled rendered effect depends on the frame.
    bool isTimeDependent() const;
    // Compute passes of the rendered graph for one frame (bypassed nodes
    // pass their main input on). An
    // effect whose passes are rejected (invalid parameters) is left out as
    // a whole; *complete reports it. There is no limit on passes or
    // parameters. Not connected = one transparent Fill (EffectChain::blank());
    // an empty stack has no passes (the clip as it is).
    EffectChain chain(const EffectContext& context, bool* complete = nullptr) const;

    // How far beyond the format the raster of the rendered graph must reach
    // (EffectDefinition::overscan); 0 for almost all.
    float overscan(const EffectContext& context) const;

    // An array of nodes (id, values, enabled, node, input, second, mask,
    // motion, docks, x, y; "container" inside one; "media" for media nodes, "animation" for keyframes, see
    // EffectAnimation::toJson, "links" for expressions, "roto" for shapes
    // and strokes, "grid" for warp grids, "track" for analysed trackers, see
    // MotionTrack::toJson) plus one trailing graph entry without "id"
    // (Media Out link and pool positions), which older versions skip.
    // Arrays without graph data load as a chain in array order.
    QJsonArray toJson() const;
    static EffectStack fromJson(const QJsonArray& array);

    bool operator==(const EffectStack& other) const {
        return instances_ == other.instances_ && output_ == other.output_ &&
               mediaIn_ == other.mediaIn_ && mediaOut_ == other.mediaOut_ &&
               mediaInAlpha_ == other.mediaInAlpha_;
    }
    bool operator!=(const EffectStack& other) const { return !(*this == other); }

private:
    int nextNodeId() const;
    void fillContainer(int nodeId);
    // Of a "+": makes the port and says which; the port itself for all others.
    int settledPort(int source, int target, int port);
    int settledOutput(int source, int target, int port);
    // Ports of container `nodeId` that are wired neither inside nor outside go.
    void prunePorts(int nodeId);
    // What feeds an output of a VFX container or its Subnet Input: one step further up.
    int sourceThrough(int endpoint) const;
    // The node that makes what `endpoint` puts out, through every container.
    int sourceBehind(int endpoint) const;
    // True if a wire may go from `source` to `target`: both in the same graph.
    bool sameGraph(int source, int target) const;
    void assignId(EffectInstance& instance) const;
    // True if the path is the whole storage in order.
    bool isPlainChain() const;
    void relinkAsChain();
    // Links an assigned node in front of Media Out.
    void linkAtEnd(EffectInstance& instance);
    // True if `node` lies upstream of (or is) `start` through any port
    // (cycle check); delayed ports are not followed.
    bool reaches(int start, int node) const;

    std::vector<EffectInstance> instances_;
    int output_ = MediaIn; // what feeds Media Out
    EffectGraphPoint mediaIn_;
    EffectGraphPoint mediaOut_;
    AlphaSetting mediaInAlpha_ = AlphaSetting::Auto;
};
