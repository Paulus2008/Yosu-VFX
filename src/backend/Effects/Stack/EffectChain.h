#pragma once

#include "backend/Effects/Defocus/DefocusProgram.h"
#include "backend/Effects/Kernels/LensFlare.h"
#include "backend/Effects/Kernels/VectorBlur.h"
#include "backend/Geometry/PictureWindow.h"
#include "backend/Tracking/Model/MotionMatrix.h"

#include <QImage>
#include <QRect>
#include <QSize>
#include <QString>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

struct MatteGuides;
struct MatteRequest;
struct PlateRequest;
struct SceneRecipe;
struct ScenePictureSource;
struct DeepRecipe;
struct OfxRecipe;
enum class SceneLayer : std::uint8_t;
struct TextLayout;
namespace TextProgram {
struct Settings;
}

// GPU compute kernels of the working-space effects (Shaders/working_effects.comp).
// Every effect of the catalog compiles into one or more passes of these
// kernels; one pass = one compute dispatch over the whole frame, reading the
// previous result (and held pictures) and writing the next one. Neighbourhood
// effects (blur, sharpen) are therefore possible, not only per-pixel ops.
//
// Parameter layout per kernel (floats, EffectPass::parameters):
//   ColorOps        WorkingEffectOps::packed() (op count, then the ops)
//   BlurHorizontal  sigma px, radius px, step px (taps at multiples of
//                   step up to the radius: 2 * ceil(radius / step) + 1)
//   BlurVertical    sigma px, radius px, step px; both: then the edge (0
//                   clamp, 1 transparent black)
//   Sharpen         amount, distance px (4 neighbours)
//   Vignette        amount, start (0 = centre, 1 = edge midpoints), softness,
//                   then the format (see below)
//   Overlay         r, g, b, opacity, mode (0 normal, 1 multiply, 2 screen, 3 add)
//   Grain           amount, cell size px, seed
//   Monochrome      amount, luma weights r g b, tint r g b
//   GlowExtract     threshold, knee (0..1 of the threshold), measure (0
//                   brightest channel, 1 luminance), weights r g b, then the
//                   knee curve (GlowKneeCurve); also *holds* its input (the
//                   original picture) for GlowComposite
//   GlowDown        none; the next pyramid level at half the size, black
//                   outside the picture
//   GlowUp          weight of the held level, weight of the current one;
//                   the current level enlarged to the size of the held one
//                   and added to it
//   GlowAberration  amount: red enlarged, blue shrunk about the centre
//   GlowComposite   intensity, tint r g b, mask mode (0 none, 1 alpha,
//                   2 inverted alpha), mask influence, glow only (0/1);
//                   reads the held original as its second input
//   Merge           mode (MergeMode), mix 0..1, channel mask (bits 0..3 =
//                   R G B A; the others keep the background), colour math
//                   (0 premultiplied, 1 straight), keep the background's RGB
//                   where the result is transparent (0/1); the last three
//                   default to 15, 0, 0. Current = foreground, held top =
//                   background
//   PixelMath       channel mask, then a program over both pictures
//                   (Kernels/PixelMathKernel.h), then the format; current = B,
//                   held top = A
//   MaskMix         none; current = mask (alpha), held top = the effect's
//                   result, below it = its input: input where the mask is 0
//   MaskShape       shape (0 rectangle, 1 ellipse with an approximate
//                   distance, 2 ellipse, true distance), centre x y (0..1 of
//                   the picture), size w h (0..1 of width / height),
//                   rotation degrees, feather px, invert (0/1), opacity,
//                   px the edge moves out, then the falloff program
//                   (MaskShapeCurve)
//   MaskSpline      point count (3..8), feather px, invert, opacity, then 8
//                   points x y (0..1) of a closed Catmull-Rom curve, px the
//                   edge moves out, then the falloff program (MaskSplineCurve). Both masks:
//                   t = 0..1 across the feather, mask = falloff(t) or
//                   smoothstep(t) without a program
//   MaskPath        Bézier shapes (Kernels/MaskPathProgram.h)
//   MaskInvert      none; mask = 1 - alpha
//   MaskApply       none; current = mask, held top = picture: its alpha
//                   times the mask (a mask applied before an effect)
//   Keyer           kind (0 luma, 1 chroma), r g b (weights / key colour),
//                   four levels, invert: a matte from the picture
//   Morphology      radius px (< 0 erode, > 0 dilate), axis (0 x, 1 y)
//   MediaSource     slot (EffectChain::media()), fit (MediaFit), the format: a
//                   picture of the project (Media Bin) fitted into the format,
//                   transparent outside. A generator: the
//                   current content is ignored. The host supplies the
//                   picture of each slot (working space, straight alpha)
//                   and runs it through the Fit kernel; a missing picture
//                   gives a transparent result. A transparent-edge
//                   Transform right after it is folded in (then the floats
//                   of a Transform follow): the media picture is resampled
//                   once and is not cropped to the clip picture first.
//   Fill            r, g, b, a: a constant picture (a generator; Background)
//   Transform       sampling matrix m0..m8 (row major; maps an output
//                   position to the input position it reads, both in motion
//                   space: picture heights from the centre, MotionMatrix.h),
//                   edge (0 transparent, 1 clamp, 2 mirror), filter (0
//                   bilinear, 1 bicubic Catmull-Rom), sampling offset x y in
//                   pixels (added to the input position). Premultiplied
//                   resampling; the picture keeps its size (format), what
//                   comes from outside the input follows the edge mode;
//                   positions behind the projection centre are transparent.
//                   Consecutive Transform passes with the same edge and
//                   filter are concatenated into one when appended (one
//                   resampling instead of several, no softening); a
//                   concatenation that ends at the identity removes the pass.
//   LensDistort     Warp/WarpProgram.h (LensProgram): the picture through a lens
//                   or back, or the STMap of that
//   GridWarp        Warp/WarpProgram.h (GridProgram): the picture on a bicubic
//                   mesh pulled from one grid to another
//   Displace        Warp/WarpProgram.h (DisplaceProgram): the held picture moved by
//                   what the current one, the map, says at every pixel
//   CornerPin       Warp/WarpProgram.h (PinProgram): the picture through one
//                   homography per moment of the shutter; current = its level,
//                   held top = the picture
//   DefocusCoc, DefocusPack, DefocusLevels, DefocusGather
//                   depth of field (Defocus/DefocusProgram.h). Coc: current =
//                   depth. Pack: current = radii. Levels: current = the packed
//                   radii, held = picture. Gather: current = picture, held =
//                   the packed radii, below it the levels
//   Paint           brush strokes (Roto/PaintProgram.h); current = the picture
//                   they are taken from, held = what they are painted on
//   Shuffle         per output channel: 0..3 = r g b a of the current picture,
//                   4..7 of the held one, 8 = zero, 9 = one
//   The format is the part of the picture its coordinates refer to: x, y,
//   width, height as shares of the picture, all of it by default. It is smaller
//   where a layer keeps overscan (LayerWindow, placedIn()).
//   Keying (Kernels/KeyingKernels.h, KeyingBuilder.h). Screen = 0 green, 1 blue,
//   2 red. Pictures are named current / held top / held below it:
//   ScreenMatte     screen, threshold, softness: a mask of the screen area
//   MatteLevels     low, high: alpha stretched to 0..1
//   ImageKey        screen, weights of the two other channels, black, white;
//                   plate / picture: the picture with the key as alpha
//   FillDown        0 known pixels only (weight = alpha), 1 plain average of
//                   all four channels: half the size
//   FillUp          none; coarse / fine: the holes of the fine level filled
//   EdgeExtend      low, high (alpha of known colours), amount; fill / picture
//   Unmix           confidence (alpha), method (0 both, 1 closed form, 2
//                   extrapolated); extrapolated / plate / keyed picture
//   GuidedSolve     radius (<= 4), eps: a linear model per window
//   GuidedMean      radius (<= 4)
//   GuidedApply     use the range (0/1), strength, scale; models / range
//                   (MatteRange) / picture
//   MatteRange      radius px, axis: r = lowest, g = highest alpha around
//   Despill         screen, algorithm (0 average, 1 maximum, 2..4 limit to
//                   R G B, 5 hue shift), amount, limit, luminance restored
//   AdditiveKey     highlights, shadows, threshold, saturation;
//                   plate / picture / new background
//   Premultiply     0 premultiply, 1 unpremultiply
//   MatteCombine    MatteInput, mask output (0/1); matte / keyed picture
//   PlateJoin       screen, tolerance: the picture where it is as clean a
//                   screen as the temporal plate, else that plate;
//                   temporal plate / known screen pixels of the picture
//   PlateGrain      amount: the noise of known screen pixels on all others;
//                   plate / known screen pixels of the picture
//   LightWrap       amount, threshold, mode (0 plus, 1 screen); blurred
//                   foreground / blurred background / foreground: its edge takes
//                   the light behind it, alpha stays
//   EdgeMix         amount; blurred / picture: the blurred one where its alpha
//                   lies between nothing and all, along the edges
//   LayerMask       left, top, right, bottom of what stays (shares of the
//                   picture), width of the soft edge (share of its height,
//                   half on each side; none on a side that is not cut),
//                   opacity: the alpha times both; width of the soft edge
//                   across per width down (1 = square pixels)
//   DistanceSeed, DistanceFlood, DistanceMask
//                   a mask grown or shrunk by a distance: Kernels/MaskOffset.h
//   FlowPair ... FlowBlend
//                   motion between two pictures, and a picture between them:
//                   Kernels/OpticalFlow.h
//   VelocityTiles, VelocitySpread, VectorBlur
//                   motion blur along vectors: Kernels/VectorBlur.h
//   FlareTiles ... FlareDraw
//                   lens flares: Kernels/LensFlare.h
//   GradeCurves, GradeQualify, GradeSum, Lut
//                   the Color page: curves, HSL qualifier, parallel stages and
//                   .cube tables: Kernels/GradeKernels.h
//   Push, Source    no parameters, no dispatch (see below)
//   Recall          depth; no dispatch (see below)
//   Store, Load     slot; no dispatch (see below)
//
// A chain is a small stack program, which is how a node graph with several
// inputs (merge, mask ports) becomes a list of passes (EffectStack::chain):
//  - Source makes the chain's input picture (Media In) current again,
//  - Push puts the current picture on the hold stack (it stays current),
//  - Store keeps the current picture under a slot, Load makes it current
//    again: a node that feeds several inputs is computed once per frame,
//  - Recall makes the picture `depth` below the top of the stack current
//    again; it stays held,
//  - a kernel with holdsInput() (GlowExtract) pushes its input itself,
//  - a kernel with heldInputs() = n reads the top n pictures of the stack
//    (top = second input, binding 4; below = third input, binding 5) and
//    pops them.
// Mask generators (MaskShape, MaskSpline) ignore the current picture's
// content and only use its size; they write (m, m, m, m).
//
// Values stay unclamped (scene-referred working space); alpha is straight and
// only blur changes it (premultiplied filtering, so transparent pixels do
// not bleed colour).
enum class EffectKernel : int {
    ColorOps = 1,
    BlurHorizontal = 2,
    BlurVertical = 3,
    Sharpen = 4,
    Vignette = 5,
    Overlay = 6,
    Grain = 7,
    Monochrome = 8,
    // 9 and 10 are the composition kernels Mix and Fit (FrameComposition).
    GlowExtract = 11,
    GlowComposite = 12,
    Push = 13,
    Source = 14,
    Merge = 15,
    MaskMix = 16,
    MaskShape = 17,
    MaskSpline = 18,
    MaskInvert = 19,
    MediaSource = 20,
    Fill = 21,
    Transform = 22,
    LensDistort = 24,
    PixelMath = 25,
    GlowDown = 26,
    GlowUp = 27,
    GlowAberration = 28,
    // 29 is MediaSource with a folded Transform (VulkanEffectProcessor).
    MaskPath = 30,
    Keyer = 31,
    Morphology = 32,
    MaskApply = 33,
    Store = 34,
    Load = 35,
    // Keying, 36..52 (isKeyingKernel).
    ScreenMatte = 36,
    MatteLevels = 37,
    ImageKey = 38,
    FillDown = 39,
    FillUp = 40,
    EdgeExtend = 41,
    Unmix = 42,
    GuidedSolve = 43,
    GuidedMean = 44,
    GuidedApply = 45,
    MatteRange = 46,
    Despill = 47,
    AdditiveKey = 48,
    Premultiply = 49,
    MatteCombine = 50,
    PlateJoin = 51,
    PlateGrain = 52,
    Recall = 53,
    LayerMask = 54, // crop and opacity of a clip (LayerLook)
    // Glyphs drawn from the distance fields of a media slot onto nothing; the
    // current picture can fill them (parameters: Text/TextProgram.h).
    Text = 55,
    // 56 uploads a table (EffectMediaRequest::table; VulkanEffectProcessor).
    GridWarp = 57,
    CornerPin = 58,
    Shuffle = 59,
    DefocusCoc = 60,
    DefocusPack = 61,
    DefocusLevels = 62,
    DefocusGather = 63,
    Paint = 64,
    DistanceSeed = 66,
    DistanceFlood = 67,
    DistanceMask = 68,
    FlowPair = 69,
    FlowDown = 70,
    FlowFeatures = 71,
    FlowUp = 72,
    FlowMedian = 73,
    FlowData = 74,
    FlowRelax = 75,
    FlowLayer = 76,
    FlowBlend = 77,
    VelocityTiles = 78,
    VelocitySpread = 79,
    VectorBlur = 80,
    GradeCurves = 81,
    GradeQualify = 82,
    GradeSum = 83,
    Lut = 84,
    Displace = 85,
    LightWrap = 86,
    EdgeMix = 87,
    FlareTiles = 88,
    FlareGather = 89,
    FlareLights = 90,
    FlareDraw = 91
};

// How MatteCombine joins a matte with a key. The compiler applies them in
// this order, so Garbage always wins.
// Model: the matte of a network in r g b, where its alpha is 0 there is none
// yet and the key stays.
enum class MatteInput : int { Core = 0, Holdout = 1, Garbage = 2, Replace = 3, Model = 4 };

// Floats of a format: x, y, width, height.
inline constexpr std::size_t FormatFloats = 4;
// First float of the format in a Vignette pass.
inline constexpr std::size_t VignetteFormat = 3;

// Floats of a Transform pass: 9 matrix entries, edge, filter, pixel offset.
inline constexpr std::size_t TransformFloats = 13;
// First float of a Transform folded into a MediaSource pass.
inline constexpr std::size_t MediaFormat = 2;
inline constexpr std::size_t MediaTransformStart = MediaFormat + FormatFloats;

// One resampling of a whole picture into another (kernel MediaTransform):
// the matrix of PictureWindow::sourceMatrix() (9), edge and filter as in a
// Transform pass, width and height of the picture that is read.
using PictureSampling = std::array<float, 13>;

// One picture a chain needs from the project: the media id (its path in the
// Media Bin) and the exact time to show, in whole frames of the timeline
// rate since the media's start (negative = before it: the first frame).
// The caller maps it onto the media's own rate with mapToSourceFrame().
//
// A 3D render is a media request too (Render 3D node, appendScene()): its
// `scene` carries the evaluated 3D subgraph (Scene3D/Graph/SceneRecipe.h)
// and `media` is "scene3d:<recipe hash>", so equal scenes share one slot and
// the existing slot plumbing (viewer, export) carries it unchanged. The
// host renders it on the GPU (SceneFrameSource) and delivers the picture in
// the working space (VideoFrameDescriptor::ColorState::Working).
struct EffectMediaRequest {
    QString media;
    std::int64_t frame = 0;
    std::shared_ptr<const SceneRecipe> scene;
    // A deep graph instead: its result as a camera sees it (Picture) or its
    // distance (Depth), by the same two fields.
    std::shared_ptr<const DeepRecipe> deep;
    // Or the picture of an OpenFX node.
    std::shared_ptr<const OfxRecipe> plugin;
    // With `scene`: which layer of the render this is, every layer the chain
    // asks of it (the host renders them together), and the scene one frame
    // later (velocity; else null).
    SceneLayer sceneLayer{};
    std::uint32_t sceneLayers = 0;
    std::shared_ptr<const SceneRecipe> sceneNext;
    // Numbers, not colours: the footage is delivered without colour conversion.
    bool data = false;
    // What a worker of the host finds in the footage at `frame` instead of
    // a picture of it (backend/FrameAnalysis): the matte of a network
    // (MatteRequest.h; r = g = b = matte, opaque) or the screen from the
    // neighbouring frames (PlateRequest.h; alpha 1 = known). `guides`: the
    // masks a trimap network gets.
    std::shared_ptr<const MatteRequest> matte;
    std::shared_ptr<const MatteGuides> guides;
    std::shared_ptr<const PlateRequest> plate;
    // A layer of the clip's own file, at a frame of the clip (nameFootage()).
    bool ofClip = false;

    // Numbers a kernel looks up (RGBA32FPx4): the distance fields of a text
    // (Text/TextLayout.h), a 3D LUT (Color/CubeLut.h). They come with the request
    // and `media` names their content: the GPU keeps them in its cache, the host has
    // nothing to deliver.
    std::shared_ptr<const QImage> table;

    bool isScene() const noexcept { return scene != nullptr; }
    // The host renders it, out of the pictures it wears.
    bool isRendered() const noexcept { return scene || deep || plugin; }
    const std::vector<ScenePictureSource>& worn() const noexcept;
    bool isTable() const noexcept { return table != nullptr; }
    bool isMatte() const noexcept { return matte != nullptr; }
    bool isAnalysis() const noexcept { return matte || plate; }
    bool operator==(const EffectMediaRequest& other) const {
        return media == other.media && frame == other.frame && data == other.data && ofClip == other.ofClip;
    }
    bool operator!=(const EffectMediaRequest& other) const { return !(*this == other); }
};

// Blend modes of the merge node (premultiplied, unclamped). Foreground =
// A, background = B.
enum class MergeMode : int {
    Over = 0,       // A + B (1 - a)
    Under = 1,      // B + A (1 - b)
    Add = 2,        // A + B
    Subtract = 3,   // B - A
    Multiply = 4,   // A B where both are, else each alone
    Screen = 5,     // A + B - A B
    Difference = 6, // |A - B| where both are
    Lighten = 7,    // max where both are
    Darken = 8,     // min where both are
    In = 9,         // A inside B's alpha
    Out = 10,       // A outside B's alpha
    Atop = 11,      // A over B, only inside B
    // Blend modes where both are, on straight colours; else each alone.
    Overlay = 12,
    SoftLight = 13,
    HardLight = 14,
    Divide = 15,    // A / B (0 where B is 0)
    Hypot = 16,     // sqrt(A A + B B)
    Mask = 17,      // B inside A's alpha
    Stencil = 18    // B outside A's alpha
};
inline constexpr int MergeModeCount = 19;

// Highest number of spline mask points (MaskSpline).
inline constexpr int MaskSplinePoints = 8;
// First float of the falloff program (MathCurve form: length, scale, offset,
// ops; length 0 = smoothstep) in a MaskShape / MaskSpline pass.
inline constexpr std::size_t MaskShapeCurve = 11;
inline constexpr std::size_t MaskSplineCurve = 5 + 2 * MaskSplinePoints;
// The same for the knee curve of GlowExtract (length 0 = quadratic knee) and
// the program of PixelMath.
inline constexpr std::size_t GlowKneeCurve = 6;
inline constexpr std::size_t PixelMathCurve = 1;

constexpr bool holdsInput(EffectKernel kernel) noexcept {
    return kernel == EffectKernel::GlowExtract || kernel == EffectKernel::Push;
}
// Held pictures a kernel reads and pops (0, 1 or 2).
constexpr int heldInputs(EffectKernel kernel) noexcept {
    switch (kernel) {
    case EffectKernel::MaskMix:
    case EffectKernel::Unmix:
    case EffectKernel::GuidedApply:
    case EffectKernel::DefocusGather:
    case EffectKernel::FlowRelax:
    case EffectKernel::FlowBlend:
    case EffectKernel::VectorBlur:
    case EffectKernel::GradeSum:
    case EffectKernel::LightWrap:
    case EffectKernel::FlareDraw:
    case EffectKernel::AdditiveKey: return 2;
    case EffectKernel::GlowComposite:
    case EffectKernel::GlowUp:
    case EffectKernel::Merge:
    case EffectKernel::PixelMath:
    case EffectKernel::MaskApply:
    case EffectKernel::ImageKey:
    case EffectKernel::FillUp:
    case EffectKernel::EdgeExtend:
    case EffectKernel::EdgeMix:
    case EffectKernel::MatteCombine:
    case EffectKernel::Displace:
    case EffectKernel::CornerPin:
    case EffectKernel::Shuffle:
    case EffectKernel::DefocusLevels:
    case EffectKernel::Paint:
    case EffectKernel::PlateJoin:
    case EffectKernel::DistanceMask:
    case EffectKernel::FlowPair:
    case EffectKernel::FlowUp:
    case EffectKernel::FlowData:
    case EffectKernel::FlowLayer:
    case EffectKernel::PlateGrain: return 1;
    default: return 0;
    }
}
constexpr bool isKeyingKernel(EffectKernel kernel) noexcept {
    return kernel >= EffectKernel::ScreenMatte && kernel <= EffectKernel::PlateGrain;
}
// Kernels that write another size than they read. The pyramid levels: half
// the size down, the size of the held picture up.
constexpr bool isLevelDown(EffectKernel kernel) noexcept {
    return kernel == EffectKernel::GlowDown || kernel == EffectKernel::FillDown ||
           kernel == EffectKernel::DistanceSeed || kernel == EffectKernel::FlowDown;
}
constexpr bool isLevelUp(EffectKernel kernel) noexcept {
    return kernel == EffectKernel::GlowUp || kernel == EffectKernel::FillUp ||
           kernel == EffectKernel::GuidedApply || kernel == EffectKernel::CornerPin ||
           kernel == EffectKernel::DistanceMask || kernel == EffectKernel::FlowUp ||
           kernel == EffectKernel::FlowLayer || kernel == EffectKernel::FlowBlend ||
           kernel == EffectKernel::FlareDraw;
}
constexpr bool changesSize(EffectKernel kernel) noexcept {
    return isLevelDown(kernel) || isLevelUp(kernel) || kernel == EffectKernel::DefocusPack ||
           kernel == EffectKernel::VelocityTiles || kernel == EffectKernel::FlareTiles || kernel == EffectKernel::FlareLights;
}
// Size of the picture a pass writes (`held` = the top of the stack).
inline QSize passOutputSize(EffectKernel kernel, const QSize& current, const QSize& held) {
    return isLevelDown(kernel) ? QSize((current.width() + 1) / 2, (current.height() + 1) / 2)
           : isLevelUp(kernel) ? held
           : kernel == EffectKernel::DefocusPack ? DefocusProgram::Atlas(current).size()
           : kernel == EffectKernel::VelocityTiles ? VectorBlur::tilesOf(current)
           : kernel == EffectKernel::FlareTiles  ? FlareProgram::TilesSize
           : kernel == EffectKernel::FlareLights ? FlareProgram::LightsSize
                                                 : current;
}
// Kernels whose first parameter is a media slot (EffectChain::media()).
constexpr bool readsMedia(EffectKernel kernel) noexcept {
    return kernel == EffectKernel::MediaSource || kernel == EffectKernel::Text || kernel == EffectKernel::Lut;
}
// Stack operations: no dispatch.
constexpr bool isStackOperation(EffectKernel kernel) noexcept {
    return kernel == EffectKernel::Push || kernel == EffectKernel::Source ||
           kernel == EffectKernel::Store || kernel == EffectKernel::Load || kernel == EffectKernel::Recall;
}
// Generators: the content of the current picture is ignored.
constexpr bool isMaskGenerator(EffectKernel kernel) noexcept {
    return kernel == EffectKernel::MaskShape || kernel == EffectKernel::MaskSpline ||
           kernel == EffectKernel::MaskPath;
}

struct EffectPass {
    EffectKernel kernel = EffectKernel::ColorOps;
    std::vector<float> parameters;

    bool operator==(const EffectPass& other) const {
        return kernel == other.kernel && parameters == other.parameters;
    }
};

// The passes of one frame, in order. Pure data: built by EffectStack, run by
// VulkanEffectProcessor on the GPU (viewer and export) or by
// applyReference() on the CPU (no Vulkan device; tests).
class EffectChain final {
public:
    // Largest blur radius the catalog offers. Passes are not limited: wide
    // blurs pre-filter and then sample with a stride (appendGaussian), so
    // the taps per pixel stay bounded.
    static constexpr int MaximumRadius = 1000;
    // Taps per side of one blur pass at most; a larger radius raises the
    // step (a guard against GPU timeouts, not a limit of the effect).
    static constexpr int MaximumTapsPerSide = 256;
    // Exact taps (step 1) up to this sigma; above it the blur is strided.
    static constexpr float ExactBlurSigma = 20.0F;

    // False (nothing added) only for a pass with too few parameters. There
    // is no limit on the number of passes or parameters.
    bool append(EffectPass pass);
    // Separable Gaussian of `radius` px (sigma = radius / 3): two passes up
    // to ExactBlurSigma, else a pre-blur with sigma = step plus two strided
    // passes (sigma^2 adds up to the requested one).
    // `borderBlack`: transparent black outside instead of the edge pixels.
    bool appendGaussian(float radius, bool borderBlack = false);
    // A MediaSource pass for `request` (equal requests share one slot).
    bool appendMedia(const EffectMediaRequest& request, MediaFit fit);
    // A MediaSource pass that shows a layer of the 3D render of `scene` (a
    // finalised recipe; see EffectMediaRequest). Null or empty scenes add nothing.
    bool appendScene(std::shared_ptr<const SceneRecipe> scene, SceneLayer layer,
                     std::shared_ptr<const SceneRecipe> next, MediaFit fit);
    // The same for a deep graph: its picture or its depth.
    bool appendPlugin(std::shared_ptr<const OfxRecipe> plugin);
    bool appendDeep(std::shared_ptr<const DeepRecipe> deep, SceneLayer layer, MediaFit fit);
    // After the last pass: every request of a render knows all layers of it.
    void joinSceneLayers();
    // A pass that looks numbers up in `table`, a picture named after its content.
    // The first parameter is its slot, set here.
    bool appendTable(EffectKernel kernel, const QString& name, std::shared_ptr<const QImage> table, std::vector<float> parameters);
    // Appends the glyphs of `layout` (kernel Text), alone on a clear picture.
    bool appendText(const TextLayout& layout, const TextProgram::Settings& settings);
    // The matte of `request` at `frame` as the alpha of the current picture;
    // `fit`: how the footage lies in it. No matte leaves the alpha alone.
    bool appendMatte(const MatteRequest& request, std::shared_ptr<const MatteGuides> guides, std::int64_t frame,
                     MediaFit fit);
    // The current picture (known screen pixels) joined with the temporal
    // plate of `request` at `frame`. No plate leaves it alone.
    bool appendPlate(const PlateRequest& request, std::int64_t frame, MediaFit fit);
    // A LensDistort pass for Render 3D: the current picture (an undistorted
    // render whose view is `overscan` times the picture's) distorted by `k`
    // (k1, k2, p1, p2) for a camera whose normalised coordinates reach
    // `slopeRight`, `slopeTop` at the picture edge. No distortion adds nothing.
    // `map`: where each pixel comes from instead of the picture (LensProgram::Output).
    bool appendLensDistortion(const std::array<float, 4>& k, float slopeRight, float slopeTop, float overscan,
                              int filter = 1, bool map = false);
    // A Transform pass that moves the picture by `motion` (a point at p
    // lands at motion(p); motion space). `edge` 0..2 (transparent, clamp,
    // mirror), `filter` 0 bilinear, 1 bicubic. The identity adds nothing;
    // false (nothing added) if the matrix cannot be inverted.
    bool appendTransform(const MotionMatrix& motion, int edge, int filter);
    // A Transform pass that moves the picture by (dx, dy) pixels of itself,
    // whatever its size; joins a Transform before it like any other.
    bool appendPixelOffset(float dx, float dy, int edge, int filter);
    // Store / Load of a slot. appendChain() renumbers the slots.
    void store(int slot) { append({EffectKernel::Store, {static_cast<float>(slot)}}); }
    void load(int slot) { append({EffectKernel::Load, {static_cast<float>(slot)}}); }
    // Recall of the held picture `depth` below the top.
    void recall(int depth = 0) { append({EffectKernel::Recall, {static_cast<float>(depth)}}); }
    // One more than the highest slot stored.
    int slotCount() const noexcept;
    // Removes the Store passes nothing loads.
    void dropUnusedStores();
    // A Transform pass with the sampling matrix itself (output position ->
    // input position, homogeneous; kept as it is).
    bool appendSampling(const std::array<double, 9>& sampling, int edge, int filter);
    // Appends every pass of `other`; its media slots are renumbered into
    // this chain's table; its Source stays the input of the whole chain. Joins
    // parts of one graph (not append() pass by pass).
    void appendChain(const EffectChain& other);
    // The same for the next stage of a picture (grade after effects ...): what
    // `stage` calls its input is the picture it finds here.
    void appendStage(const EffectChain& stage);
    // Requests for the clip's own footage name `source` instead, at the frame
    // `place` puts theirs: for a chain that runs where the clip is not the
    // picture, or whose clip is retimed.
    void nameFootage(const QString& source, const std::function<std::int64_t(std::int64_t)>& place);
    // Every footage is read as numbers (EffectMediaRequest::data).
    void readAsData();
    // Tells chains of different content apart.
    std::uint64_t identity() const;
    // The same passes on a picture of `raster` pixels of which only `format` is
    // what their coordinates refer to and `picture` is the clip.
    EffectChain placedIn(const QSize& raster, const QRect& format, const QRect& picture) &&;
    // The viewer's Simplified render type: the same chain with primitive
    // shader logic. Whatever moves pixels samples with one bilinear tap
    // (filter 2: no bicubic, no footprint average), every 3D render uses
    // Primitive shading (Render3DOptions::Shading: no scene lights, one
    // sample per pixel). Only for display: the export never calls it.
    EffectChain simplified() const;
    // A transparent picture (one Fill 0, 0, 0, 0): what an open graph
    // shows (EffectStack::chain). isBlank(): the chain is exactly that.
    static EffectChain blank();
    bool isBlank() const noexcept;
    // The pictures the MediaSource passes read, by slot.
    const std::vector<EffectMediaRequest>& media() const noexcept { return media_; }
    bool isEmpty() const noexcept { return passes_.empty(); }
    // True if a pass returns to the chain's input (Source): the input must
    // stay alive for the whole chain.
    bool usesSource() const noexcept;
    int size() const noexcept { return static_cast<int>(passes_.size()); }
    const std::vector<EffectPass>& passes() const noexcept { return passes_; }

    // CPU reference with the same math as the shader; RGBA32FPx4 straight
    // alpha in and out (other formats are converted). `media` holds the
    // working-space picture of every media() slot (missing = transparent).
    QImage applyReference(QImage working, const std::vector<QImage>& media = {}) const;

    // Kernel Fit on the CPU: `source` resampled into `content` of a
    // transparent `canvas` (area filter down, bilinear up, premultiplied);
    // `content` may reach beyond it.
    static QImage fitReference(const QImage& source, const QSize& canvas, const QRectF& content);
    // Where a picture of `source` pixels lies in the `canvas` of a MediaSource
    // pass without a Transform.
    static QRect contentOf(const EffectPass& media, const QSize& source, const QSize& canvas);
    // Kernel MediaTransform: the parameters, and the same on the CPU.
    static PictureSampling sampling(const std::array<double, 9>& matrix, int edge, int filter, const QSize& source);
    // Of a MediaSource pass with a folded Transform.
    static PictureSampling sampling(const EffectPass& media, const QSize& source, const QSize& canvas);
    static QImage sampleReference(const QImage& source, const PictureSampling& sampling, const QSize& canvas);

    bool operator==(const EffectChain& other) const {
        return passes_ == other.passes_ && media_ == other.media_;
    }
    bool operator!=(const EffectChain& other) const { return !(*this == other); }

private:
    // The slot of `request`, a new one if none asks for the same.
    int slotOf(const EffectMediaRequest& request);
    // Joins a Transform with the one before it (or the media picture).
    bool concatenate(const std::vector<float>& transform);

    std::vector<EffectPass> passes_;
    std::vector<EffectMediaRequest> media_;
    int parameterFloats_ = 0;
};
