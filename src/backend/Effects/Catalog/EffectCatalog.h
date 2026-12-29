#pragma once

#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Effects/Stack/MathCurve.h"
#include "backend/Tracking/Model/MotionMatrix.h"
#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Simulation/SimulationParameters.h"
#include "backend/Time/ClipRetime.h"

#include <QSize>
#include <QString>
#include <QStringList>

#include <array>
#include <memory>
#include <optional>
#include <vector>

struct RotoDocument;
class WarpGrid;
struct MatteGuides;
struct DeepRecipeNode;
struct OfxFrameInput;
struct OfxRecipe;

// Groups of the effect library, in the order the Effects page lists them.
enum class EffectCategory {
    Color,
    BlurSharpen,
    Stylize,
    Overlay,
    Text,
    Composite,
    Deep,
    Transform,
    Motion,
    Mask,
    Keying,
    Transition,
    Scene3D,
    Simulation,
    Plugin // OpenFX, from other makers
};

// What flows along a wire. A mask is an ordinary picture whose alpha is the
// mask value (generators write (m, m, m, m)); any picture can feed a mask
// port, its alpha is used: between Image and Mask the stream only guides
// auto-connection. A Curve is no picture but a function f(x) (MathCurve,
// from a Math node); it only connects to Curve ports (the Falloff of a
// mask), where it is evaluated inside the receiving kernel. A Transform is
// no picture either but a motion matrix per frame (MotionMatrix, from a
// tracker node); it only connects to Transform ports (the Motion port of a
// Transform or Merge node), whose builder applies it (EffectContext::motion).
// Curve and Transform are data streams: they connect only to their own kind.
// A Scene is a 3D scene (Scene3D nodes: Mesh, Camera, Light, Transform,
// Merge); it only connects to Scene ports and becomes a picture in a Render
// 3D node (the bridge into the 2D chain), see Scene3D/Graph/SceneRecipe.h.
// CameraTrack: the solved camera of a Camera Tracker (3D) (CameraTrackData),
// read by the Track input of a Camera 3D.
// Deep: a picture with any number of samples per pixel (Deep/DeepRecipe.h). It
// mixes with pictures: in a picture port it is what a camera sees of it, and a
// picture in a deep port is one sample per pixel at its depth.
// Particles, Volume, Rigid, Liquid, Deformable: inside a Simulation Subnet, up to its Sim Output; the
// container puts them out as a Scene (Stack/SimulationGraph.h). Field: there as well, what
// is where, for forces, sources and glue (Simulation/Fields).
enum class EffectStream { Image, Mask, Curve, Transform, Scene, CameraTrack, Deep, Particles, Volume, Rigid, Liquid, Deformable, Field };

constexpr bool isDataStream(EffectStream stream) noexcept {
    return stream == EffectStream::Curve || stream == EffectStream::Transform ||
           stream == EffectStream::Scene || stream == EffectStream::CameraTrack || stream == EffectStream::Particles ||
           stream == EffectStream::Volume || stream == EffectStream::Rigid || stream == EffectStream::Liquid || stream == EffectStream::Deformable ||
           stream == EffectStream::Field;
}

// Input ports of a node. Index 0 is the main input (Background of a merge),
// 1 the second picture (Foreground of a merge), 2 the mask, 3 the motion (a
// Transform stream from a tracker node). A port index is only a slot: nodes
// without a picture input may use 2 and 3 for other streams (the four
// Scene slots of a manager). 4..6 are the docks of Render 3D, or further
// inputs of 2D nodes.
namespace EffectPorts {
inline constexpr int Main = 0;
inline constexpr int Second = 1;
inline constexpr int Mask = 2;
inline constexpr int Motion = 3;
// Render 3D docks (bottom edge): optional Mesh, Light and Camera Manager.
inline constexpr int MeshDock = 4;
inline constexpr int LightDock = 5;
inline constexpr int CameraDock = 6;
// The same slots on 2D nodes: the matte inputs of a keyer, and the clean
// plate of a node that already has two pictures.
inline constexpr int Garbage = 4;
inline constexpr int Holdout = 5;
inline constexpr int Core = 6;
inline constexpr int Plate = 4;
// And on the Sim Output, whose first three are Particles, Volume and Rigid Bodies.
inline constexpr int Liquid = 4;
inline constexpr int Deformables = 5;
// And on Mesh 3D (Second, Mask and Motion are base colour, metallic, roughness).
inline constexpr int NormalMap = 4;
inline constexpr int EmissionMap = 5;
inline constexpr int MeshProjector = 6;
// And on Height Fog 3D: the curves that take the place of its exponential functions.
inline constexpr int FogUp = 1;
inline constexpr int FogOut = 2;
inline constexpr int Count = 7;
} // namespace EffectPorts

struct EffectPort {
    int index = EffectPorts::Main;
    QString label;
    EffectStream stream = EffectStream::Image;
    // A rendered node with an open required port leaves the graph
    // unconnected (Media Out shows transparent); an open optional port is ignored.
    bool required = true;
    // An optional extension drawn on the bottom edge of the node instead of
    // its left side (the manager docks of Render 3D).
    bool docked = false;
    // Scene ports: only a node of this 3D op connects (a dock takes its
    // manager, a manager slot its generator); none = any scene.
    std::optional<SceneOp> accepts;
    // A required port whose duty port `alternative` may take over: it
    // counts as fed when either is fed (Render 3D: a docked Mesh Manager
    // stands in for the Scene). -1 = none.
    int alternative = -1;
    // An optional picture the node makes itself while the port is open (the
    // clean plate of a keyer): build() then finds the picture of the port
    // before it as the current one (EffectContext::plateWired false).
    bool derived = false;
    // A mask for the analysis of the host, not for the passes of the node:
    // compiled on its own (EffectContext::guides).
    bool guide = false;
    // Reads what was there a step before (simulations): a loop may close here.
    bool delayed = false;
};

// What a node expects of its pictures and hands on (Stack/AlphaState.h).
enum class AlphaRole {
    Straight,        // works on straight alpha, hands on what it gets
    ToPremultiplied, // Premultiply
    ToStraight       // Unpremultiply
};

// Nodes that route channels instead of building passes (Channels/ChannelRouting.h).
// Depth, Velocity: build their passes themselves, with a layer (Copy::Pick in
// their text) as the second picture: of the second input, or of the first while
// that is open.
// Flow: its input with the motion to the next frame as more layers
// (Kernels/OpticalFlow.h). Retime: its input at other times (Motion/Retime.h).
// Frame: its input at one other frame. They fetch other frames of their input,
// which only the compiler can. Crypto: mattes of the ids in its footage
// (ImageIO/CryptomatteNames.h).
enum class ChannelRole { None, Shuffle, Copy, Depth, Velocity, Flow, Retime, Frame, Crypto };
// With layers to choose (ChannelPanel).
constexpr bool isRouted(ChannelRole role) noexcept {
    return role != ChannelRole::None && role != ChannelRole::Flow && role != ChannelRole::Retime && role != ChannelRole::Frame && role != ChannelRole::Crypto;
}
constexpr bool readsLayer(ChannelRole role) noexcept { return role == ChannelRole::Depth || role == ChannelRole::Velocity; }

// What a node with a growing list of pictures makes of them (GraphCompiler::
// compileList): one of them, a mix of two neighbours, all side by side.
enum class ListRole { None, Switch, Dissolve, Sheet };

// Strokes: painted by EffectStack itself (GraphCompiler::compilePaint), which
// fetches the pictures and frames they are taken from.
enum class RotoContent { None, Shapes, Strokes };

// The Alpha Mode of Media In and of a Media node: how the alpha of the
// footage is to be read. Auto: as its file says (AlphaState.h).
enum class AlphaSetting : int { Auto = 0, Premultiplied = 1, Straight = 2 };
inline AlphaSetting alphaSettingOf(int index) noexcept {
    return index == 1 ? AlphaSetting::Premultiplied : index == 2 ? AlphaSetting::Straight : AlphaSetting::Auto;
}
// Its choices in this order.
QStringList alphaSettingNames();

QString effectCategoryName(EffectCategory category);
// Stable id for icons and settings ("color", "blur", ...).
QString effectCategoryId(EffectCategory category);
const std::vector<EffectCategory>& effectCategories();

// One user-facing parameter. Number: one float in [minimum, maximum].
// Choice: an index into `choices`. Color: three floats (r, g, b). Text: no
// float, the node's EffectInstance::text (at most one per effect; the
// expression of a Math node; `multiline`: words, not a formula). Font: no
// float, a family of the system in EffectInstance::font. `fileFilter` (Text only): the text is a file
// path; the editor adds a button that opens the system file dialog with this
// Qt name filter ("3D scenes (*.obj *.usd);;All files (*)").
// `visibleIf` / `visibleFor`: shown only while the Choice parameter with id
// `visibleIf` has one of the indices `visibleFor` (empty id = always). The
// value is kept either way; it only does not matter for the other choices.
struct EffectParameter {
    enum class Kind { Number, Choice, Color, Text, Font };

    QString id;
    QString label;
    Kind kind = Kind::Number;
    float minimum = 0.0F;
    float maximum = 1.0F;
    float defaultValue = 0.0F;
    // What a project saved before the parameter existed means (its value
    // list is shorter); none = the default. New nodes always get the default.
    std::optional<float> missingValue;
    std::array<float, 3> defaultColor{0.0F, 0.0F, 0.0F};
    QStringList choices;
    QString unit;
    QString defaultText;
    QString fileFilter;
    bool multiline = false;
    // Text only: no words but the state of the panel of the node (its routing).
    bool panel = false;
    // Text only: words in a single line, no expression.
    bool words = false;
    // Text only: which line of the node's text it is; -1: all of it. A node has one
    // text, several files are lines of it.
    int line = -1;
    QString visibleIf;
    std::vector<int> visibleFor;
    // The editor starts a group with this title where it changes.
    QString section;
    // How the editor shows it: a diamond for keys, a check box instead of the
    // list for a Choice of two, digits after the point (-1: from the range).
    bool keyed = true;
    bool toggle = false;
    int decimals = -1;
    // What a step of the editor changes; 0: a hundredth of the range.
    float step = 0.0F;
    // What its slider covers; both 0: the whole range.
    float sliderMinimum = 0.0F;
    float sliderMaximum = 0.0F;
    // Belongs to that slot of a growing list of inputs (EffectDefinition::inputList):
    // the editor shows it with the port.
    int slot = -1;

    int floatCount() const noexcept {
        return kind == Kind::Color ? 3 : (kind == Kind::Text || kind == Kind::Font ? 0 : 1);
    }
};

// What an effect may depend on besides its parameters: the timeline frame it
// renders (transitions, animated grain).
//  - `frame`: frames since the clip start (fades, grain),
//  - `sourceFrame`: frames of the timeline rate since the start of the
//    clip's source (in-point included); the time base of keyframes and of
//    media nodes, so both stay on the picture when a clip is trimmed or
//    split,
//  - `media`: the media reference of the node being built (project media
//    id = its path in the media bin), set by EffectStack per node,
//  - `falloff`: the program (MathCurve form) of the Math node wired into
//    the node's Curve port, empty if none (set by EffectStack per node),
//  - `motion`: the motion of the tracker node wired into the node's Motion
//    port at this frame (motion space, MotionMatrix.h); none while the port
//    is open or its tracker is bypassed (set by EffectStack per node),
//  - `text`, `font`, `path`, `grid`: the node's Text and Font parameter, Bézier
//    shapes and warp grid,
//  - `footage`: what the node's main input shows, followed upstream to its
//    source (Stack/TrackSource.h), only for nodes with usesFootage(),
//  - `guides`: the Trimap, Core and Garbage of such a node with a port
//    marked `guide` (EffectPort::guide), as passes over the footage,
//  - `plateWired`: a derived port (EffectPort::derived) of the node is fed,
//  - `mask`: the node's mask as passes (alpha of the current picture), only
//    for effects that apply it before they compute (premasks()).
struct EffectContext {
    qint64 frame = 0;
    qint64 totalFrames = 0;
    qint64 sourceFrame = 0;
    QString media;
    std::vector<float> falloff;
    std::optional<MotionMatrix> motion;
    // Width / height of the clip picture (0 = 16:9): what 3D projectors see, and
    // cards until their own picture is known.
    float pictureAspect = 0.0F;
    // Size of the picture the passes run on (empty = unknown): `width` and
    // `height` of expressions, subdivision of Bézier shapes.
    QSize pictureSize;
    // What the timeline is, and how the clip runs through its source. Expressions read
    // the rate (`time`), simulations depend on all of it.
    FrameRate rate;
    QSize timelineSize; // empty = unknown
    ClipRetime retime;
    // What else decides how pictures look: the working space and whether effects run on
    // the canvas (TimelineComposer::Format::pictures). Names their bakes.
    std::uint64_t pictures = 0;
    // Simulations as their container says for the preview (a baked one is always
    // whole); false: the final ones.
    bool draft = false;
    // Pixels per timeline pixel: parameters in px are scaled by it, so an
    // export in another size shows the same picture (effects on the canvas).
    float pixelScale = 1.0F;
    QString text;
    QString font;
    std::shared_ptr<const RotoDocument> roto;
    std::shared_ptr<const WarpGrid> grid;
    std::shared_ptr<const EffectChain> mask;
    // The source of the clip (MediaAddress): where the graph finds the other
    // layers of its file. Empty = it has none.
    QString clip;
    // Corners from the planar tracker on the Motion port: x y of top left, top
    // right, bottom right, bottom left, as shares of the picture.
    std::optional<std::array<float, 8>> corners;
    // The lights of the scene on a 2D node's Light & Camera port as its camera sees them:
    // those behind it are missing, those beside the picture are not.
    std::vector<FlareLight> lights;
    // The node one frame earlier and later, for effects that blur along their
    // motion (EffectDefinition::usesNeighbours()).
    struct Moment {
        std::vector<float> values;
        std::optional<MotionMatrix> motion;
        std::optional<std::array<float, 8>> corners;
    };
    std::array<Moment, 2> neighbours;
    bool plateWired = false;
    struct Footage {
        bool valid = false;
        QString media; // Media Bin path; empty = the clip
        qint64 offset = 0;
        int fit = 0; // MediaFit: how it lies in the picture
    } footage;
    std::shared_ptr<const MatteGuides> guides;

    MathFrame mathFrame() const;
};

// One effect of the library. Effects are data in, compute passes out: build()
// appends the effect's EffectPasses for the given values and frame; the GPU
// (VulkanEffectProcessor) runs them. There is no CPU effect path besides the
// reference implementation of the kernels (EffectChain::applyReference).
class EffectDefinition {
public:
    virtual ~EffectDefinition() = default;

    virtual QString id() const = 0;
    virtual QString name() const = 0;
    virtual EffectCategory category() const = 0;
    // Subcategory within the category, as the library lists it (3D: Mesh,
    // Light, Camera, General); empty = directly in the category.
    virtual QString group() const { return {}; }
    virtual std::vector<EffectParameter> parameters() const = 0;
    // True if build() depends on EffectContext (the viewer then refreshes the
    // chain every frame).
    virtual bool timeDependent() const { return false; }
    // True for nodes that show a media item of the project (EffectContext::
    // media): they come from the Media Bin, not from the effect library.
    virtual bool usesMedia() const { return false; }
    // Its Text parameter is words, no expression.
    bool showsWords() const;
    // True for nodes that read the footage behind their input, not the picture
    // that arrives (EffectContext::footage).
    virtual bool usesFootage() const { return false; }
    // Input ports, ordered by index. Default: a required image input and an
    // optional mask (the effect only acts where the mask is set). A node
    // without a Main port is a generator: build() ignores the picture's
    // content and only uses its size.
    virtual std::vector<EffectPort> inputPorts() const;
    // A list of inputs that grows: `most` ports from `first` on, all like `port` but
    // for the index and the label ("%1" is the number of the slot, counted from
    // `number`). EffectStack::portsOf() gives those of a node: the ones in use and an
    // open one, `shown` at least.
    struct InputList {
        int most = 0; // none
        EffectPort port;
        int first = 0; // 0, or EffectPorts::Count: behind the ports with a meaning
        int number = 1;
        int shown = 4;
        EffectPort at(int slot) const;
    };
    virtual const InputList& inputList() const;
    virtual ListRole listRole() const { return ListRole::None; }
    virtual EffectStream outputStream() const { return EffectStream::Image; }
    // Nodes with a Curve output: the function for these values and text (the
    // node's Text parameter), or empty with `error` set. Also what the
    // Effects page plots.
    // Nodes without a Curve output that take an expression (Pixel Math) only
    // report its error here.
    virtual std::optional<MathCurve> curve(const std::vector<float>& values, const QString& text,
                                           QString* error = nullptr, const MathFrame& frame = {}) const {
        (void)values;
        (void)text;
        (void)error;
        (void)frame;
        return std::nullopt;
    }
    // True if the effect applies its mask before it computes (a blur of the
    // masked picture) instead of limiting the result: build() then finds the
    // mask in EffectContext::mask.
    virtual bool premasks(const std::vector<float>& values) const {
        (void)values;
        return false;
    }
    // What the node holds in EffectInstance::roto.
    virtual RotoContent rotoContent() const { return RotoContent::None; }
    // True for nodes that hold a warp grid (EffectInstance::grid).
    virtual bool usesGrid() const { return false; }
    virtual ChannelRole channelRole() const { return ChannelRole::None; }
    // How far beyond the format the raster must reach on each side, as a share
    // of it, so nothing the effect moves out is lost for the ones after it.
    virtual float overscan(const std::vector<float>& values, const EffectContext& context) const {
        (void)values;
        (void)context;
        return 0.0F;
    }
    // True if build() reads EffectContext::neighbours.
    virtual bool usesNeighbours(const std::vector<float>& values) const {
        (void)values;
        return false;
    }
    // Planar trackers: the four corners for these values (EffectContext::corners).
    virtual std::optional<std::array<float, 8>> corners(const std::vector<float>& values) const {
        (void)values;
        return std::nullopt;
    }
    // Nodes with a Transform output (trackers): the motion for these values
    // (keyframes already evaluated at the frame), motion space.
    virtual std::optional<MotionMatrix> motion(const std::vector<float>& values) const {
        (void)values;
        return std::nullopt;
    }
    // 3D nodes (Scene output): which scene operation the node is; its values
    // follow sceneParameters(op) and EffectStack turns the subgraph into a
    // SceneRecipe for the Render 3D node.
    virtual std::optional<SceneOp> sceneOp() const { return std::nullopt; }
    // The Simulation Subnet and the nodes inside it.
    virtual std::optional<SimulationOp> simulationOp() const { return std::nullopt; }
    // Deep nodes (Deep output): the step it is, without inputs and sources; false
    // for all others.
    virtual bool deepNode(const std::vector<float>& values, const EffectContext& context, DeepRecipeNode* node) const {
        (void)values;
        (void)context;
        (void)node;
        return false;
    }
    // Nodes of plugins: what the plugin renders for these values, without its pictures;
    // null for all others. The host renders it (EffectMediaRequest::plugin).
    virtual std::shared_ptr<OfxRecipe> plugin(const std::vector<float>& values, const EffectContext& context) const {
        (void)values;
        (void)context;
        return nullptr;
    }
    // The other frames of its inputs such a node reads for `recipe`, without rows.
    virtual std::vector<OfxFrameInput> pluginFrames(const OfxRecipe& recipe) const;
    // The port of input `clip` of the plugin; -1: none.
    virtual int pluginPort(std::size_t clip) const {
        (void)clip;
        return -1;
    }
    // Advice shown under the parameters and in the library; usually empty.
    virtual QString note() const { return {}; }
    virtual AlphaRole alphaRole() const { return AlphaRole::Straight; }
    bool hasPort(int index) const;
    std::optional<EffectPort> port(int index) const;
    // build() runs with the main input as the current picture and, if a
    // Second port exists, the main input held below it (EffectKernel::Merge);
    // with a Plate picture port the second picture is held as well. The
    // matte inputs of a keyer are applied after build().
    // `values` holds every parameter in order (Color = 3 floats), already
    // completed with defaults and clamped. False if the chain is full.
    virtual bool build(const std::vector<float>& values, const EffectContext& context,
                       EffectChain* chain) const = 0;

    // Defaults of all parameters, flattened as `values` in build().
    std::vector<float> defaultValues() const;
    // Default of the Text parameter (empty without one).
    QString defaultText() const;
    // `values` completed (short input: EffectParameter::missingValue, else
    // the default) and clamped to range.
    std::vector<float> normalizedValues(const std::vector<float>& values) const;
    // `values` completed only: what a loaded node holds from then on.
    std::vector<float> completedValues(std::vector<float> values) const;
};

// Every effect the application offers, grouped by category. The library is
// split into one module per category (Library/*.cpp); the catalog only
// collects them. Process-wide. Its own nodes never change; those of plugins are put in
// as a whole, and definitions live as long as the program, so any thread reads it
// without a lock.
class EffectCatalog final {
public:
    static const EffectCatalog& instance();

    // Also the nodes every clip has (ClipLook), which are in no list.
    const EffectDefinition* find(const QString& id) const;
    std::vector<const EffectDefinition*> inCategory(EffectCategory category) const;
    std::vector<const EffectDefinition*> all() const;

    // The nodes of plugins, instead of those before. GUI thread.
    static void publishPlugins(std::vector<std::unique_ptr<const EffectDefinition>> nodes);
    // Another one after each publishPlugins().
    static int revision() noexcept;

    // The nodes whose output is `stream` (in catalog order).
    std::vector<const EffectDefinition*> producersOf(EffectStream stream) const;
    // What port `port` takes, in words: its stream and every kind of source
    // that connects (built from the catalog, so a new mask node shows up by
    // itself), what is rejected, and for masks which pictures carry alpha.
    // The node graph shows it as the port's tooltip.
    QString portHint(const EffectPort& port) const;
    // The same for an output of `stream`: what it is, where it may go.
    QString outputHint(EffectStream stream) const;

    // Used by the library modules while the catalog is built.
    void add(std::unique_ptr<const EffectDefinition> effect);

private:
    EffectCatalog();
    using Nodes = std::vector<std::unique_ptr<const EffectDefinition>>;
    static const Nodes& plugins() noexcept;

    Nodes effects_;
};
