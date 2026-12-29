#pragma once

#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Model/Scene3D.h"
#include "backend/Simulation/SimulationMeshes.h"
#include "backend/Simulation/Rigid/RigidFrame.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

// The camera a scene is seen through.
struct RenderView {
    Mat4 cameraWorld;
    CameraOptics optics;
    bool fromScene = false; // false = the default view (no camera in the scene)
};

// The scene's active camera, else `defaults` placed at (0, 0, 5) looking at
// the origin (so a scene without a camera still shows its content).
RenderView renderViewOf(const Scene3D& scene, const std::vector<Mat4>& world,
                        const CameraOptics& defaults);

// Layers of the shadow map array: one per directional or spot light and per
// projector that tests occlusion, six per point light. What GPUs offer.
inline constexpr int MaximumShadowViews = 1024;
// The environment as parallel lights, for its shadows; the GPU finds them
// (Shaders/scene3d_dome.comp). Texels of the edge of their maps.
inline constexpr int DomeLights = 32;
inline constexpr int DomeTexels = 1024;
// Of all shadow maps together: beyond that the finest ones get coarser.
inline constexpr std::int64_t MaximumShadowTexels = std::int64_t(1) << 27;

// GPU-ready blocks of one render, built on the CPU in one linear pass over
// the node table and copied into the uniform / storage buffers as they are
// (layouts match Shaders/Scene3D/scene.glsl exactly; checked by
// static_assert). The per-pixel and per-vertex work (transforms, depth,
// shading) runs on the GPU; the CPU only multiplies matrices per node.

// std140, binding 0.
struct CameraBlock {
    float viewProjection[16];
    float view[16];
    float nextViewProjection[16];   // of the next frame (velocity)
    float environmentFromWorld[16]; // rotation of the environment light
    float cameraPosition[4];        // xyz, w = 1 + the draw of the water it is in, or 0
    float ambient[4];               // rgb, w = headlight (1 = on, only without lights)
    float environment[4];           // rgb factor
    float size[4];                  // width, height, 1 / width, 1 / height
    // x lights, y shading (Render3DOptions::Shading), z an environment is there,
    // w depth output (Render3DOptions::DepthOutput)
    std::int32_t counts[4];
    // x = Render3DOptions::Display, y = where the light clusters begin in the lists or -1,
    // z = where the dome lights begin in the shadow views or -1, w = reflects the picture
    std::int32_t display[4];
    float slices[4];                // of the clusters: logarithm of the first distance, slices a unit of it
    float fog[4];                   // SceneFog, as Shaders/Scene3D/fog.glsl reads it
    float fogShape[4];
    float fogLook[4];
    float fogCurve[4 * SceneFog::Knots]; // density and all of it below, of each knot up, then out
};
static_assert(sizeof(CameraBlock) == 928, "std140 layout of CameraBlock");

// std430, binding 1; one per draw, indexed by gl_InstanceIndex (firstInstance).
struct DrawRecord {
    enum Flag : std::int32_t { FrontOnly = 1, Occluded = 2, Mirrored = 4, DepthDistance = 8, FacesCamera = 16 };
    float model[16];
    float normal[16];
    float nextModel[16];
    float projectorModel[16]; // where the surface was when the picture was projected
    float baseColor[4]; // rgb, opacity
    float emission[4];  // rgb, alpha threshold
    float surface[4];   // metallic, roughness, normal strength, order among coplanar see-through draws
    float relief[4];    // displacement strength (0: none), cell of the grid in uv (x, y), way to the next mesh
    std::int32_t flags[4]; // SurfaceShading, SurfaceAlpha, bits of the pictures (texture index), projector or -1
    std::int32_t bits;     // Flag
    float scatter;         // SurfaceWater, 1 / m
    float glass[2];        // transmission, index of refraction (paths alone)
    float water[4];        // SurfaceWater: depth (0: none), foam, ripples, seconds
    float rock[2];         // SurfaceRock: strength, metres of its largest forms
    float unused[2];
};
static_assert(sizeof(DrawRecord) == 384, "std430 layout of DrawRecord");

// std430, binding 2.
struct LightRecord {
    float position[4];  // xyz, LightKind
    float direction[4]; // xyz = the way the light travels, cosine of the outer cone
    float color[4];     // rgb * intensity, cosine of the inner cone
    float shadow[4];    // first layer or -1, ShadowFilter, bias (texels), softness
    float reach[4];     // metres it goes, 0 = any distance; 1 = casts shadows; area (m2)
    float across[4];    // xyz: of an area light from its middle to the edges
    float up[4];
};
static_assert(sizeof(LightRecord) == 112, "std430 layout of LightRecord");

// std430, binding 3: one layer of the shadow map array.
struct ShadowRecord {
    float viewProjection[16];
    // Texels of this map, metres one covers (at 1 m for perspective views),
    // near (0: parallel), far (parallel: the depth covered).
    float shape[4];
    float toLight[4]; // of a dome light
    float color[4];
};
static_assert(sizeof(ShadowRecord) == 112, "std430 layout of ShadowRecord");

// std430, binding 4.
struct ProjectorRecord {
    float viewProjection[16];
    float position[4]; // xyz, its layer of the shadow maps or -1
};
static_assert(sizeof(ProjectorRecord) == 80, "std430 layout of ProjectorRecord");

// What the CPU side of the renderer needs to know of a draw.
struct SceneDraw {
    MeshHandle mesh;
    MeshHandle nextMesh; // the same vertices at the next frame; null = as `mesh`
    // Pictures by TextureSlot, then the depth map (DepthMapPicture).
    std::array<std::int32_t, ScenePictureSlots> pictures{-1, -1, -1, -1, -1, -1};
    SurfaceAlpha alpha = SurfaceAlpha::Opaque;
    CullingMode culling = CullingMode::DoubleSided; // of the triangles as they arrive (mirrored ones swapped)
    bool catcher = false;
    bool water = false; // SurfaceMaterial::depth
    bool castsShadows = true;
    bool clampsPictures = false; // cards and projections end at the edge of the picture
    // Which of its indices; 0: all. Pieces of broken bodies share one mesh.
    std::uint32_t firstIndex = 0;
    std::uint32_t indices = 0;
};

// A simulation of the scene. Its shaders have a block of their own
// (RenderCore/Simulation/SimulationPainter).
struct SceneSimulationDraw {
    std::shared_ptr<const SimulationRecipe> recipe;
    Mat4 world;
    Mat4 nextWorld;
    bool particles = false;
    bool volume = false;
    float later = 0.0F; // seconds since the step that is shown (motion blur)
};

struct SceneFrameData {
    // Render3DOptions::holdout, in a render that shows one (camera.counts[1], scene.glsl).
    static constexpr std::int32_t HoldoutShading = 2;
    bool isHoldout() const noexcept { return camera.counts[1] == HoldoutShading; }

    CameraBlock camera{};
    std::vector<DrawRecord> draws; // of mesh and card nodes and of rigid bodies, in node order
    std::vector<SceneDraw> surfaces; // parallel to draws
    std::vector<LightRecord> lights;
    std::vector<ShadowRecord> shadows;
    std::vector<ProjectorRecord> projectors;
    std::vector<std::uint32_t> lists; // SceneClusters
    std::vector<SceneSimulationDraw> simulations;
    std::int32_t environmentPicture = -1;
    // The ball the maps of the environment's shadows cover; radius 0 = it casts none.
    Vec3 domeCentre;
    float domeRadius = 0.0F;
    int flatBlends = 0;  // see-through draws that a pixel sees at most once or twice
    int thickBlends = 0; // and those that may lie over themselves any number of times
    RenderView view;
    int width = 0;
    int height = 0;
};

// The scene at other times, row by row the same as the one that is rendered.
struct SceneMoments {
    const Scene3D* next = nullptr; // the next frame (velocity); null = nothing moves
    struct Lock {
        std::int64_t frame = 0;
        const Scene3D* scene = nullptr;
    };
    std::vector<Lock> locks; // SurfaceProjection::lockFrame
    // Where the rigid bodies are, by Scene3D::simulations; missing: a simulation that has
    // some is not drawn.
    std::vector<RigidFrameHandle> bodies;
    std::vector<SimulationMeshesHandle> meshes; // the same way
    // Frames that `scene` is off the one its meshes, bodies and simulations are of
    // (SceneMotion::sceneAt): they are moved on by it.
    float later = 0.0F;
};

// Fills `out` for an image of `width` x `height` pixels. `world` is
// evaluateWorld(scene) (passed in so callers can reuse the buffer).
void buildFrameData(const Scene3D& scene, const std::vector<Mat4>& world, const Render3DOptions& options,
                    const CameraOptics& defaultCamera, int width, int height, SceneFrameData* out,
                    const SceneMoments& moments = {});
