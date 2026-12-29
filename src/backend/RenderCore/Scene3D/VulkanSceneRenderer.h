#pragma once

#include "SceneTextureCache.h"

#include "backend/Color/ColorLut3D.h"
#include "backend/Deep/DeepImage.h"
#include "backend/Deep/DeepRecipe.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/RenderCore/Frames/DeviceImage.h"
#include "backend/RenderCore/Simulation/SimulationMatter.h"
#include "backend/RenderCore/Simulation/SimulationStates.h"

#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Render/SceneFrameData.h"
#include "backend/Scene3D/Render/SceneMotion.h"
#include "backend/Scene3D/Render/ViewportOverlay.h"

#include <QImage>
#include <QString>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

// One render: `frame` from buildFrameData() (its size is the render size).
struct SceneRenderJob {
    const SceneFrameData& frame;
    Render3DOptions::Precision precision = Render3DOptions::Precision::Half; // of the picture; layers are 32 bit
    std::array<float, 4> background{0.0F, 0.0F, 0.0F, 0.0F};                 // straight alpha, linear
    bool overlays = false;                                                   // grid and axes (viewer only)
    unsigned layers = sceneLayerBit(SceneLayer::Picture);
    const std::vector<ScenePicture>* pictures = nullptr; // by the picture rows of the scene
    SimulationSource* simulations = nullptr;             // null: those of the scene show nothing
    // Motion blur: the picture is the mean of these (the layers stay those of `frame`), or
    // it is smeared along the motion while the shutter is open.
    const std::vector<SceneFrameData>* moments = nullptr;
    SceneMotion::Shutter shutter;
    // Of a deep picture: taps of a pixel, by which edges cover a share of it.
    int deepTaps = 4;
};

using SceneLayerImages = std::array<std::shared_ptr<const DeviceImage>, SceneLayerCount>;

// One deep picture: `recipe` and what it is made of.
struct SceneDeepJob {
    const DeepRecipe& recipe;
    // By node: the render of a Scene (its layers do not matter), the file of a File;
    // neither = nothing there.
    struct Source {
        const SceneRenderJob* scene = nullptr;
        std::shared_ptr<const DeepImage> file;
    };
    std::vector<Source> sources;
    std::vector<std::shared_ptr<const ColorLut3D>> conversions; // by node; of a Grade
    std::vector<std::shared_ptr<const DeviceImage>> pictures;   // by picture row
    // Wanted (bits by SceneLayer): what a camera sees, the distance of the nearest sample
    // and the numbers it carries; and the samples themselves in memory (waits for the GPU).
    unsigned layers = sceneLayerBit(SceneLayer::Picture);
    bool samples = false;
    bool numbers = false; // of the samples

    bool carriesNumbers() const noexcept {
        return numbers || (layers & (sceneLayerBit(SceneLayer::Normal) | sceneLayerBit(SceneLayer::Position) | sceneLayerBit(SceneLayer::Velocity))) != 0;
    }
};
struct SceneDeepResult {
    SceneLayerImages layers; // 32 bit, straight alpha
    DeepImage samples;
};

// Rasterises a Scene3D on the shared Vulkan device.
//
//   simulations -> shadow maps -> opaque (4x MSAA) -> see-through surfaces into lists of
//   the pixels, those in order -> see-through particles -> resolve, which goes through
//   the volumes between the surfaces -> picture;
//   data pass -> the layers of numbers
//
//  - Reversed Z (near = 1, far = 0) in 32 bit, from a centimetre to kilometres.
//  - Any number of see-through surfaces may lie over each other, right pixel by pixel
//    where they cut through one another. The lists have the room the last pictures
//    needed: a picture that needs more is made again, one that needs more than the
//    memory may give in bands. Only then does the CPU wait.
//  - The layers come from a pass of their own with one attachment per layer that
//    is asked for (none: no pass). Never averaged and never multiplied by alpha:
//    a pixel holds the numbers of one surface point, the one at its centre or,
//    where only a corner is covered, at the first sample that hits. Alpha is 1
//    where there is a surface.
//  - Deep pictures hold every surface under the centre of a pixel, any number of
//    them: what is opaque from a pass of its own, see-through surfaces before it
//    counted first and then written each to its place (RenderCore/Deep). The one
//    thing the CPU waits for is their number, to make room for exactly them.
//  - Meshes, textures and shadow maps stay on the GPU until something changes.
//
// Every picture is a DeviceImage of its own (GENERAL, straight alpha, top row
// first) that the 2D chain samples in place. renderToDevice() only records and
// submits: the picture is complete for whatever is submitted to the same queue
// afterwards; readback() waits.
//
// Thread-safe (one render at a time). The images keep the GPU state alive, so
// they may outlive the renderer.
class VulkanSceneRenderer final {
public:
    struct Statistics {
        std::uint64_t renders = 0;
        std::uint64_t meshUploads = 0;
        std::uint64_t meshBytes = 0; // device memory of cached meshes
        std::size_t cachedMeshes = 0;
        std::uint64_t textureBuilds = 0;
        std::uint64_t textureBytes = 0;
        std::uint64_t shadowPasses = 0;      // renders that had to draw shadow maps
        std::uint64_t dataPasses = 0;        // renders with layers
        std::uint64_t deepRenders = 0;       // composeDeep()
        std::uint64_t deepSamples = 0;       // the last of them could hold
        std::uint64_t deepBuffers = 0;       // created (not reused)
        std::uint64_t mostFragments = 0;     // see-through surfaces of a picture that were counted
        std::uint64_t repeats = 0;           // pictures made again with more room for them
        std::uint64_t deviceImages = 0;      // created (not reused)
        std::uint64_t reusedImages = 0;      // taken from the pool
        std::uint64_t simulationSteps = 0;   // simulated
        std::uint64_t sharedFieldBytes = 0;  // of simulations put into main memory so far
        std::uint64_t simulationLoads = 0;   // baked frames uploaded
        std::uint64_t simulationBytes = 0;   // device memory of their states
        ParticlePager::Statistics particlePages;
        std::uint64_t idleFlushes = 0;       // batches of retired images made reusable (fenced)
        std::uint64_t readbacks = 0;
        std::uint64_t previews = 0;          // finished previews
        int samples = 1;
        bool gpuTimestamps = false;          // GPU times reach the PerfProbe table
    };

    // `queue`: the one its readers submit to.
    static std::unique_ptr<VulkanSceneRenderer> create(std::shared_ptr<VulkanContext> context, QString* error,
                                                       VulkanContext::Queue queue = VulkanContext::Queue::Graphics);
    ~VulkanSceneRenderer();
    VulkanSceneRenderer(const VulkanSceneRenderer&) = delete;
    VulkanSceneRenderer& operator=(const VulkanSceneRenderer&) = delete;

    // Grid and axes for renders with `overlays`.
    void setOverlay(const ViewportOverlaySettings& settings);

    bool renderToDevice(const SceneRenderJob& job, SceneLayerImages* images, QString* error);
    bool composeDeep(const SceneDeepJob& job, SceneDeepResult* result, QString* error);
    // Viewer preview, in two halves so the GPU renders while the caller goes on:
    // finishPreview() waits and converts to 8-bit sRGB RGB32 in `image` (reused
    // when the size fits). Not colour-managed (an overview). A new begin replaces
    // an unfinished preview.
    bool beginPreview(const SceneRenderJob& job, QString* error);
    bool finishPreview(QImage* image, QString* error);
    // False: see-through surfaces are missing, the next preview has room for them.
    bool previewIsWhole() const;
    // renderToDevice() + readback of one layer: straight RGBA32F.
    bool render(const SceneRenderJob& job, SceneLayer layer, QImage* image, QString* error);

    // `picture` as SceneTextureCache::finished() makes it; waits. Null with an error.
    std::shared_ptr<const DeviceImage> texture(const ScenePicture& picture, QString* error);
    // What `job` shows of its simulations, to be looked at by others on the same queue. Null
    // with an error, or without one if there is nothing.
    std::shared_ptr<const SimulationMatter> matter(const SceneRenderJob& job, QString* error);
    // A step of a simulation as it is on the GPU, simulated (never a bake); waits.
    // `pictures`: by the picture rows of the scene, those of this step.
    bool simulate(const SimulationRecipe& recipe, SimulationSource& source, const std::vector<ScenePicture>& pictures, SimulationFrame* out,
                  QString* error);
    // The mesh round the liquid of `recipe` (LiquidMesher), simulated or from a bake. Waits
    // for the GPU, a few steps at a time: whoever renders meanwhile does not wait for it.
    // Null with an error, or without one if `goesOn` said no.
    SimulationMeshesHandle meshes(const SimulationRecipe& recipe, SimulationSource& source, const std::vector<ScenePicture>& pictures, std::uint64_t content,
                                const std::function<bool()>& goesOn, QString* error);
    // Brings a simulation that pushes its rigid bodies to its step and measures what flows
    // round them there (SimulationSource::exchange). Waits like meshes(). False with an
    // error, or without one if `goesOn` said no.
    bool meet(const SimulationRecipe& recipe, SimulationSource& source, const std::vector<ScenePicture>& pictures, const std::function<bool()>& goesOn, QString* error);
    // Why a simulation of the last render shows nothing; empty: all is well.
    QString simulationError() const;
    // Particles that take more go through the GPU chunk by chunk (tests, small GPUs).
    void setParticleBudget(const ParticlePager::Budget& budget);

    bool isLost() const; // with its device: the driver crashed
    // The simulations as far as they are kept outside of the GPU: for the renderer that comes
    // after this one (SimulationStates::Saved).
    std::shared_ptr<SimulationStates::Saved> takeSimulations();
    void adoptSimulations(std::shared_ptr<SimulationStates::Saved> saved);

    Statistics statistics() const;
    // The fields of simulations that may be in main memory are, as if the GPU were full.
    void setFieldsShared(bool always);
    // As if no more than `bytes` were free for the particles of a picture.
    void setMostForSplats(std::uint64_t bytes);
    // Budget of the GPU mesh cache in bytes (default 1 GiB).
    void setMeshBudget(std::uint64_t bytes);
    // Most memory the lists of see-through surfaces may take; 0 (default) = a share of
    // what the GPU has free.
    void setFragmentBudget(std::uint64_t bytes);

private:
    class Impl;
    explicit VulkanSceneRenderer(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_; // shared with the device images it produced
};
