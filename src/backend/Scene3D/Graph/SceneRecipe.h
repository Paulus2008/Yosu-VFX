#pragma once

#include "SceneParameters.h"

#include "backend/Scene3D/Math/Matrix4.h"
#include "backend/Scene3D/Model/TextShape.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// How a scene is rendered: the values of the Render 3D node.
struct Render3DOptions {
    enum class Precision : std::uint8_t { Half = 0, Float = 1 };
    Precision precision = Precision::Half;
    // "Settings default": the host replaces `precision` with the 3D settings.
    bool useDefaultPrecision = true;
    float resolutionScale = 1.0F;
    std::array<float, 4> background{0.0F, 0.0F, 0.0F, 0.0F}; // straight alpha, linear
    float ambient = 0.1F;
    bool headlight = true;
    // What the layer "depth" holds: metres from the camera along its view
    // axis, or one over them.
    enum class DepthOutput : std::uint8_t { Distance = 0, Inverse = 1 };
    DepthOutput depthOutput = DepthOutput::Distance;
    // What moves while the shutter is open:
    //  - Samples: the mean of so many moments, each rendered: right for everything that
    //    moves, also in shadows, reflections and behind glass
    //  - Velocity: the picture smeared along the motion of what is nearest: one pass
    enum class MotionBlur : std::uint8_t { Off = 0, Samples = 1, Velocity = 2 };
    MotionBlur motionBlur = MotionBlur::Off;
    int motionSamples = 8;
    float shutterAngle = 180.0F; // degrees, 360 = a whole frame
    float shutterPhase = -90.0F; // where it opens
    // What smooth surfaces mirror: the environment, or first what the picture shows.
    enum class Reflections : std::uint8_t { Environment = 0, ScreenSpace = 1 };
    Reflections reflections = Reflections::Environment;
    // Only the particles are seen, with alpha; surfaces, smoke and water hide them and nothing
    // else. Laid over a picture of the same scene without them it is as if they were in it.
    bool holdout = false;
    int deepTaps = 4; // of a pixel of a deep picture (SceneRenderJob::deepTaps)
    // What makes the picture (the layers are always rasterised):
    //  - Raster: VulkanSceneRenderer, one pass a light, no light between surfaces
    //  - Paths: PathTracer, light as it goes from surface to surface and through glass
    enum class Engine : std::uint8_t { Raster = 0, Paths = 1 };
    Engine engine = Engine::Raster;
    struct Paths {
        int samples = 128; // of a pixel
        int bounces = 6;   // of light off surfaces before the one that is seen; 0 = direct light
        bool denoise = true;
        float clamp = 10.0F; // brightest indirect light of a sample; 0 = any
        bool particles = true; // false: left to a holdout of the rasterizer, which draws millions of them much faster

        bool operator==(const Paths& o) const { return samples == o.samples && bounces == o.bounces && denoise == o.denoise && clamp == o.clamp && particles == o.particles; }
    };
    Paths paths;
    // How meshes are shaded. Not a node value: the viewer's render type
    // sets it (EffectContext::simplified); the export always renders Final.
    //  - Final: PBR with the scene lights, shadows and environment (headlight
    //    without lights), emission, multisampled edges.
    //  - Primitive: base colour under a view-facing studio light only (no
    //    scene lights, no ambient), one sample per pixel: cheap and plainly
    //    a preview.
    enum class Shading : std::uint8_t { Final = 0, Primitive = 1 };
    Shading shading = Shading::Final;
    // What the 3D view shows of the surfaces. Not a node value either, and
    // never anything but Textured in a picture of the 2D chain.
    enum class Display : std::uint8_t { Textured = 0, Shaded = 1, Wireframe = 2 };
    Display display = Display::Textured;

    // Previews and the plain displays are always rasterised.
    bool tracesPaths() const noexcept { return engine == Engine::Paths && shading == Shading::Final && display == Display::Textured; }

    static Render3DOptions fromValues(const std::vector<float>& values);
    bool operator==(const Render3DOptions& o) const {
        return precision == o.precision && useDefaultPrecision == o.useDefaultPrecision &&
               resolutionScale == o.resolutionScale &&
               background == o.background && ambient == o.ambient && headlight == o.headlight &&
               shading == o.shading && display == o.display && depthOutput == o.depthOutput && motionBlur == o.motionBlur &&
               motionSamples == o.motionSamples && shutterAngle == o.shutterAngle && shutterPhase == o.shutterPhase && reflections == o.reflections &&
               deepTaps == o.deepTaps && holdout == o.holdout && engine == o.engine && paths == o.paths;
    }
};

// What a render can put out besides its picture: its layers (AOVs), numbers in
// 32-bit float, exact where a surface is (alpha 1) and zero elsewhere (alpha
// 0); never premultiplied, never a mean of two surfaces.
enum class SceneLayer : std::uint8_t {
    Picture = 0,
    Depth = 1,      // r = g = b (Render3DOptions::DepthOutput)
    Normal = 2,     // world space, unit length, with the normal map
    NormalView = 3, // the same in camera space (x right, y up, z to the camera)
    Position = 4,   // world space, metres
    Velocity = 5    // r, g: pixels until the next frame, right and up
};
inline constexpr int SceneLayerCount = 6;
constexpr std::uint32_t sceneLayerBit(SceneLayer layer) noexcept { return 1U << static_cast<unsigned>(layer); }

// Pictures of a recipe row (SceneRecipeNode::pictures): a surface has one per
// TextureSlot, a card also its depth map, an environment light its picture in
// the first.
inline constexpr std::size_t ScenePictureSlots = 6;
inline constexpr std::size_t DepthMapPicture = 5;

struct SceneRecipe;
struct SimulationRecipe;
class EffectChain;

// A picture the 3D scene wears: a branch of the 2D graph (or a file) as a chain
// of its own, which the host renders at the size of the footage it starts from.
struct ScenePictureSource {
    std::shared_ptr<const EffectChain> chain;
    bool data = false;          // numbers (normals, depths), not colours
    std::uint64_t identity = 0; // of what the chain computes
};

// One 3D node of the graph, evaluated at a frame (keyframes applied).
struct SceneRecipeNode {
    SceneOp op = SceneOp::Transform;
    std::vector<float> values; // sceneParameters(op) layout, complete
    std::string text;          // Mesh3D: geometry file; Merge3D: camera name
    std::array<std::int32_t, 2> inputs{-1, -1}; // rows of earlier nodes; -1 = open
    bool enabled = true;       // bypassed: Transform/Merge pass Main on, generators yield nothing
    std::shared_ptr<const TextShape> shape; // Text3D: its outlines
    // Which pictures: rows of SceneRecipe::pictures; -1 = none.
    std::array<std::int32_t, ScenePictureSlots> pictures{-1, -1, -1, -1, -1, -1};
    // The time code a file is read at. Counts only for files that hold an
    // animation, which the evaluator finds out, so it is not in the hash of the
    // recipe but in SceneRecipe::moment.
    double time = 0.0;
    // The 3D subgraph whose camera projects the base colour (Projector), at
    // the frame it is held at; null = none.
    std::shared_ptr<const SceneRecipe> projector;
    // The effect graph node this row came from (EffectInstance::nodeId);
    // -1 = none. Identity only: not part of the hash (gizmo write-back).
    std::int32_t graphNode = -1;
    // Simulation rows: what it is, and which of it (SceneSimulation).
    std::shared_ptr<const SimulationRecipe> simulation;
    bool particles = false;
    bool volume = false;
    bool rigid = false;
    bool liquid = false;
    bool deformable = false;
    // Camera rows: the lens distortion of the camera (k1, k2, p1, p2; from
    // its Camera Tracker (3D) or set by hand). Hashed only when set, so a
    // camera without distortion keeps the hash it always had.
    std::array<float, 4> lens{0.0F, 0.0F, 0.0F, 0.0F};
};

// The 3D subgraph feeding one Render 3D node, as plain data: what the 2D
// effect graph hands to the 3D renderer (EffectMediaRequest::scene). Nodes
// are in topological order (inputs point at earlier rows), the last one
// is the root (what the Render node sees). Building it is cheap (no files,
// no GPU); evaluateRecipe() turns it into a Scene3D.
//
// `hash` identifies the recipe content exactly (ops, values, texts,
// wiring, render options); together with the asset versions and the render
// size it is the 3D cache key. Time enters through the values: they are
// evaluated at the frame, so two frames with an identical scene share one
// render and an animated value changes the hash.
struct SceneRecipe {
    // The same scene at another frame: where a picture locked to a surface was
    // projected (SurfaceProjection::lockFrame).
    struct Moment {
        std::int64_t frame = 0;
        std::shared_ptr<const SceneRecipe> recipe;
    };

    std::vector<SceneRecipeNode> nodes;
    Render3DOptions render;
    // Width / height of the clip picture: of what projectors see, and of cards
    // whose picture has not arrived.
    float cardAspect = 16.0F / 9.0F;
    std::vector<Moment> locks;
    std::vector<ScenePictureSource> pictures;
    // How much wider than the picture the render is (at least 1): Render 3D sets
    // it when the active camera has lens distortion, renders the scene that
    // much larger (gate and pixels) and distorts it back into the picture
    // (EffectKernel::LensDistort). 1 = none, not hashed.
    float overscan = 1.0F;
    std::uint64_t hash = 0;
    // Identity of the times files are read at; 0 without files.
    std::uint64_t moment = 0;

    // Appends a node and returns its row.
    std::int32_t add(SceneRecipeNode node);
    // Computes `hash` and `moment`; call after the last change.
    void finalize();
    bool isEmpty() const noexcept { return nodes.empty(); }
    // Rows in order, inputs earlier than their node, values complete.
    bool validate(std::string* error) const;
};

// TRS matrix of a transform block starting at `offset` in `values`.
Mat4 transformFromValues(const std::vector<float>& values, int offset = 0);
