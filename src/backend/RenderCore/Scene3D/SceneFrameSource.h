#pragma once

#include "SceneFootage.h"
#include "ScenePictureRenderer.h"
#include "VulkanSceneRenderer.h"
#include "SceneTextureCache.h"

#include "backend/Color/ColorManagement.h"
#include "backend/Deep/DeepRecipe.h"
#include "backend/Effects/Stack/EffectChain.h"
#include "backend/OpenFx/OfxRenderer.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/RenderCore/Simulation/SimulationMeshCache.h"
#include "backend/RenderCore/PathTracing/PathTracer.h"
#include "backend/Scene3D/Graph/SceneEvaluator.h"
#include "SceneFilePictures.h"

#include "backend/Scene3D/Import/SceneAssetCache.h"
#include "backend/Scene3D/Render/Render3DCache.h"
#include "backend/Scene3D/Render/SceneFrameData.h"
#include "backend/Scene3D/Render/ViewportOverlay.h"
#include "backend/Simulation/Rigid/RigidSolver.h"
#include "backend/Simulation/BakedFrames.h"
#include "backend/Simulation/VolumeFile.h"

#include <QImage>
#include <QSize>
#include <QString>

#include <array>
#include <memory>
#include <mutex>
#include <vector>

// The pictures of a recipe on the device, by row, and what they look like to the
// cards. `identity`: equal = the same pixels.
struct ScenePictures {
    std::vector<ScenePicture> images;
    std::vector<float> aspects; // width / height as shown; 0 = not there
    std::uint64_t identity = 0;
};

// The host side of Render 3D, of deep nodes and of OpenFX plugins: turns a scene, deep or
// plugin media request (EffectMediaRequest::scene, ::deep, ::plugin) into a working-space picture for the viewer
// and the export. Per request: evaluate the recipe (files through the
// shared asset cache), render the 2D pictures its surfaces wear, look the
// Render3DKey up in the render cache and only on a miss build the GPU blocks and
// render: all layers the graph asks for in one go. Everything that does
// not change between frames is therefore computed once.
//
// Pictures stay on the GPU: frame() returns a descriptor whose deviceImage
// (RGBA16F/32F, GENERAL) the viewer and the export sample directly as a
// media slot; no readback, no upload, no conversion. They are
// complete for later submissions to `queue`. They are straight
// alpha in the OCIO working space
// (VideoFrameDescriptor::ColorState::Working); the colour pipeline skips
// its input stage for them. Without a Vulkan device frame() returns null
// (the slot renders transparent) and lastError() says why.
class SceneFrameSource final : private SimulationSource {
public:
    struct Settings {
        QSize renderSize{1920, 1080};  // the timeline format; times Resolution Scale
        bool overlays = false;         // grid / axes (viewer only)
        ViewportOverlaySettings overlay;
        SceneImportOptions import;     // convention of files without metadata
        CameraOptics defaultCamera;    // scenes without a camera
        // Render 3D nodes set to "Settings default".
        Render3DOptions::Precision defaultPrecision = Render3DOptions::Precision::Half;
        ColorTransformRequest color;   // of the footage surfaces wear
    };
    struct Statistics {
        std::uint64_t requests = 0;
        std::uint64_t renders = 0;   // cache misses that rendered
        std::uint64_t cacheHits = 0;
        std::uint64_t pictures = 0;  // 2D branches rendered for surfaces
        std::uint64_t simulationSteps = 0; // by the renderer there is now
    };

    // `pictures` (may be null: surfaces wear nothing) and the renders submit to
    // `queue`, that of whoever reads the results. `context` null:
    // VulkanContext::shared() on first use.
    // Baked simulations come from `bakes`, which outlives this.
    explicit SceneFrameSource(std::unique_ptr<ScenePictureRenderer> pictures = nullptr,
                              VulkanContext::Queue queue = VulkanContext::Queue::Graphics,
                              std::shared_ptr<VulkanContext> context = nullptr, SimulationStore& bakes = SimulationStore::shared());
    ~SceneFrameSource() override;
    SceneFrameSource(const SceneFrameSource&) = delete;
    SceneFrameSource& operator=(const SceneFrameSource&) = delete;

    void setSettings(const Settings& settings);
    Settings settings() const;

    // The layer a scene request asks for as a frame descriptor (packed float,
    // ColorState::Working), or null for non-scene requests and failures.
    // `footage`: of EffectMediaRequest::worn(). `missing`: why the picture is less than was
    // asked for (a file must not have such a one), else empty.
    std::shared_ptr<const VideoFrameDescriptor> frame(const EffectMediaRequest& request, const SceneFootage& footage = {}, QString* missing = nullptr);
    // The samples a deep request makes, in memory (for a file). Waits for the GPU.
    bool samples(const EffectMediaRequest& request, const SceneFootage& footage, DeepImage* out, QString* error);
    // The numbers of the simulation at row `node` of `recipe` and its rigid bodies (null:
    // none), simulated and never taken from a bake: this is what makes one. Waits for the
    // GPU. Frame after frame each costs a single step.
    bool simulate(const SceneRecipe& recipe, std::size_t node, const SceneFootage& footage, SimulationFrame* out, RigidFrameHandle* bodies, QString* error);
    // The surface of its liquid as it is shown (from a bake if there is one), for a file.
    // Waits for it; null with an error.
    SimulationMeshesHandle meshesOf(const SceneRecipe& recipe, std::size_t node, const SceneFootage& footage, QString* error);
    // For the 3D view, whose renderer draws simulations of its own accord: pass it on
    // in SceneRenderJob::simulations.
    SimulationSource& simulations() noexcept { return *this; }
    // Called from another thread when a picture an imported material names has been read,
    // a plugin has rendered one, there are more samples of traced paths or the surface of a
    // liquid is there. Until then renders show the material without it, the last picture of
    // the node and the last surface; without `ready` they wait.
    void setPicturesReady(std::function<void()> ready);
    // What this one has simulated, as far as it is kept outside of the GPU, for the next one;
    // to be called before its first picture.
    std::shared_ptr<SimulationStates::Saved> takeSimulations();
    void adoptSimulations(std::shared_ptr<SimulationStates::Saved> saved);
    // The pictures of `recipe` alone and of the files it loads, for the 3D view.
    ScenePictures pictures(const SceneRecipe& recipe, const SceneFootage& footage);

    Statistics statistics() const;
    QString lastError() const;
    SceneAssetCache& assets() noexcept { return *assets_; }
    // The same cache, shared (SceneHost), so a file is imported once for both.
    std::shared_ptr<SceneAssetCache> sharedAssets() const { return assets_; }

private:
    using Frame = std::shared_ptr<const VideoFrameDescriptor>;
    struct Rendered {
        std::array<Frame, SceneLayerCount> layers;
        std::vector<Frame> footage; // named by address in the key: stays while the key does
    };
    // A 2D branch that was rendered.
    struct Picture {
        std::uint64_t identity = 0;
        ScenePicture image;
        float aspect = 0.0F;
        std::vector<Frame> footage;
        std::uint64_t lastUsed = 0;
    };
    // A scene ready to be rendered.
    struct Shot {
        SceneFrameData data;
        std::vector<SceneFrameData> moments; // of motion blur by samples
        SceneMotion::Shutter shutter;        // of motion blur by velocity
        ScenePictures pictures;
        Render3DKey key;
    };
    struct Conversion {
        std::string from;
        std::string to;
        std::shared_ptr<const ColorLut3D> lut;
    };
    // SimulationSource, called by a renderer. They have a lock of their own: the 3D
    // view asks while this one renders.
    SimulationStep step(const SimulationRecipe& recipe, std::int32_t step) override;
    SimulationSolver::Grids grids(const SimulationRecipe& recipe) override;
    std::shared_ptr<const SimulationFrame> baked(const SimulationRecipe& recipe) override;
    bool bodies(const SimulationRecipe& recipe, const std::vector<ScenePicture>& pictures, bool waits, RigidFrameHandle* out) override;
    BodyExchange* exchange(const SimulationRecipe& recipe) override;
    bool meshes(const SimulationRecipe& recipe, const std::vector<ScenePicture>& pictures, bool waits, SimulationMeshesHandle* out) override;

    // All with mutex_ held.
    // The key alone while `found` says its render is known.
    template <typename Found>
    void prepare(const SceneRecipe& recipe, const SceneRecipe* next, const SceneFootage& footage, std::vector<Frame>* used, Found found,
                 Shot* shot);
    // Into the cache; the layer that was asked for.
    Frame keep(const Render3DKey& key, std::shared_ptr<Rendered> rendered, const SceneLayerImages& images, std::size_t wanted);
    Frame pluginOf(const EffectMediaRequest& request, const SceneFootage& footage);
    // The picture of Render3DOptions::Engine::Paths. False: this scene has to be rasterised.
    bool tracedOf(const EffectMediaRequest& request, Shot* shot, Frame* out);
    std::uint64_t tracedIdentity(const Render3DKey& key) const;
    Frame deepOf(const EffectMediaRequest& request, const SceneFootage& footage, DeepImage* samples);
    std::shared_ptr<const ColorLut3D> conversion(const std::string& from, const std::string& to);
    std::vector<Frame> framesOf(const EffectChain& chain, const std::vector<SceneMedia>& media);
    Frame layerOf(const EffectMediaRequest& request, const SceneFootage& footage);
    ScenePictures picturesOf(const SceneRecipe& recipe, const SceneFootage& footage, std::vector<Frame>* used);
    const Picture* picture(const ScenePictureSource& source, const std::vector<SceneMedia>& media);
    // Those of `scene`'s files, behind the pictures of the graph.
    void addFiles(const SceneRecipe& recipe, const Scene3D& scene, ScenePictures* pictures);
    // Stands for a file that is not there (yet): white, or no bumps.
    const Picture* neutral(bool normals);
    const Picture* render(std::uint64_t identity, const EffectChain& chain, std::vector<Frame> frames, bool data);
    void trimCaches();
    // Of the GPU memory nobody else needs now, with the `held` bytes of a cache.
    std::uint64_t cacheRoom(std::uint64_t held) const;
    static constexpr std::uint64_t LeastCache = std::uint64_t(128) << 20;
    void noteSimulations(); // why one of the last render is not as it should be
    // After a crash of the driver: all of the lost device goes, simulations and traced pictures
    // go on from what is in RAM and on the drive.
    void renew();
    bool ensureContext(QString* error);
    bool createRenderer(QString* error); // any thread
    bool ensureRenderer();

    std::mutex creating_; // of the next three until they are there
    std::shared_ptr<VulkanContext> context_;
    const VulkanContext::Queue queue_;
    std::shared_ptr<VulkanSceneRenderer> renderer_; // meshes_ may still use the last one
    bool rendererFailed_ = false;
    std::shared_ptr<SimulationStates::Saved> saved_; // for the next renderer
    std::shared_ptr<PathTracer::Finished> traced_;   // and the next tracer
    bool overlayDirty_ = true;
    std::unique_ptr<ScenePictureRenderer> pictureRenderer_;
    bool colorReady_ = false;
    std::vector<Picture> pictures_;
    SceneFilePictures files_;
    std::function<void()> picturesReady_; // set before the first render
    std::vector<std::uint64_t> unreadable_; // files, by identity: not tried again
    std::vector<Conversion> conversions_;
    std::uint64_t call_ = 0;
    std::shared_ptr<SceneAssetCache> assets_ = std::make_shared<SceneAssetCache>();
    mutable std::mutex mutex_;
    SimulationStore& bakes_;
    BakedFrames played_{bakes_};
    struct Steps {
        std::mutex mutex;
        std::unique_ptr<SimulationStepper> stepper;
        VolumeFiles files;
        SceneImportOptions import;
        float aspect = 16.0F / 9.0F;
        // The moment made last: the one before the next.
        std::shared_ptr<const SimulationTimeline> timeline;
        std::int64_t frame = 0;
        SimulationMoment moment;
        QString error;
    } steps_;
    RigidSolver rigid_; // reads the files of assets_ and bakes_
    Settings settings_;
    Render3DCache<Rendered> cache_{LeastCache};
    Statistics statistics_;
    QString missing_; // of the last frame()
    QString lastError_;
    std::uint64_t views_ = 0; // changes of settings no key holds
    // They call picturesReady_: they go first.
    std::unique_ptr<OfxRenderer> plugins_;
    std::unique_ptr<PathTracer> paths_;
    SimulationMeshCache meshes_;
};
