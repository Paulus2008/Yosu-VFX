#include "VulkanSceneRenderer.h"

#include "HalfFloat.h"
#include "SceneImagePool.h"
#include "SceneMeshCache.h"
#include "ScenePipelines.h"

#include "backend/Profiling/PerfProbe.h"
#include "backend/RenderCore/Liquid/LiquidMesher.h"
#include "backend/RenderCore/Deep/DeepCompositor.h"
#include "backend/RenderCore/Device/GpuTimer.h"
#include "backend/RenderCore/Frames/DeviceImageVulkan.h"
#include "backend/RenderCore/Simulation/SimulationPainter.h"
#include "backend/Scene3D/Model/Hash64.h"
#include "backend/Simulation/Deformable/DeformableSkin.h"

#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QObject>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>

namespace {

Q_LOGGING_CATEGORY(lcSceneRenderer, "fx.scene.renderer", QtWarningMsg)

constexpr std::uint32_t SlotCount = 4;
constexpr std::uint32_t FrameBuffers = 7; // blocks of set 0
constexpr std::uint64_t FragmentBytes = 24; // Shaders/Scene3D/fragments.glsl
constexpr std::uint32_t MostBands = 64;
constexpr int MostTries = 8; // to find room for the see-through surfaces of a picture
constexpr VkDeviceSize NoData = 512; // stands for buffers a draw has nothing for
constexpr std::uint64_t FragmentShare = 4; // of the free memory the lists may take
constexpr std::uint64_t LeastFragments = std::uint64_t(512) << 20; // even on a full GPU: then in the memory it shares with the CPU
constexpr int MostShadowTexels = 4096;
// Cells up to 32 pixels: the levels above took 0.7 ms each (RTX 5080) and saved a ray nothing.
constexpr std::uint32_t SeenLevels = 6;

// One submission: what the CPU writes for it and what must live until it is
// done. The slots form a ring; recording waits only if all are under way.
struct Slot {
    explicit Slot(SceneGpu& gpu) : descriptors(gpu) {}

    VkCommandBuffer command = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    SceneDescriptors descriptors;
    GpuBuffer blocks;   // camera, draws, lights, shadow views, projectors
    GpuBuffer readback;
    GpuBuffer number; // of the deep samples it counted, or of the fragments of its bands
    std::uint32_t bands = 0; // whose fragments it counted
    std::vector<std::shared_ptr<const DeviceImage>> pictures; // read by it
    std::uint64_t frame = 0;
    bool pending = false; // submitted, fence not seen yet
    bool timed = false;
    Probe probe = Probe::GpuSceneRender;
    // A preview awaiting finishPreview().
    int width = 0;
    int height = 0;
    bool half = true;
};

// The images a render works in, by format and sample count. They only grow (a
// frame uses their corner), so nodes of different sizes do not make them anew.
struct Attachments {
    GpuImage color;
    GpuImage depth;
    VkFramebuffer opaque = VK_NULL_HANDLE;
    GpuImage discs; // see-through particles, for scenes that have some
    VkFramebuffer over = VK_NULL_HANDLE;
};

// The see-through surfaces of the pixels (Shaders/Scene3D/fragments.glsl). How many
// there are is only known when they are drawn: a picture that did not fit is made again.
struct FragmentLists {
    GpuBuffer heads;
    GpuBuffer fragments;
    VkFramebuffer framebuffer = VK_NULL_HANDLE; // without a picture
    int width = 0;
    int height = 0;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    std::uint64_t wanted = 0; // by the last picture, at most
    std::uint32_t bands = 1;  // of a picture that is too much for the memory at once
    std::uint64_t frame = 0;  // that used them last

    std::uint64_t capacity() const noexcept { return fragments.size / FragmentBytes; }
};

// What is opaque in a deep render; grown and kept in the same way.
struct DeepTargets {
    GpuImage color;
    GpuImage distance;
    GpuImage numbers; // where a deep picture carries them
    GpuImage depth;
    GpuImage reach; // the farthest distance of a pixel, one tap
    VkFramebuffer solid = VK_NULL_HANDLE;
    VkFramebuffer layers = VK_NULL_HANDLE; // the depth alone
    VkSampleCountFlagBits taps = VK_SAMPLE_COUNT_1_BIT;
};

// Shadow maps: a layer for each view.
struct ShadowMaps {
    GpuImage image;
    std::vector<VkImageView> layers;
    std::vector<VkFramebuffer> framebuffers;
    std::uint64_t content = 0; // what they show; 0 = nothing
    std::uint64_t made = 0;    // the frame that made the array
};

// What reflections see of the picture (Shaders/scene3d_seen.comp), with its levels.
struct SeenPicture {
    GpuImage color;
    GpuImage nearest;
    std::vector<VkImageView> colors; // by level
    std::vector<VkImageView> nears;
};

struct Pass {
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    int width = 0;
    int height = 0;
    int top = 0; // a band of it
    int rows = 0; // 0 = all
};

struct SmearPush { // Shaders/scene3d_smear.frag
    float opens = 0.0F;
    float closes = 0.0F;
    std::int32_t tile = 1;
    std::int32_t steps = 1;
};

// What a draw needs bound: resolved once per frame, used by every pass.
struct Bound {
    const GpuMesh* mesh = nullptr;
    const GpuMesh* next = nullptr;
    VkDescriptorSet material = VK_NULL_HANDLE;
};

} // namespace

class VulkanSceneRenderer::Impl final : public std::enable_shared_from_this<VulkanSceneRenderer::Impl> {
public:
    Impl(std::shared_ptr<VulkanContext> context, VulkanContext::Queue queue)
        : gpu_(std::move(context)), device_(gpu_.device()), queue_(queue), pipelines_(gpu_), pool_(gpu_), meshes_(gpu_),
          textures_(gpu_, pipelines_), deepBuffers_(gpu_), deep_(gpu_, deepBuffers_), solver_(gpu_, queue), states_(gpu_, solver_),
          painter_(gpu_, pipelines_, solver_, deepBuffers_), reader_(gpu_), mesher_(gpu_, solver_.liquid().sea()) {}

    ~Impl() {
        gpu_.context().waitIdle();
        dropMatter();
        timer_.destroy();
        gpu_.destroy(bent_);
        for (const auto& slot : slots_) {
            gpu_.destroy(slot->blocks);
            gpu_.destroy(slot->readback);
            gpu_.destroy(slot->number);
            if (slot->fence) vkDestroyFence(device_, slot->fence, nullptr);
        }
        for (auto& entry : attachments_) {
            release(entry.second);
        }
        release(lamps_);
        release(dome_);
        release(seen_);
        release(lists_);
        gpu_.retire(dataDepth_, 0);
        release(deepTargets_);
        gpu_.retire(overlayBuffer_, 0);
        gpu_.retire(zeros_, 0);
        if (commandPool_) vkDestroyCommandPool(device_, commandPool_, nullptr);
    }

    // Nobody renders any more. Pictures the slots read may be results of this very
    // renderer, which hold it: they go now, not with it.
    void close() {
        const std::lock_guard<std::mutex> lock(mutex_);
        gpu_.context().waitIdle();
        for (const std::unique_ptr<Slot>& slot : slots_) {
            if (slot) {
                slot->pictures.clear();
            }
        }
    }

    bool initialize(QString* error) {
        const bool half = gpu_.offers(VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT);
        const bool full = gpu_.offers(VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT);
        if (!half || !gpu_.offers(ScenePipelines::DataFormat, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) {
            *error = QObject::tr("The GPU cannot render into float color attachments.");
            return false;
        }
        fullFormat_ = full ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT;
        if (!pipelines_.initialize(error) || !deep_.initialize(error)) {
            return false;
        }
        chooseSamples();
        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = gpu_.context().queueFamily();
        if (!SceneGpu::check(vkCreateCommandPool(device_, &poolInfo, nullptr, &commandPool_), "vkCreateCommandPool",
                             error)) {
            return false;
        }
        for (std::unique_ptr<Slot>& slot : slots_) {
            slot = std::make_unique<Slot>(gpu_);
        }
        for (const std::unique_ptr<Slot>& slot : slots_) {
            VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            allocate.commandPool = commandPool_;
            allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocate.commandBufferCount = 1;
            const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            if (!SceneGpu::check(vkAllocateCommandBuffers(device_, &allocate, &slot->command), "vkAllocateCommandBuffers",
                                 error) ||
                !SceneGpu::check(vkCreateFence(device_, &fence, nullptr, &slot->fence), "vkCreateFence", error)) {
                return false;
            }
        }
        if (!gpu_.createBuffer(NoData, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, SceneGpu::HostMemory, &zeros_, error)) {
            return false;
        }
        std::memset(zeros_.mapped, 0, NoData);
        // What every render needs is made now, the rest when a scene asks for it.
        const ScenePassKey opaque{ScenePass::Opaque, VK_FORMAT_R16G16B16A16_SFLOAT, samples_, 0};
        const ScenePassKey resolve{ScenePass::Resolve, VK_FORMAT_R16G16B16A16_SFLOAT, samples_, 0};
        if (!pipelines_.pipeline({SceneProgram::Surface, opaque, CullingMode::DoubleSided, false}, error) ||
            !pipelines_.pipeline({SceneProgram::Resolve, resolve, CullingMode::DoubleSided, false}, error)) {
            return false;
        }
        timer_.create(gpu_.context(), SlotCount);
        setOverlay(ViewportOverlaySettings{});
        return true;
    }

    void setOverlay(const ViewportOverlaySettings& settings) {
        const std::lock_guard<std::mutex> lock(mutex_);
        overlayLines_ = viewportOverlayLines(settings);
        overlayDirty_ = true;
    }

    bool isLost() const { return gpu_.context().isLost(); }
    std::shared_ptr<SimulationStates::Saved> takeSimulations() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return states_.save();
    }
    void adoptSimulations(std::shared_ptr<SimulationStates::Saved> saved) {
        const std::lock_guard<std::mutex> lock(mutex_);
        states_.adopt(std::move(saved));
    }
    void setFieldsShared(bool always) {
        const std::lock_guard<std::mutex> lock(mutex_);
        states_.clear(frame_);
        solver_.dropScratch(UINT64_MAX);
        gpu_.setFieldsShared(always);
    }
    void setMostForSplats(std::uint64_t bytes) {
        const std::lock_guard<std::mutex> lock(mutex_);
        gpu_.setMostForSplats(bytes);
    }
    void setMeshBudget(std::uint64_t bytes) {
        const std::lock_guard<std::mutex> lock(mutex_);
        meshes_.setBudget(bytes);
    }

    Statistics statistics() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        Statistics result = statistics_;
        result.meshUploads = meshes_.uploads();
        result.meshBytes = meshes_.bytes();
        result.cachedMeshes = meshes_.size();
        result.textureBuilds = textures_.builds();
        result.textureBytes = textures_.bytes();
        result.deviceImages = pool_.statistics().created;
        result.reusedImages = pool_.statistics().reused;
        result.idleFlushes = pool_.statistics().flushes;
        result.deepBuffers = deepBuffers_.created();
        result.simulationSteps = states_.steps();
        result.sharedFieldBytes = gpu_.sharedBytes();
        result.simulationLoads = states_.loads();
        result.simulationBytes = states_.bytes();
        result.particlePages = solver_.pager().statistics();
        result.samples = static_cast<int>(samples_);
        result.gpuTimestamps = timer_.active();
        return result;
    }

    bool renderToDevice(const SceneRenderJob& job, SceneLayerImages* out, QString* error) {
        const std::lock_guard<std::mutex> lock(mutex_);
        out->fill(nullptr);
        if (!isValid(job, error)) {
            return false;
        }
        pool_.recycle();
        dropMatter(); // whoever traced is done with it
        QElapsedTimer clock;
        clock.start();
        const double gpuBefore = gpuMs_;
        simulateAll(job);
        const qint64 simulated = clock.elapsed();
        std::array<GpuImage, SceneLayerCount> images;
        const unsigned pictureBit = sceneLayerBit(SceneLayer::Picture);
        const bool blends = job.moments && !job.moments->empty() && (job.layers & pictureBit) != 0;
        const bool smears = !blends && job.shutter.isOpen() && (job.layers & pictureBit) != 0;
        const unsigned layers = job.layers | (smears ? sceneLayerBit(SceneLayer::Depth) | sceneLayerBit(SceneLayer::Velocity) : 0U);
        bool done = acquireOutputs(job, layers, &images, error);
        if (done && blends) {
            const unsigned rest = layers & ~pictureBit;
            done = (rest == 0 || renderOnce(withFrame(job, job.frame, rest), images, nullptr, error)) &&
                   renderMoments(job, images[static_cast<std::size_t>(SceneLayer::Picture)], error);
        } else if (done) {
            done = renderOnce(withFrame(job, job.frame, layers), images, nullptr, error) && (!smears || smear(job, &images, error));
        }
        for (std::size_t layer = 0; layer < images.size(); ++layer) { // not asked for, or lost
            if (images[layer] && (!done || (job.layers & sceneLayerBit(static_cast<SceneLayer>(layer))) == 0)) {
                pool_.give(images[layer], frame_);
                images[layer] = {};
            }
        }
        if (!done) {
            return false;
        }
        const char* const particles = drawn_.solid ? drawn_.soft ? "spheres and discs" : "spheres" : drawn_.soft ? "discs" : "no particles";
        const int volumes = painter_.volumes().count;
        finishFrame();
        ++statistics_.renders;
        qCDebug(lcSceneRenderer, "%d x %d, %zu moments, %zu surfaces, %zu simulations, %d volumes, %d lights, %s: %lld ms, %lld of them to simulate, %.0f ms of the GPU so far", job.frame.width, job.frame.height,
                job.moments ? job.moments->size() : 0, job.frame.surfaces.size(), job.frame.simulations.size(), volumes, job.frame.camera.counts[0],
                particles, static_cast<long long>(clock.elapsed()),
                static_cast<long long>(simulated), gpuMs_ - gpuBefore);
        for (std::size_t layer = 0; layer < images.size(); ++layer) {
            if (images[layer]) {
                (*out)[layer] = std::make_shared<Result>(shared_from_this(), images[layer]);
            }
        }
        return true;
    }

    bool composeDeep(const SceneDeepJob& job, SceneDeepResult* out, QString* error) {
        const std::lock_guard<std::mutex> lock(mutex_);
        *out = {};
        if (!gpu_.context().features().fragmentStoresAndAtomics) {
            *error = QObject::tr("The GPU cannot make deep pictures.");
            return false;
        }
        pool_.recycle();
        dropFiles();
        std::vector<DeepSamples> sources(job.sources.size());
        for (std::size_t node = 0; node < sources.size(); ++node) {
            if (job.sources[node].scene && !renderSamples(*job.sources[node].scene, job.carriesNumbers(), &sources[node], error)) {
                return false;
            }
        }
        Slot* slot = acquireSlot(error);
        std::array<GpuImage, SceneLayerCount> images;
        DeepSamples deep;
        bool done = slot && begin(*slot, error) && textures_.prepareBlanks(slot->command, slot->frame, error);
        if (done) {
            timer_.begin(slot->command, indexOf(*slot));
            DeepCompositor::barrier(slot->command); // buffers of earlier submissions
            for (std::size_t node = 0; done && node < sources.size(); ++node) {
                done = !job.sources[node].file || samplesOf(*slot, job.sources[node].file, job.carriesNumbers(), &sources[node], error);
            }
            std::vector<DeepCompositor::Picture> pictures;
            for (const std::shared_ptr<const DeviceImage>& image : job.pictures) {
                if (!image || !DeviceImageVulkan::usableOn(*image, device_)) {
                    pictures.emplace_back();
                    continue;
                }
                slot->pictures.push_back(image);
                pictures.push_back({DeviceImageVulkan::view(*image), image->size().width(), image->size().height()});
            }
            done = done && deep_.compose(recordingOf(*slot), job.recipe, std::move(sources), pictures, job.conversions, &deep, error);
        }
        if (done && !deep) {
            *error = QObject::tr("The deep picture has no source.");
            done = false;
        }
        constexpr unsigned Offered = ~sceneLayerBit(SceneLayer::NormalView); // there may be more than one camera
        for (std::size_t layer = 0; done && layer < images.size(); ++layer) {
            done = (job.layers & Offered & (1U << layer)) == 0 || pool_.acquire(ScenePipelines::DataFormat, deep.width, deep.height, &images[layer], error);
        }
        done = done && deep_.flatten(recordingOf(*slot), deep, images, error) &&
               (!job.samples || recordSamples(*slot, deep, job.numbers, error)) && submit(*slot, Probe::GpuSceneRender, error);
        if (!done) {
            abandon(slot);
            files_.clear(); // what was just recorded never arrives
            for (GpuImage& image : images) {
                pool_.give(image, frame_);
            }
            return false;
        }
        statistics_.deepSamples = deep.most;
        ++statistics_.deepRenders;
        const int width = deep.width;
        const int height = deep.height;
        const std::uint64_t most = deep.numbers && job.numbers ? deep.most : 0;
        deep = {};
        finishFrame();
        for (std::size_t layer = 0; layer < images.size(); ++layer) {
            out->layers[layer] = images[layer] ? std::make_shared<Result>(shared_from_this(), images[layer]) : nullptr;
        }
        return !job.samples || readSamples(*slot, width, height, most, &out->samples, error);
    }

    std::shared_ptr<const SimulationMatter> matter(const SceneRenderJob& job, QString* error) {
        const std::lock_guard<std::mutex> lock(mutex_);
        pool_.recycle();
        dropMatter();
        std::vector<const SceneFrameData*> moments;
        for (std::size_t i = 0; job.moments && i < job.moments->size(); ++i) {
            moments.push_back(&(*job.moments)[i]);
        }
        if (moments.empty()) {
            moments.push_back(&job.frame);
        }
        // Goes back to the next render, whoever lets go of it and when.
        const std::shared_ptr<SimulationMatter> made(new SimulationMatter, [owner = shared_from_this()](SimulationMatter* matter) {
            const std::unique_ptr<SimulationMatter> old(matter);
            const std::lock_guard<std::mutex> alone(owner->matterMutex_);
            owner->oldMatter_.push_back(std::move(*old));
        });
        // One after the other: of each only the copy stays, so all of them never lie on the GPU twice.
        bool done = true;
        simulationError_.clear();
        states_.begin();
        simulated_.assign(job.simulations ? job.frame.simulations.size() : 0, nullptr);
        // What does not fit on the GPU is simulated in the RAM, fifty times as slow: room first.
        for (std::size_t i = 0; done && i < simulated_.size(); ++i) {
            if (gpu_.isShort() && !makeWay(error)) {
                done = false;
                break;
            }
            simulated_[i] = shownState(job, i);
            done = !simulated_[i] || matterOf(moments, i, made.get(), error);
            painter_.release();
            simulated_[i] = nullptr;
            states_.letGo();
        }
        if (done && !simulationError_.isEmpty()) { // shown without it, that is said
            *error = simulationError_;
        }
        finishFrame();
        // Whoever traces has copies: where there is little room, what they were made from goes.
        if (done && gpu_.context().availableDeviceMemory() < gpu_.context().deviceMemory() / 2) {
            simulated_.assign(simulated_.size(), nullptr);
            states_.begin();
            done = makeWay(error);
        }
        return done && !(made->volumes.empty() && made->crowds.empty()) ? made : nullptr;
    }

    bool simulate(const SimulationRecipe& recipe, SimulationSource& source, const std::vector<ScenePicture>& pictures, SimulationFrame* out,
                  QString* error) {
        const std::lock_guard<std::mutex> lock(mutex_);
        states_.begin();
        for (int tries = 0;; ++tries) {
            const SimulationState* state = stateOf(recipe, source, &pictures, false, error);
            Slot* slot = state ? acquireSlot(error) : nullptr;
            if (!slot || !begin(*slot, error) || !reader_.record(stepsOf(*slot), *state, error) || !submit(*slot, std::nullopt, error) || !wait(*slot, error)) {
                abandon(slot);
                return false;
            }
            states_.settle(slot->frame); // and with it all before
            if (!states_.isShort(*state)) {
                break;
            }
            if (tries == MostTries) {
                *error = QObject::tr("The liquid grows faster than the GPU can make room for it.");
                return false;
            }
        }
        reader_.read(out);
        states_.trim(frame_, gpu_.context().availableDeviceMemory());
        return true;
    }
    std::shared_ptr<const DeviceImage> texture(const ScenePicture& picture, QString* error) {
        const std::lock_guard<std::mutex> lock(mutex_);
        std::shared_ptr<const DeviceImage> made;
        Slot* slot = acquireSlot(error);
        if (!slot || !begin(*slot, error) || !textures_.finished(slot->command, slot->descriptors, slot->frame, picture, &made, error) ||
            !submit(*slot, std::nullopt, error) || !wait(*slot, error)) {
            abandon(slot);
            return nullptr;
        }
        return made;
    }
    // What `record` puts into the last slot, and all before it, is done; meanwhile others
    // may render. meshMutex_ and `lock` are held.
    template <typename Record>
    bool passed(std::unique_lock<std::mutex>& lock, const Record& record, QString* error) {
        Slot& slot = *slots_.back();
        const bool begun = take(slot, error) && begin(slot, error) && record() && submit(slot, std::nullopt, error);
        if (!begun) {
            abandon(&slot);
        }
        states_.trim(frame_, gpu_.context().availableDeviceMemory());
        lock.unlock();
        const bool done = begun && SceneGpu::check(gpu_.context().wait(slot.fence), "vkWaitForFences", error);
        lock.lock();
        if (slot.pending) {
            settle(slot);
        }
        if (done) {
            finished_ = std::max(finished_, slot.frame);
            states_.settle(finished_);
        }
        return done;
    }
    bool meet(const SimulationRecipe& recipe, SimulationSource& source, const std::vector<ScenePicture>& pictures, const std::function<bool()>& goesOn, QString* error) {
        const std::lock_guard<std::mutex> alone(meshMutex_);
        const std::int32_t wanted = std::min(recipe.step, recipe.last);
        for (int tries = 0; tries < MostTries && goesOn();) {
            std::unique_lock<std::mutex> lock(mutex_);
            states_.begin();
            SimulationRecipe part = recipe;
            part.step = states_.reach(recipe, source, 1);
            if (!stateOf(part, source, &pictures, false, error) || !passed(lock, [] { return true; }, error)) {
                return false;
            }
            if (states_.isShort(recipe)) {
                ++tries;
                continue;
            }
            Slot* recording = nullptr;
            const SimulationStates::Submit submitSteps = [&](const auto& record, bool waits, QString* why) { return submitted(record, waits, &recording, why); };
            const bool met = states_.meet(part, source, submitSteps, error);
            if (!error->isEmpty()) {
                return false;
            }
            if (met && part.step == wanted) {
                return true;
            }
            tries += met ? 0 : 1; // the next round begins again
        }
        return false;
    }
    SimulationMeshesHandle meshes(const SimulationRecipe& recipe, SimulationSource& source, const std::vector<ScenePicture>& pictures, std::uint64_t content,
                                  const std::function<bool()>& goesOn, QString* error) {
        const std::lock_guard<std::mutex> alone(meshMutex_);
        const auto valuesOf = [&](std::int32_t row) { return row < 0 ? nullptr : &recipe.now->rows[static_cast<std::size_t>(row)].values; };
        const std::vector<float>* solver = valuesOf(recipe.now->liquid.solver);
        const std::vector<float>* ocean = valuesOf(recipe.now->liquid.ocean);
        const std::int32_t wanted = std::min(recipe.step, recipe.last);
        const auto made = std::make_shared<SimulationMeshes>();
        made->step = wanted;
        made->content = content;
        Slot& slot = *slots_.back();
        for (int tries = 0; tries < MostTries && goesOn();) {
            std::unique_lock<std::mutex> lock(mutex_);
            states_.begin();
            SimulationRecipe part = recipe;
            part.step = states_.reach(recipe, source, StepsAtOnce);
            const SimulationState* state = nullptr;
            if (!solver && recipe.now->deformer.solver < 0) { // the sea alone is there at any time
                part.step = wanted;
            } else if (state = stateOf(part, source, &pictures, true, error); !state) {
                return error->isEmpty() ? made : nullptr;
            }
            const bool arrived = part.step == wanted;
            const bool flows = recipe.now->liquid.isSeen() && (ocean || !state->liquid.isEmpty());
            const DeformableModelHandle model = state ? state->deformer.model : nullptr;
            const std::int32_t coarser = state ? state->coarser : 1;
            const double seconds = 1.0 / std::max(recipe.framesPerSecond, 1.0);
            const auto record = [&] {
                if (flows && !mesher_.record(stepsOf(slot), {state && !state->liquid.isEmpty() ? &state->liquid : nullptr, solver, *valuesOf(recipe.now->liquid.surface), recipe.mayCoarsen, ocean, wanted * seconds}, error)) {
                    return false;
                }
                return !model || copyDeformer(slot, state->deformer, error);
            };
            meshing_ = true; // what is read stays
            if (!passed(lock, [&] { return !arrived || record(); }, error)) {
                meshing_ = false;
                return nullptr;
            }
            const bool isShort = state && states_.isShort(recipe);
            lock.unlock();
            const bool whole = arrived && !isShort && (!flows || mesher_.hadRoom());
            if (whole) {
                made->liquid = flows ? mesher_.read(content, seconds) : MovingMesh();
                made->deformables = model ? skinned(*model, static_cast<const float*>(bent_.mapped), seconds, content) : std::vector<DeformedMesh>();
            }
            lock.lock();
            meshing_ = false;
            if (whole) {
                if (coarser > 1) {
                    *error = QObject::tr("The GPU has too little free memory for this liquid: it is shown %1 times coarser.").arg(coarser);
                }
                return made;
            }
            tries += arrived || isShort ? 1 : 0;
        }
        if (goesOn()) {
            *error = QObject::tr("The liquid grows faster than the GPU can make room for it.");
        }
        return nullptr;
    }
    // Into bent_, which is read once the slot is done.
    bool copyDeformer(Slot& slot, const DeformerState& state, QString* error) {
        const VkDeviceSize bytes = state.model->stateFloats() * sizeof(float);
        if (bent_.size < bytes) {
            gpu_.retire(bent_, frame_);
            if (!gpu_.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &bent_, error)) {
                return false;
            }
        }
        const VkBufferCopy all{0, 0, bytes};
        vkCmdCopyBuffer(slot.command, state.state.buffer, bent_.buffer, 1, &all);
        VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(slot.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
        return true;
    }
    void setParticleBudget(const ParticlePager::Budget& budget) {
        const std::lock_guard<std::mutex> lock(mutex_);
        states_.clear(frame_);
        solver_.pager().setBudget(budget);
    }
    QString simulationError() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return simulationError_;
    }

    bool beginPreview(const SceneRenderJob& job, QString* error) {
        const ScopedProbe probe(Probe::PreviewRecord);
        const std::lock_guard<std::mutex> lock(mutex_);
        previewSlot_ = nullptr;
        if (!isValid(job, error)) {
            return false;
        }
        pool_.recycle();
        simulateAll(job);
        Slot* slot = acquireSlot(error);
        SceneRenderJob preview = job;
        preview.precision = Render3DOptions::Precision::Half;
        preview.layers = sceneLayerBit(SceneLayer::Picture);
        std::array<GpuImage, SceneLayerCount> images;
        const GpuImage& picture = images[static_cast<std::size_t>(SceneLayer::Picture)];
        bool done = slot && acquireOutputs(preview, preview.layers, &images, error) && begin(*slot, error) &&
                    recordFrame(*slot, preview, images, nullptr, error) && recordReadback(*slot, picture, error) &&
                    submit(*slot, Probe::GpuPreview, error);
        if (!done) {
            abandon(slot);
        }
        pool_.give(picture, frame_); // nobody else reads it
        if (done) {
            finishFrame();
            previewSlot_ = slot;
        }
        return done;
    }

    bool finishPreview(QImage* out, QString* error) {
        const ScopedProbe probe(Probe::PreviewConvert);
        const std::lock_guard<std::mutex> lock(mutex_);
        Slot* slot = previewSlot_;
        previewSlot_ = nullptr;
        if (!slot) {
            *error = QObject::tr("No 3D preview was begun.");
            return false;
        }
        if (!wait(*slot, error)) {
            return false;
        }
        previewWhole_ = slot->bands == 0 || hadRoom(*slot);
        ++statistics_.previews;
        if (out->size() != QSize(slot->width, slot->height) || out->format() != QImage::Format_RGB32) {
            *out = QImage(slot->width, slot->height, QImage::Format_RGB32);
            if (out->isNull()) {
                *error = QObject::tr("Out of memory for the 3D preview.");
                return false;
            }
        }
        const std::array<std::uint8_t, 65536>& bytes = halfToDisplayByte();
        const auto* source = static_cast<const std::uint16_t*>(slot->readback.mapped);
        for (int y = 0; y < slot->height; ++y) {
            auto* row = reinterpret_cast<QRgb*>(out->scanLine(y));
            for (int x = 0; x < slot->width; ++x, source += 4) {
                row[x] = qRgb(bytes[source[0]], bytes[source[1]], bytes[source[2]]);
            }
        }
        return true;
    }

    void setFragmentBudget(std::uint64_t bytes) {
        const std::lock_guard<std::mutex> lock(mutex_);
        fragmentBudget_ = bytes;
    }

    bool previewIsWhole() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return previewWhole_;
    }

private:
    // A picture that was handed out; goes back to the pool with its last reader.
    class Result final : public DeviceImage {
    public:
        Result(std::shared_ptr<Impl> owner, const GpuImage& image) : owner_(std::move(owner)), image_(image) {}
        ~Result() override { owner_->pool_.retire(image_); }
        Result(const Result&) = delete;
        Result& operator=(const Result&) = delete;

        std::uint64_t imageHandle() const noexcept override { return DeviceImageVulkan::toValue(image_.image); }
        std::uint64_t viewHandle() const noexcept override { return DeviceImageVulkan::toValue(image_.view); }
        std::uint64_t deviceHandle() const noexcept override { return DeviceImageVulkan::deviceValue(owner_->device_); }
        QSize size() const noexcept override { return {image_.width, image_.height}; }
        int bitsPerChannel() const noexcept override { return image_.format == VK_FORMAT_R16G16B16A16_SFLOAT ? 16 : 32; }
        std::uint64_t byteSize() const noexcept override { return image_.bytes; }
        QImage readback(QString* error) const override {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (pixels_.isNull()) {
                QString failure;
                if (!owner_->readImage(image_, &pixels_, &failure) && error) {
                    *error = failure;
                }
            }
            return pixels_;
        }

    private:
        std::shared_ptr<Impl> owner_;
        GpuImage image_;
        mutable std::mutex mutex_;
        mutable QImage pixels_;
    };

    bool readImage(const GpuImage& image, QImage* out, QString* error) {
        const std::lock_guard<std::mutex> lock(mutex_);
        Slot* slot = acquireSlot(error);
        if (!slot || !begin(*slot, error) || !recordReadback(*slot, image, error) ||
            !submit(*slot, std::nullopt, error) || !wait(*slot, error)) {
            abandon(slot);
            return false;
        }
        ++statistics_.readbacks;
        QImage result(slot->width, slot->height, QImage::Format_RGBA32FPx4);
        if (result.isNull()) {
            *error = QObject::tr("Out of memory for the 3D render.");
            return false;
        }
        const std::size_t row = static_cast<std::size_t>(slot->width) * 4;
        for (int y = 0; y < slot->height; ++y) {
            auto* to = reinterpret_cast<float*>(result.scanLine(y));
            const std::size_t first = row * static_cast<std::size_t>(y);
            if (slot->half) {
                std::transform(static_cast<const std::uint16_t*>(slot->readback.mapped) + first,
                               static_cast<const std::uint16_t*>(slot->readback.mapped) + first + row, to, halfToFloat);
            } else {
                std::memcpy(to, static_cast<const float*>(slot->readback.mapped) + first, row * sizeof(float));
            }
        }
        *out = std::move(result);
        return true;
    }

    static bool isValid(const SceneRenderJob& job, QString* error) {
        const SceneFrameData& frame = job.frame;
        if (frame.width <= 0 || frame.height <= 0 || frame.width > 16384 || frame.height > 16384) {
            *error = QObject::tr("Invalid 3D render size.");
            return false;
        }
        return true;
    }

    // --- submissions ----------------------------------------------------

    // The next slot of the ring, done with its last submission.
    Slot* acquireSlot(QString* error) {
        Slot* slot = slots_[nextSlot_].get();
        nextSlot_ = (nextSlot_ + 1) % SlotCount;
        if (slot == previewSlot_) {
            previewSlot_ = nullptr; // a newer one took its place
        }
        return take(*slot, error) ? slot : nullptr;
    }
    bool take(Slot& slot, QString* error) {
        if (!wait(slot, error)) {
            return false;
        }
        slot.frame = ++frame_;
        slot.bands = 0;
        slot.descriptors.reset();
        std::uint64_t underway = frame_;
        for (const std::unique_ptr<Slot>& other : slots_) {
            if (other->pending && gpu_.context().status(other->fence) == VK_SUCCESS) {
                settle(*other);
            }
            if (other->pending) {
                underway = std::min(underway, other->frame);
            }
        }
        gpu_.collect(underway - 1);
        finished_ = underway - 1;
        states_.settle(finished_);
        return true;
    }

    // The fence of `slot` was seen.
    void settle(Slot& slot) {
        slot.pending = false;
        slot.pictures.clear();
        if (slot.timed) {
            double took = 0.0;
            timer_.collect(indexOf(slot), slot.probe, &took);
            gpuMs_ += took;
            slot.timed = false;
        }
    }
    bool wait(Slot& slot, QString* error) {
        if (!slot.pending) {
            return true;
        }
        const bool ok = SceneGpu::check(gpu_.context().wait(slot.fence), "vkWaitForFences",
                                        error);
        settle(slot);
        return ok;
    }
    std::uint32_t indexOf(const Slot& slot) const {
        return static_cast<std::uint32_t>(
            std::find_if(slots_.begin(), slots_.end(), [&](const auto& s) { return s.get() == &slot; }) - slots_.begin());
    }

    bool begin(Slot& slot, QString* error) {
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkResetCommandBuffer(slot.command, 0);
        return SceneGpu::check(vkBeginCommandBuffer(slot.command, &info), "vkBeginCommandBuffer", error);
    }

    bool submit(Slot& slot, std::optional<Probe> probe, QString* error) {
        if (probe) {
            timer_.end(slot.command, indexOf(slot));
            slot.probe = *probe;
        }
        if (!SceneGpu::check(vkEndCommandBuffer(slot.command), "vkEndCommandBuffer", error)) {
            return false;
        }
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &slot.command;
        vkResetFences(device_, 1, &slot.fence);
        if (!SceneGpu::check(gpu_.context().submit(queue_, info, slot.fence, "3D scene"), "vkQueueSubmit", error)) {
            return false;
        }
        slot.pending = true;
        slot.timed = probe && timer_.active();
        return true;
    }

    // Nothing of this frame reaches the GPU: forget what it was to fill. (The
    // command buffer is reset before its next use.)
    void abandon(Slot* slot) {
        if (!slot || slot->pending) {
            return;
        }
        slot->pictures.clear();
        drawn_ = {};
        states_.recover(slot->frame);
        solver_.dropScratch(UINT64_MAX); // some of it may never have been cleared
        simulated_.assign(simulated_.size(), nullptr);
        meshes_.discard(slot->frame);
        textures_.discard(slot->frame);
        for (ShadowMaps* maps : {&lamps_, &dome_}) {
            maps->content = 0;
            if (maps->made == slot->frame) {
                release(*maps);
            }
        }
        release(seen_); // may never have got its layout
    }

    void finishFrame() {
        meshes_.trim(frame_);
        textures_.trim(frame_);
        drawn_ = {}; // lets go of the order of its particles
        painter_.release();
        if (lists_.framebuffer && lists_.frame + KeptScratch < frame_) {
            release(lists_);
        }
        states_.trim(frame_, gpu_.context().availableDeviceMemory());
        solver_.dropScratch(frame_ > KeptScratch ? frame_ - KeptScratch : 0);
        if (!meshing_) {
            mesher_.dropScratch(frame_ > KeptScratch ? frame_ - KeptScratch : 0);
        }
        painter_.trim(frame_ > KeptScratch ? frame_ - KeptScratch : 0);
        deepBuffers_.trim(frame_);
    }

    // `image` (GENERAL) into the slot's readback buffer.
    bool recordReadback(Slot& slot, const GpuImage& image, QString* error) {
        slot.width = image.width;
        slot.height = image.height;
        slot.half = image.format == VK_FORMAT_R16G16B16A16_SFLOAT;
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(image.width) * static_cast<VkDeviceSize>(image.height) *
                                   (slot.half ? 8 : 16);
        // Cached memory: the CPU reads every byte.
        if (!ensureHost(slot.readback, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, error, VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) {
            return false;
        }
        VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        written.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        written.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(slot.command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                             1, &written, 0, nullptr, 0, nullptr);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {static_cast<std::uint32_t>(image.width), static_cast<std::uint32_t>(image.height), 1};
        vkCmdCopyImageToBuffer(slot.command, image.image, VK_IMAGE_LAYOUT_GENERAL, slot.readback.buffer, 1, &copy);
        VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(slot.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0,
                             nullptr, 0, nullptr);
        return true;
    }

    // A buffer of the slot (idle) for at least `size` bytes.
    bool ensureHost(GpuBuffer& buffer, VkDeviceSize size, VkBufferUsageFlags usage, QString* error,
                    VkMemoryPropertyFlags preferred = 0) {
        if (buffer.buffer && buffer.size >= size) {
            return true;
        }
        gpu_.destroy(buffer);
        return gpu_.createBuffer(size, usage, SceneGpu::HostMemory, &buffer, error, preferred);
    }

    // --- a frame ----------------------------------------------------------

    static SceneRenderJob withFrame(const SceneRenderJob& job, const SceneFrameData& frame, unsigned layers) {
        return {frame, job.precision, job.background, job.overlays, layers, job.pictures, job.simulations, nullptr, {}};
    }

    // A moment of motion blur: one of `count` whose mean the picture becomes.
    struct Moment {
        const GpuImage& sum;
        std::size_t index = 0;
        std::size_t count = 1;
    };

    // One submission, made again until the see-through surfaces have found room (a moment
    // that did not is in the sum already: `repeated` says so instead).
    bool renderOnce(const SceneRenderJob& job, const std::array<GpuImage, SceneLayerCount>& images, const Moment* moment, QString* error,
                    bool* repeated = nullptr) {
        for (int tries = 0; tries < MostTries; ++tries) {
            Slot* slot = acquireSlot(error);
            if (!slot || !begin(*slot, error) || !recordFrame(*slot, job, images, moment, error) || !submit(*slot, Probe::GpuSceneRender, error)) {
                abandon(slot);
                return false;
            }
            if (slot->bands == 0) { // there was room for any case
                return true;
            }
            if (!wait(*slot, error)) {
                return false;
            }
            if (hadRoom(*slot)) {
                return true;
            }
            ++statistics_.repeats;
            if (repeated) {
                *repeated = true;
                return true;
            }
        }
        *error = QObject::tr("The see-through surfaces of the scene do not fit into the memory of the GPU.");
        return false;
    }

    // A sea has another mesh at every moment: those that were drawn make room for the next.
    bool freeBetweenMoments(QString* error) {
        meshes_.trim(frame_);
        if (gpu_.isShort()) {
            for (const std::unique_ptr<Slot>& slot : slots_) {
                if (!wait(*slot, error)) {
                    return false;
                }
            }
        }
        reclaim();
        return true;
    }
    // The mean of the moments of `job`, in 32 bit until the end.
    bool renderMoments(const SceneRenderJob& job, const GpuImage& picture, QString* error) {
        GpuImage sum;
        if (!pool_.acquire(fullFormat_, picture.width, picture.height, &sum, error)) {
            return false;
        }
        const std::vector<SceneFrameData>& moments = *job.moments;
        bool done = true;
        std::size_t index = 0;
        for (int tries = 0; done && index < moments.size();) {
            bool repeated = false;
            const Moment moment{sum, index, moments.size()};
            done = renderOnce(withFrame(job, moments[index], sceneLayerBit(SceneLayer::Picture)), {}, &moment, error, &repeated);
            index = repeated ? 0 : index + 1;
            done = done && freeBetweenMoments(error);
            if (repeated && ++tries == MostTries) {
                *error = QObject::tr("The see-through surfaces of the scene do not fit into the memory of the GPU.");
                done = false;
            }
        }
        Slot* slot = done ? acquireSlot(error) : nullptr;
        done = slot && begin(*slot, error);
        if (done) {
            DeepCompositor::barrier(slot->command);
            done = drawScreen(*slot, SceneProgram::Straight, 0, {}, {sum}, picture, error) && submit(*slot, std::nullopt, error);
        }
        abandon(slot);
        pool_.give(sum, frame_);
        return done;
    }

    // `images`: the picture is replaced by one with the motion of its surfaces.
    bool smear(const SceneRenderJob& job, std::array<GpuImage, SceneLayerCount>* images, QString* error) {
        GpuImage& picture = (*images)[static_cast<std::size_t>(SceneLayer::Picture)];
        const GpuImage& motion = (*images)[static_cast<std::size_t>(SceneLayer::Velocity)];
        const GpuImage& distance = (*images)[static_cast<std::size_t>(SceneLayer::Depth)];
        SmearPush push;
        push.opens = job.shutter.opens;
        push.closes = job.shutter.closes;
        push.tile = std::max(picture.height / 20, 24); // as far as it reaches
        push.steps = std::clamp(push.tile / 2, 16, 64);
        const int across = (picture.width + push.tile - 1) / push.tile;
        const int down = (picture.height + push.tile - 1) / push.tile;
        GpuImage tiles;
        GpuImage around;
        GpuImage out;
        Slot* slot = nullptr;
        bool done = pool_.acquire(ScenePipelines::DataFormat, across, down, &tiles, error) && pool_.acquire(ScenePipelines::DataFormat, across, down, &around, error) &&
                    pool_.acquire(picture.format, picture.width, picture.height, &out, error);
        slot = done ? acquireSlot(error) : nullptr;
        done = slot && begin(*slot, error);
        if (done) {
            const bool inverse = job.frame.camera.counts[3] != 0;
            DeepCompositor::barrier(slot->command);
            done = drawScreen(*slot, SceneProgram::SmearTiles, 0, push, {motion}, tiles, error);
            DeepCompositor::barrier(slot->command);
            done = done && drawScreen(*slot, SceneProgram::SmearAround, 0, push, {tiles}, around, error);
            DeepCompositor::barrier(slot->command);
            done = done && drawScreen(*slot, SceneProgram::Smear, inverse ? ResolveDiscs : 0, push, {picture, motion, distance, around}, out, error) &&
                   submit(*slot, std::nullopt, error);
        }
        abandon(slot);
        if (done) {
            std::swap(picture, out);
        }
        for (const GpuImage& image : {tiles, around, out}) {
            if (image) {
                pool_.give(image, frame_);
            }
        }
        return done;
    }

    // A pass over the whole of `output` that reads `inputs` (GENERAL).
    bool drawScreen(Slot& slot, SceneProgram program, std::uint8_t parts, const SmearPush& values, const std::vector<GpuImage>& inputs, const GpuImage& output,
                    QString* error) {
        const ScenePassKey key{ScenePass::Resolve, output.format, VK_SAMPLE_COUNT_1_BIT, 0};
        const VkPipeline pipeline = pipelines_.pipeline({program, key, CullingMode::DoubleSided, false, parts}, error);
        const VkRenderPass renderPass = pipelines_.renderPass(key, error);
        std::vector<SceneDescriptors::Picture> pictures;
        for (const GpuImage& input : inputs) {
            pictures.push_back({input.view, pipelines_.nearest(), VK_IMAGE_LAYOUT_GENERAL});
        }
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        if (!pipeline || !renderPass || !slot.descriptors.pictures(pipelines_.screenSet(), pictures, &set, error) ||
            !gpu_.createFramebuffer(renderPass, {output.view}, output.width, output.height, &framebuffer, error)) {
            return false;
        }
        const VkPipelineLayout layout = pipelines_.screenLayout();
        beginPass(slot.command, {renderPass, framebuffer, output.width, output.height}, {});
        gpu_.retire(framebuffer, slot.frame);
        vkCmdBindPipeline(slot.command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdBindDescriptorSets(slot.command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(slot.command, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof values, &values);
        vkCmdDraw(slot.command, 3, 1, 0, 0);
        vkCmdEndRenderPass(slot.command);
        return true;
    }

    bool acquireOutputs(const SceneRenderJob& job, unsigned layers, std::array<GpuImage, SceneLayerCount>* images, QString* error) {
        for (int layer = 0; layer < SceneLayerCount; ++layer) {
            const auto which = static_cast<SceneLayer>(layer);
            if ((layers & sceneLayerBit(which)) != 0 &&
                !pool_.acquire(which == SceneLayer::Picture ? formatOf(job) : ScenePipelines::DataFormat, job.frame.width,
                               job.frame.height, &(*images)[static_cast<std::size_t>(layer)], error)) {
                return false;
            }
        }
        return true;
    }
    VkFormat formatOf(const SceneRenderJob& job) const {
        return job.precision == Render3DOptions::Precision::Float ? fullFormat_ : VK_FORMAT_R16G16B16A16_SFLOAT;
    }

    bool recordFrame(Slot& slot, const SceneRenderJob& job, const std::array<GpuImage, SceneLayerCount>& images,
                     const Moment* moment, QString* error) {
        const SceneFrameData& frame = job.frame;
        timer_.begin(slot.command, indexOf(slot));
        std::vector<Bound> bound;
        VkDescriptorSet blocks = VK_NULL_HANDLE;
        const GpuImage& picture = moment ? moment->sum : images[static_cast<std::size_t>(SceneLayer::Picture)];
        const bool sorted = (job.layers & sceneLayerBit(SceneLayer::Picture)) != 0;
        const bool reflects = sorted && frame.camera.display[3] != 0;
        if (!bindDraws(slot, job, &bound, error) || !ensureShadows(slot, frame, error) || (reflects && !ensureSeen(slot, frame, error)) ||
            !painter_.prepare(stepsOf(slot), frame, simulated_, VK_NULL_HANDLE, sorted, &drawn_, error) || !writeBlocks(slot, job, &blocks, error)) {
            return false;
        }
        vkCmdBindDescriptorSets(slot.command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines_.meshLayout(), 0, 1, &blocks, 0,
                                nullptr);
        // Of a holdout only grains are lit: what moves while the shutter is open casts them one shadow.
        const bool once = frame.isHoldout() && moment && moment->index > 0;
        if (!recordShadows(slot, job, bound, blocks, once, error) || !painter_.look(stepsOf(slot), blocks, error)) {
            return false;
        }
        return (!sorted || recordPicture(slot, job, bound, blocks, picture, moment, error)) &&
               (dataLayers(job) == 0 || recordData(slot, job, bound, blocks, images, error));
    }

    // Meshes and textures of every draw.
    bool bindDraws(Slot& slot, const SceneRenderJob& job, std::vector<Bound>* bound, QString* error) {
        const std::vector<SceneDraw>& surfaces = job.frame.surfaces;
        std::vector<const MeshData*> wanted;
        wanted.reserve(surfaces.size() * 2);
        for (const SceneDraw& draw : surfaces) {
            wanted.push_back(draw.mesh.get());
            wanted.push_back(draw.nextMesh.get());
        }
        std::vector<const GpuMesh*> meshes;
        if (!meshes_.prepare(slot.command, slot.frame, wanted, &meshes, error) ||
            !textures_.prepareBlanks(slot.command, slot.frame, error)) {
            return false;
        }
        using Materials = std::array<std::int32_t, ScenePictureSlots + 1>;
        std::map<Materials, VkDescriptorSet> sets;
        bound->resize(surfaces.size());
        for (std::size_t i = 0; i < surfaces.size(); ++i) {
            (*bound)[i].mesh = meshes[i * 2];
            (*bound)[i].next = meshes[i * 2 + 1] ? meshes[i * 2 + 1] : meshes[i * 2];
            const SceneDraw& draw = surfaces[i];
            Materials key{};
            std::copy(draw.pictures.begin(), draw.pictures.end(), key.begin());
            key.back() = draw.clampsPictures ? 1 : 0;
            auto [entry, isNew] = sets.emplace(key, VK_NULL_HANDLE);
            if (isNew) {
                std::vector<SceneDescriptors::Picture> pictures(ScenePictureSlots);
                for (std::size_t slotIndex = 0; slotIndex < pictures.size(); ++slotIndex) {
                    const bool precise = slotIndex == DepthMapPicture;
                    pictures[slotIndex].sampler = precise ? pipelines_.smooth()
                                                  : draw.clampsPictures ? pipelines_.clamped() : pipelines_.tiled();
                    if (!viewOf(slot, job, draw.pictures[slotIndex], precise, &pictures[slotIndex].view, error)) {
                        return false;
                    }
                }
                if (!slot.descriptors.pictures(pipelines_.materialSet(), pictures, &entry->second, error)) {
                    return false;
                }
            }
            (*bound)[i].material = entry->second;
        }
        return viewOf(slot, job, job.frame.environmentPicture, false, &environmentView_, error);
    }

    // The texture of a picture row: white without one, transparent if the row's
    // picture is missing.
    bool viewOf(Slot& slot, const SceneRenderJob& job, std::int32_t row, bool precise, VkImageView* view, QString* error) {
        if (row < 0) {
            *view = textures_.white();
            return true;
        }
        if (!job.pictures || static_cast<std::size_t>(row) >= job.pictures->size()) {
            *view = textures_.transparent();
            return true;
        }
        const ScenePicture& picture = (*job.pictures)[static_cast<std::size_t>(row)];
        if (picture.image && !DeviceImageVulkan::usableOn(*picture.image, device_)) {
            *error = QObject::tr("A picture of the 3D scene lies on another GPU.");
            return false;
        }
        if (picture.image) {
            slot.pictures.push_back(picture.image);
        }
        return textures_.prepare(slot.command, slot.descriptors, slot.frame, picture, precise, view, error);
    }

    // The blocks of the frame into the slot's buffer, and set 0.
    bool writeBlocks(Slot& slot, const SceneRenderJob& job, VkDescriptorSet* set, QString* error) {
        const SceneFrameData& frame = job.frame;
        struct Block {
            const void* data;
            VkDeviceSize bytes;
            VkDeviceSize least; // an empty table still needs a buffer
        };
        const std::vector<unsigned char>& volumes = painter_.volumes().table;
        const std::vector<std::uint32_t>& lists = painter_.volumes().lists;
        const std::array<Block, FrameBuffers> blocks{
            {{&frame.camera, sizeof(CameraBlock), sizeof(CameraBlock)},
             {frame.draws.data(), frame.draws.size() * sizeof(DrawRecord), sizeof(DrawRecord)},
             {frame.lights.data(), frame.lights.size() * sizeof(LightRecord), sizeof(LightRecord)},
             // The dome lights behind them come from the GPU.
             {frame.shadows.data(), frame.shadows.size() * sizeof(ShadowRecord), (frame.shadows.size() + DomeLights) * sizeof(ShadowRecord)},
             {frame.projectors.data(), frame.projectors.size() * sizeof(ProjectorRecord), sizeof(ProjectorRecord)},
             {volumes.data(), volumes.size(), volumes.size()},
             {lists.data(), lists.size() * sizeof(std::uint32_t), sizeof(std::uint32_t)}}};
        const VkPhysicalDeviceLimits& limits = gpu_.context().limits();
        const VkDeviceSize alignment =
            std::max({limits.minUniformBufferOffsetAlignment, limits.minStorageBufferOffsetAlignment, VkDeviceSize(16)});
        std::array<VkDescriptorBufferInfo, FrameBuffers> ranges{};
        VkDeviceSize total = 0;
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            ranges[i].offset = total;
            ranges[i].range = std::max(blocks[i].bytes, blocks[i].least);
            total = (total + ranges[i].range + alignment - 1) / alignment * alignment;
        }
        if (total > slot.blocks.size &&
            !ensureHost(slot.blocks, total * 2, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        error)) {
            return false;
        }
        const std::vector<VkDescriptorImageInfo>& lights = painter_.volumes().lights;
        if (!slot.descriptors.allocate(pipelines_.frameSet(), set, error, std::max(static_cast<std::uint32_t>(lights.size()), 1U))) {
            return false;
        }
        constexpr VkImageLayout Read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        const bool reflects = frame.camera.display[3] != 0 && seen_.color;
        const VkImageView dome = (dome_.image ? dome_ : lamps_).image.view;
        const VkDescriptorImageInfo images[7] = {
            {pipelines_.compare(), lamps_.image.view, Read}, {pipelines_.nearest(), lamps_.image.view, Read},
            {pipelines_.environment(), environmentView_, Read}, {pipelines_.compare(), dome, Read}, {pipelines_.nearest(), dome, Read},
            {pipelines_.clamped(), reflects ? seen_.color.view : textures_.transparent(), reflects ? VK_IMAGE_LAYOUT_GENERAL : Read},
            {pipelines_.nearest(), reflects ? seen_.nearest.view : textures_.transparent(), reflects ? VK_IMAGE_LAYOUT_GENERAL : Read}};
        std::vector<VkWriteDescriptorSet> writes;
        const auto add = [&](std::uint32_t binding, VkDescriptorType type, std::size_t count, const VkDescriptorBufferInfo* buffer,
                             const VkDescriptorImageInfo* picture) {
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = *set;
            write.dstBinding = binding;
            write.descriptorCount = static_cast<std::uint32_t>(count);
            write.descriptorType = type;
            write.pBufferInfo = buffer;
            write.pImageInfo = picture;
            writes.push_back(write);
        };
        // Shaders/Scene3D: buffers, three pictures, two buffers, four pictures, the light in the volumes and its sampler.
        constexpr std::uint32_t FirstPicture = 5;
        constexpr std::uint32_t MorePictures = 10;
        for (std::uint32_t i = 0; i < FrameBuffers; ++i) {
            if (blocks[i].bytes > 0) {
                std::memcpy(static_cast<unsigned char*>(slot.blocks.mapped) + ranges[i].offset, blocks[i].data, blocks[i].bytes);
            }
            ranges[i].buffer = slot.blocks.buffer;
            add(i < FirstPicture ? i : i + 3, i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, &ranges[i], nullptr);
        }
        constexpr std::size_t VolumeBlock = 5;
        for (const SimulationPainter::Volumes::Box& box : painter_.volumes().boxes) {
            VkBufferCopy copy = box.copy;
            copy.dstOffset += ranges[VolumeBlock].offset;
            vkCmdCopyBuffer(slot.command, box.from, slot.blocks.buffer, 1, &copy);
        }
        if (!painter_.volumes().boxes.empty()) {
            SimulationSolver::barrier(slot.command);
        }
        for (std::uint32_t i = 0; i < 7; ++i) {
            add(i < 3 ? FirstPicture + i : MorePictures + i - 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, nullptr, &images[i]);
        }
        const VkDescriptorImageInfo smoothly{pipelines_.smooth(), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        add(MorePictures + 4, VK_DESCRIPTOR_TYPE_SAMPLER, 1, nullptr, &smoothly);
        if (!lights.empty()) {
            add(MorePictures + 5, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, lights.size(), nullptr, lights.data());
        }
        vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
        return true;
    }

    // --- passes -----------------------------------------------------------

    void beginPass(VkCommandBuffer command, const Pass& pass, const std::vector<VkClearValue>& clears) {
        VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        info.renderPass = pass.renderPass;
        info.framebuffer = pass.framebuffer;
        info.renderArea.offset.y = pass.top;
        info.renderArea.extent = {static_cast<std::uint32_t>(pass.width), static_cast<std::uint32_t>(pass.rows > 0 ? pass.rows : pass.height)};
        info.clearValueCount = static_cast<std::uint32_t>(clears.size());
        info.pClearValues = clears.data();
        vkCmdBeginRenderPass(command, &info, VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport viewport{0.0F, 0.0F, static_cast<float>(pass.width), static_cast<float>(pass.height), 0.0F, 1.0F};
        vkCmdSetViewport(command, 0, 1, &viewport);
        vkCmdSetScissor(command, 0, 1, &info.renderArea);
    }
    void push(VkCommandBuffer command, const ScenePush& values) {
        vkCmdPushConstants(command, pipelines_.meshLayout(), VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof values, &values);
    }

    // The draws `programOf` names a program for (else nullopt), in scene order.
    template <typename ProgramOf>
    bool draw(VkCommandBuffer command, const SceneFrameData& frame, const std::vector<Bound>& bound, const ScenePassKey& pass,
              ProgramOf programOf, QString* error) {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorSet material = VK_NULL_HANDLE;
        const GpuMesh* mesh = nullptr;
        const GpuMesh* next = nullptr;
        for (std::size_t i = 0; i < bound.size(); ++i) {
            const SceneDraw& surface = frame.surfaces[i];
            const std::optional<SceneProgram> program = programOf(surface);
            if (!program) {
                continue;
            }
            // Shadows and lines show both sides, whatever the camera sees.
            const bool oneSided = pass.pass != ScenePass::Shadow && *program != SceneProgram::Wire;
            const VkPipeline wanted = pipelines_.pipeline(
                {*program, pass, oneSided ? surface.culling : CullingMode::DoubleSided, bound[i].mesh->hasTangents}, error);
            if (!wanted) {
                return false;
            }
            if (wanted != pipeline) {
                vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, wanted);
                pipeline = wanted;
            }
            if (bound[i].material != material) {
                material = bound[i].material;
                vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines_.meshLayout(), 1, 1, &material, 0,
                                        nullptr);
            }
            if (bound[i].mesh != mesh || bound[i].next != next) {
                mesh = bound[i].mesh;
                next = bound[i].next;
                const VkBuffer own = mesh->buffer.buffer;
                const VkBuffer buffers[5] = {own, own, own, mesh->hasTangents ? own : zeros_.buffer, next->buffer.buffer};
                const VkDeviceSize offsets[5] = {0, mesh->normals, mesh->uvs, mesh->hasTangents ? mesh->tangents : 0, 0};
                vkCmdBindVertexBuffers(command, 0, 5, buffers, offsets);
                vkCmdBindIndexBuffer(command, own, mesh->indices, VK_INDEX_TYPE_UINT32);
            }
            vkCmdDrawIndexed(command, surface.indices > 0 ? surface.indices : mesh->indexCount, 1, surface.firstIndex, 0, static_cast<std::uint32_t>(i));
        }
        return true;
    }

    // --- shadow maps --------------------------------------------------------

    void release(ShadowMaps& maps) {
        for (VkFramebuffer& framebuffer : maps.framebuffers) {
            gpu_.retire(framebuffer, frame_);
        }
        for (VkImageView& view : maps.layers) {
            gpu_.retire(view, frame_);
        }
        gpu_.retire(maps.image, frame_);
        maps = {};
    }

    // The arrays for the frame's maps; one small layer if there are none (the
    // shaders name it), nothing for an environment without shadows.
    bool ensureShadows(Slot& slot, const SceneFrameData& frame, QString* error) {
        int texels = 16;
        for (const ShadowRecord& shadow : frame.shadows) {
            texels = std::clamp(static_cast<int>(shadow.shape[0]), texels, MostShadowTexels);
        }
        const std::size_t layers = std::max<std::size_t>(frame.shadows.size(), 1);
        const bool fits = lamps_.image && lamps_.image.width >= texels && lamps_.layers.size() >= layers;
        // Far too large for what the scene has now: give the memory back.
        const bool wasteful = lamps_.image && !frame.shadows.empty() &&
                              static_cast<double>(lamps_.image.width) * lamps_.image.width * static_cast<double>(lamps_.layers.size()) >
                                  4.0 * texels * texels * static_cast<double>(layers);
        return ((fits && !wasteful) || makeMaps(slot, texels, layers, &lamps_, error)) &&
               (frame.domeRadius <= 0.0F || dome_.image || makeMaps(slot, DomeTexels, DomeLights, &dome_, error));
    }
    bool makeMaps(Slot& slot, int texels, std::size_t layers, ShadowMaps* maps, QString* error) {
        release(*maps);
        GpuImageShape shape;
        shape.format = ScenePipelines::DepthFormat;
        shape.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        shape.width = shape.height = texels;
        shape.layers = static_cast<std::uint32_t>(layers);
        const VkRenderPass pass = pipelines_.renderPass(ShadowPass, error);
        if (!pass || !gpu_.createImage(shape, &maps->image, error)) {
            return false;
        }
        maps->layers.resize(layers);
        maps->framebuffers.resize(layers);
        for (std::uint32_t layer = 0; layer < shape.layers; ++layer) {
            if (!gpu_.createView(maps->image, VK_IMAGE_VIEW_TYPE_2D, 0, 1, layer, 1, &maps->layers[layer], error) ||
                !gpu_.createFramebuffer(pass, {maps->layers[layer]}, texels, texels, &maps->framebuffers[layer], error)) {
                release(*maps);
                return false;
            }
        }
        VkImageMemoryBarrier ready{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        ready.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        ready.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        ready.srcQueueFamilyIndex = ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ready.image = maps->image.image;
        ready.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, shape.layers};
        vkCmdPipelineBarrier(slot.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &ready);
        maps->made = slot.frame;
        return true;
    }

    static std::uint64_t identityOf(const SceneRenderJob& job, std::int32_t row) {
        const bool known = row >= 0 && job.pictures && static_cast<std::size_t>(row) < job.pictures->size();
        return known ? (*job.pictures)[static_cast<std::size_t>(row)].identity : 0;
    }

    // What casts the shadows: not the camera, so moving it is free.
    Hasher64 castersOf(const SceneRenderJob& job) const {
        const SceneFrameData& frame = job.frame;
        Hasher64 hasher;
        hasher.addBytes(frame.draws.data(), frame.draws.size() * sizeof(DrawRecord));
        hasher.addBytes(frame.projectors.data(), frame.projectors.size() * sizeof(ProjectorRecord));
        for (const SceneDraw& surface : frame.surfaces) {
            hasher.add(surface.mesh->contentHash);
            hasher.add(surface.firstIndex);
            hasher.add(surface.indices);
            hasher.add(surface.castsShadows);
            for (const std::int32_t row : surface.pictures) {
                hasher.add(identityOf(job, row));
            }
        }
        hasher.add(drawn_.content);
        return hasher;
    }

    // `kept`: maps that are there are good enough.
    bool recordShadows(Slot& slot, const SceneRenderJob& job, const std::vector<Bound>& bound, VkDescriptorSet blocks, bool kept, QString* error) {
        const SceneFrameData& frame = job.frame;
        const bool dome = frame.domeRadius > 0.0F;
        if (frame.shadows.empty() && !dome) {
            return true;
        }
        const Hasher64 casters = castersOf(job);
        if (!frame.shadows.empty()) {
            Hasher64 content = casters;
            content.addBytes(frame.shadows.data(), frame.shadows.size() * sizeof(ShadowRecord));
            if (!drawMaps(slot, frame, bound, blocks, lamps_.content != 0 && kept ? lamps_.content : content.value() | 1U, 0, frame.shadows.size(), &lamps_, error)) {
                return false;
            }
        }
        if (!dome) {
            return true;
        }
        // The lights themselves belong to the blocks of the frame: made every time.
        const VkPipeline lights = pipelines_.dome(error);
        if (!lights) {
            return false;
        }
        ScenePush ball;
        ball.jitter[0] = frame.domeCentre.x;
        ball.jitter[1] = frame.domeCentre.y;
        std::memcpy(&ball.view, &frame.domeCentre.z, sizeof ball.view);
        std::memcpy(&ball.layer, &frame.domeRadius, sizeof ball.layer);
        DeepCompositor::barrier(slot.command); // the picture may just have been made
        vkCmdBindPipeline(slot.command, VK_PIPELINE_BIND_POINT_COMPUTE, lights);
        vkCmdBindDescriptorSets(slot.command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_.domeLayout(), 0, 1, &blocks, 0, nullptr);
        vkCmdPushConstants(slot.command, pipelines_.domeLayout(), VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof ball, &ball);
        vkCmdDispatch(slot.command, 1, 1, 1);
        DeepCompositor::barrier(slot.command);
        Hasher64 content = casters;
        content.addBytes(&ball, sizeof ball);
        content.addBytes(frame.camera.environmentFromWorld, sizeof frame.camera.environmentFromWorld);
        content.add(identityOf(job, frame.environmentPicture));
        return drawMaps(slot, frame, bound, blocks, dome_.content != 0 && kept ? dome_.content : content.value() | 1U, frame.shadows.size(), DomeLights, &dome_, error);
    }

    // `views` views from `first` on into `maps`, unless they show `content` already.
    bool drawMaps(Slot& slot, const SceneFrameData& frame, const std::vector<Bound>& bound, VkDescriptorSet blocks, std::uint64_t content, std::size_t first,
                  std::size_t views, ShadowMaps* maps, QString* error) {
        if (content == maps->content) {
            return true;
        }
        const VkRenderPass renderPass = pipelines_.renderPass(ShadowPass, error);
        const GpuImage& image = maps->image;
        for (std::size_t layer = 0; layer < views; ++layer) {
            Pass pass{renderPass, maps->framebuffers[layer], image.width, image.height};
            const std::size_t view = first + layer;
            const int texels = view < frame.shadows.size() ? std::min(static_cast<int>(frame.shadows[view].shape[0]), image.width) : image.width;
            beginPass(slot.command, pass, {VkClearValue{}});
            const VkViewport corner{0.0F, 0.0F, static_cast<float>(texels), static_cast<float>(texels), 0.0F, 1.0F};
            vkCmdSetViewport(slot.command, 0, 1, &corner);
            ScenePush values;
            values.view = static_cast<std::int32_t>(view);
            push(slot.command, values);
            const bool ok = draw(slot.command, frame, bound, ShadowPass, [](const SceneDraw& surface) {
                return !surface.castsShadows || surface.water ? std::nullopt
                       : std::optional(surface.alpha == SurfaceAlpha::Opaque ? SceneProgram::ShadowSolid
                                                                          : SceneProgram::ShadowTested);
            }, error) && painter_.draw(slot.command, drawn_, SceneProgram::SphereShadow, ShadowPass, values, blocks, VK_NULL_HANDLE, error);
            vkCmdEndRenderPass(slot.command);
            if (!ok) {
                return false;
            }
        }
        maps->content = content;
        ++statistics_.shadowPasses;
        return true;
    }

    // --- what reflections see -------------------------------------------------

    void release(SeenPicture& seen) {
        for (std::vector<VkImageView>* views : {&seen.colors, &seen.nears}) {
            for (VkImageView& view : *views) {
                gpu_.retire(view, frame_);
            }
        }
        gpu_.retire(seen.color, frame_);
        gpu_.retire(seen.nearest, frame_);
        seen = {};
    }

    // As large as the picture: its levels are counted from there.
    bool ensureSeen(Slot& slot, const SceneFrameData& frame, QString* error) {
        if (seen_.color && seen_.color.width == frame.width && seen_.color.height == frame.height) {
            return true;
        }
        release(seen_);
        GpuImageShape shape;
        shape.width = frame.width;
        shape.height = frame.height;
        shape.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        while (shape.levels < SeenLevels && (std::max(frame.width, frame.height) >> shape.levels) > 0) {
            ++shape.levels;
        }
        const auto make = [&](VkFormat format, GpuImage* image, std::vector<VkImageView>* views) {
            shape.format = format;
            views->assign(shape.levels, VK_NULL_HANDLE);
            bool ok = gpu_.createImage(shape, image, error);
            for (std::uint32_t level = 0; ok && level < shape.levels; ++level) {
                ok = gpu_.createView(*image, VK_IMAGE_VIEW_TYPE_2D, level, 1, 0, 1, &(*views)[level], error);
            }
            return ok;
        };
        if (!make(VK_FORMAT_R16G16B16A16_SFLOAT, &seen_.color, &seen_.colors) || !make(VK_FORMAT_R32_SFLOAT, &seen_.nearest, &seen_.nears)) {
            release(seen_);
            return false;
        }
        VkImageMemoryBarrier ready[2]{};
        for (int i = 0; i < 2; ++i) {
            ready[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            ready[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            ready[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            ready[i].srcQueueFamilyIndex = ready[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            ready[i].image = (i == 0 ? seen_.color : seen_.nearest).image;
            ready[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, shape.levels, 0, 1};
        }
        vkCmdPipelineBarrier(slot.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, ready);
        return true;
    }

    // The opaque surfaces of `set` as rays see them, then onto it what they reflect.
    bool recordReflections(Slot& slot, const SceneFrameData& frame, const std::vector<Bound>& bound, VkDescriptorSet blocks, const Attachments& set, VkFormat format,
                           VkSampleCountFlagBits samples, QString* error) {
        const VkCommandBuffer command = slot.command;
        const VkPipelineLayout layout = pipelines_.seenLayout();
        constexpr VkImageLayout Own = VK_IMAGE_LAYOUT_GENERAL;
        DeepCompositor::barrier(command);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &blocks, 0, nullptr);
        for (std::size_t level = 0; level < seen_.colors.size(); ++level) {
            const bool first = level == 0;
            const VkPipeline pipeline = level < 2 ? pipelines_.seen(first, samples, error) : VK_NULL_HANDLE;
            const VkDescriptorImageInfo images[4] = {
                {pipelines_.nearest(), first ? set.color.view : seen_.colors[level - 1], first ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : Own},
                {pipelines_.nearest(), first ? set.depth.view : seen_.nears[level - 1], first ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : Own},
                {VK_NULL_HANDLE, seen_.colors[level], Own},
                {VK_NULL_HANDLE, seen_.nears[level], Own}};
            VkDescriptorSet pictures = VK_NULL_HANDLE;
            if ((level < 2 && !pipeline) || !slot.descriptors.allocate(pipelines_.seenSet(), &pictures, error)) {
                return false;
            }
            VkWriteDescriptorSet writes[2]{};
            for (std::uint32_t i = 0; i < 2; ++i) {
                writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
                writes[i].dstSet = pictures;
                writes[i].dstBinding = i * 2;
                writes[i].descriptorCount = 2;
                writes[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                writes[i].pImageInfo = &images[i * 2];
            }
            vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);
            if (pipeline) {
                vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            }
            vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 2, 1, &pictures, 0, nullptr);
            const auto groups = [level](int side) { return static_cast<std::uint32_t>((std::max(side >> level, 1) + 7) / 8); };
            vkCmdDispatch(command, groups(frame.width), groups(frame.height), 1);
            DeepCompositor::barrier(command);
        }
        const ScenePassKey key{ScenePass::Reflect, format, samples, 0};
        const VkRenderPass renderPass = pipelines_.renderPass(key, error);
        if (!renderPass) {
            return false;
        }
        beginPass(command, {renderPass, set.opaque, frame.width, frame.height}, {});
        push(command, {});
        const bool ok = draw(command, frame, bound, key, [](const SceneDraw& surface) {
            return surface.catcher || surface.alpha == SurfaceAlpha::Blend ? std::nullopt : std::optional(SceneProgram::Reflect);
        }, error);
        vkCmdEndRenderPass(command);
        return ok;
    }

    // --- the picture ----------------------------------------------------------

    void release(Attachments& set) {
        for (VkFramebuffer* framebuffer : {&set.opaque, &set.over}) {
            gpu_.retire(*framebuffer, frame_);
        }
        for (GpuImage* image : {&set.color, &set.depth, &set.discs}) {
            gpu_.retire(*image, frame_);
        }
    }

    Attachments* ensureAttachments(VkFormat format, VkSampleCountFlagBits samples, int width, int height, bool discs,
                                   QString* error) {
        Attachments& set = attachments_[{format, samples}];
        const bool fits = set.color && set.color.width >= width && set.color.height >= height &&
                          static_cast<double>(set.color.width) * set.color.height <= 4.0 * width * height;
        if (!fits) {
            if (set.color) { // grown in one direction does not shrink the other
                const bool grows = set.color.width < width || set.color.height < height;
                width = grows ? std::max(width, set.color.width) : width;
                height = grows ? std::max(height, set.color.height) : height;
            }
            release(set);
        } else {
            width = set.color.width;
            height = set.color.height;
        }
        GpuImageShape shape;
        shape.width = width;
        shape.height = height;
        shape.samples = samples;
        const auto image = [&](GpuImage& out, VkFormat imageFormat, VkImageUsageFlags usage) {
            shape.format = imageFormat;
            shape.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT;
            return static_cast<bool>(out) || gpu_.createImage(shape, &out, error);
        };
        const auto framebuffer = [&](VkFramebuffer& out, ScenePass pass, const std::vector<VkImageView>& views) {
            const VkRenderPass renderPass = out ? VK_NULL_HANDLE : pipelines_.renderPass({pass, format, samples, 0}, error);
            return out || (renderPass && gpu_.createFramebuffer(renderPass, views, width, height, &out, error));
        };
        constexpr VkImageUsageFlags Color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        constexpr VkImageUsageFlags Depth = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        bool ok = image(set.color, format, Color) && image(set.depth, ScenePipelines::DepthFormat, Depth) &&
                  framebuffer(set.opaque, ScenePass::Opaque, {set.color.view, set.depth.view});
        if (ok && discs) {
            ok = image(set.discs, format, Color) && framebuffer(set.over, ScenePass::Discs, {set.discs.view});
        }
        if (!ok) {
            release(set);
            return nullptr;
        }
        return &set;
    }

    void release(FragmentLists& lists) {
        gpu_.retire(lists.framebuffer, frame_);
        gpu_.retire(lists.heads, frame_);
        gpu_.retire(lists.fragments, frame_);
        lists = {};
    }

    // Room for the see-through surfaces of `frame`: for as many as the last pictures had,
    // else a guess. What does not fit into the memory at once is made in bands.
    bool ensureLists(const SceneFrameData& frame, VkSampleCountFlagBits samples, QString* error) {
        FragmentLists& lists = lists_;
        const auto pixels = static_cast<std::uint64_t>(frame.width) * static_cast<std::uint64_t>(frame.height);
        const VkDeviceSize heads = (MostBands + pixels) * sizeof(std::uint32_t);
        if (!lists.framebuffer || lists.width < frame.width || lists.height < frame.height || lists.samples != samples || lists.heads.size < heads) {
            const std::uint64_t wanted = lists.wanted;
            release(lists);
            lists.wanted = wanted;
            lists.width = frame.width;
            lists.height = frame.height;
            lists.samples = samples;
            const VkRenderPass pass = pipelines_.renderPass({ScenePass::Collect, VK_FORMAT_UNDEFINED, samples, 0}, error);
            if (!pass || !gpu_.createFramebuffer(pass, {}, frame.width, frame.height, &lists.framebuffer, error) ||
                !gpu_.createBuffer(heads, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &lists.heads, error)) {
                return false;
            }
        }
        lists.frame = frame_;
        // A quad meets a pixel twice at most (its diagonal).
        const std::uint64_t sure = pixels * 2 * static_cast<std::uint64_t>(frame.flatBlends);
        std::uint64_t wanted = std::max(lists.wanted, frame.thickBlends == 0 ? std::min(sure, pixels * 4) : pixels * 2);
        const std::uint64_t share = fragmentBudget_ > 0 ? fragmentBudget_ : std::max(LeastFragments, (gpu_.context().availableDeviceMemory() + lists.fragments.size) / FragmentShare);
        const std::uint64_t budget = std::max<std::uint64_t>(std::min<std::uint64_t>(share, gpu_.context().limits().maxStorageBufferRange),
                                                             pixels * FragmentBytes / MostBands);
        lists.bands = 1;
        while (wanted * FragmentBytes > budget * lists.bands && lists.bands < MostBands) {
            lists.bands *= 2;
        }
        wanted = std::min(wanted / lists.bands + pixels / 16, budget / FragmentBytes);
        if (lists.capacity() < wanted || lists.fragments.size > budget) {
            gpu_.retire(lists.fragments, frame_);
            return gpu_.createBuffer(wanted * FragmentBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, gpu_.memoryFor(wanted * FragmentBytes), &lists.fragments, error);
        }
        return true;
    }
    // Whether every surface of the picture `slot` made found a place, and what the next one needs.
    bool hadRoom(const Slot& slot) {
        const auto* counts = static_cast<const std::uint32_t*>(slot.number.mapped);
        const std::uint64_t most = *std::max_element(counts, counts + slot.bands);
        const bool fits = most <= lists_.capacity();
        // Bands are not equally full: the fullest speaks for all.
        lists_.wanted = fits ? std::max(most * slot.bands, lists_.wanted - lists_.wanted / 8) : most * slot.bands * 5 / 4;
        statistics_.mostFragments = std::max(statistics_.mostFragments, most * slot.bands);
        return fits;
    }

    bool recordPicture(Slot& slot, const SceneRenderJob& job, const std::vector<Bound>& bound, VkDescriptorSet blocks,
                       const GpuImage& output, const Moment* moment, QString* error) {
        const SceneFrameData& frame = job.frame;
        const VkCommandBuffer command = slot.command;
        const bool primitive = frame.camera.counts[1] == static_cast<int>(Render3DOptions::Shading::Primitive);
        const bool wire = frame.camera.display[0] == static_cast<int>(Render3DOptions::Display::Wireframe);
        const VkSampleCountFlagBits samples = primitive ? VK_SAMPLE_COUNT_1_BIT : samples_;
        const bool surfaces = frame.flatBlends + frame.thickBlends > 0;
        const bool waters = std::any_of(frame.surfaces.begin(), frame.surfaces.end(), [](const SceneDraw& s) { return s.water; });
        const bool discs = drawn_.hasDiscs();
        const bool volumes = painter_.volumes().count > 0;
        const VkFormat format = formatOf(job); // of the passes before the last
        Attachments* set = ensureAttachments(format, samples, frame.width, frame.height, discs, error);
        if (!set || (job.overlays && !uploadOverlay(error)) || (surfaces && !ensureLists(frame, samples, error))) {
            return false;
        }
        const ScenePassKey opaque{ScenePass::Opaque, format, samples, 0};
        std::vector<VkClearValue> clears(2);
        for (std::size_t c = 0; c < 4; ++c) {
            clears[0].color.float32[c] = job.background[c] * (c < 3 ? job.background[3] : 1.0F); // premultiplied
        }
        beginPass(command, {pipelines_.renderPass(opaque, error), set->opaque, frame.width, frame.height}, clears);
        push(command, {});
        bool ok = draw(command, frame, bound, opaque, [wire](const SceneDraw& surface) {
            return surface.catcher || surface.alpha == SurfaceAlpha::Blend
                       ? std::nullopt : std::optional(wire ? SceneProgram::Wire : SceneProgram::Surface);
        }, error);
        ok = ok && draw(command, frame, bound, opaque, [](const SceneDraw& surface) {
            return surface.catcher ? std::optional(SceneProgram::Catcher) : std::nullopt;
        }, error);
        ok = ok && painter_.draw(command, drawn_, SceneProgram::Sphere, opaque, {}, blocks, VK_NULL_HANDLE, error);
        if (ok && job.overlays && overlayVertices_ > 0) {
            const VkPipeline lines = pipelines_.pipeline({SceneProgram::Line, opaque, CullingMode::DoubleSided, false}, error);
            if (lines) {
                const VkDeviceSize offset = 0;
                vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, lines);
                vkCmdBindVertexBuffers(command, 0, 1, &overlayBuffer_.buffer, &offset);
                vkCmdDraw(command, overlayVertices_, 1, 0, 0);
            }
            ok = lines != VK_NULL_HANDLE;
        }
        vkCmdEndRenderPass(command);
        ok = ok && (frame.camera.display[3] == 0 || recordReflections(slot, frame, bound, blocks, *set, format, samples, error)) &&
             painter_.order(stepsOf(slot), frame, set->depth.view, static_cast<int>(samples), &drawn_, error);
        VkDescriptorSet inputs = VK_NULL_HANDLE;
        if (!ok || !inputsOf(slot, *set, surfaces, discs, &inputs, error)) {
            return false;
        }
        const std::uint32_t bands = surfaces ? lists_.bands : 1;
        if (surfaces) {
            vkCmdFillBuffer(command, lists_.heads.buffer, 0, MostBands * sizeof(std::uint32_t), 0);
            vkCmdFillBuffer(command, lists_.heads.buffer, MostBands * sizeof(std::uint32_t), VK_WHOLE_SIZE, 0xFFFFFFFFU);
            DeepCompositor::barrier(command);
        }
        const VkRenderPass resolvePass = pipelines_.renderPass({ScenePass::Resolve, output.format, VK_SAMPLE_COUNT_1_BIT, 0}, error);
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        if (!resolvePass || !gpu_.createFramebuffer(resolvePass, {output.view}, frame.width, frame.height, &framebuffer, error)) {
            return false;
        }
        for (std::uint32_t band = 0; ok && band < bands; ++band) {
            Pass part{VK_NULL_HANDLE, VK_NULL_HANDLE, frame.width, frame.height};
            part.top = static_cast<int>(static_cast<std::int64_t>(frame.height) * band / bands);
            part.rows = static_cast<int>(static_cast<std::int64_t>(frame.height) * (band + 1) / bands) - part.top;
            if (part.rows == 0) {
                continue;
            }
            ok = (!surfaces || recordSurfaces(slot, frame, bound, blocks, inputs, part, static_cast<std::int32_t>(band), error)) &&
                 (!discs || recordDiscs(slot, format, samples, *set, blocks, inputs, part, surfaces, error));
            part.framebuffer = framebuffer;
            const std::uint8_t parts = static_cast<std::uint8_t>((discs ? ResolveDiscs : 0) | (surfaces ? ResolveSurfaces : 0) | (volumes ? ResolveVolumes : 0) |
                                                               (waters ? ResolveWater : 0) | (moment ? ResolveShares : 0) | (moment && moment->index > 0 ? ResolveAdds : 0));
            ok = ok && recordResolve(slot, output.format, samples, blocks, inputs, part, band > 0 || (moment && moment->index > 0), parts,
                                     moment ? static_cast<std::int32_t>(moment->count) : 1, error);
        }
        if (moment) {
            DeepCompositor::barrier(command); // the next one adds to it
        }
        gpu_.retire(framebuffer, slot.frame); // once this frame is done
        if (ok && surfaces) {
            ok = countFragments(slot, frame, bands, error);
        }
        return ok;
    }

    // What a full-screen pass of the picture reads (Shaders/Scene3D/fragments.glsl).
    bool inputsOf(Slot& slot, const Attachments& set, bool surfaces, bool discs, VkDescriptorSet* out, QString* error) {
        if (!slot.descriptors.pictures(pipelines_.fragmentSet(), {{set.depth.view, pipelines_.nearest()}, {set.color.view, pipelines_.nearest()},
                                                                  {discs ? set.discs.view : set.color.view, pipelines_.nearest()}}, out, error)) {
            return false;
        }
        const VkDescriptorBufferInfo buffers[2] = {{surfaces ? lists_.heads.buffer : zeros_.buffer, 0, VK_WHOLE_SIZE},
                                                   {surfaces ? lists_.fragments.buffer : zeros_.buffer, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = *out;
        write.dstBinding = 3;
        write.descriptorCount = 2;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = buffers;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
        return true;
    }

    // The see-through surfaces of a band into the lists of their pixels, and those in order.
    bool recordSurfaces(Slot& slot, const SceneFrameData& frame, const std::vector<Bound>& bound, VkDescriptorSet blocks, VkDescriptorSet inputs, Pass band,
                        std::int32_t number, QString* error) {
        const VkCommandBuffer command = slot.command;
        const ScenePassKey collect{ScenePass::Collect, VK_FORMAT_UNDEFINED, lists_.samples, 0};
        band.renderPass = pipelines_.renderPass(collect, error);
        band.framebuffer = lists_.framebuffer;
        const VkPipeline sort = band.renderPass ? pipelines_.sort(error) : VK_NULL_HANDLE;
        if (!sort) {
            return false;
        }
        // The full-screen passes in between bind sets of another layout.
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines_.meshLayout(), 0, 1, &blocks, 0, nullptr);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines_.meshLayout(), 2, 1, &inputs, 0, nullptr);
        beginPass(command, band, {});
        ScenePush values;
        values.layer = number;
        push(command, values);
        const bool ok = draw(command, frame, bound, collect, [](const SceneDraw& surface) {
            return !surface.catcher && surface.alpha == SurfaceAlpha::Blend ? std::optional(SceneProgram::Collect) : std::nullopt;
        }, error);
        vkCmdEndRenderPass(command);
        DeepCompositor::barrier(command);
        values.view = band.top;
        values.layer = band.top + band.rows;
        const VkPipelineLayout layout = pipelines_.sortLayout();
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, sort);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &blocks, 0, nullptr);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 2, 1, &inputs, 0, nullptr);
        vkCmdPushConstants(command, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof values, &values);
        vkCmdDispatch(command, (static_cast<std::uint32_t>(band.width) + 7) / 8, (static_cast<std::uint32_t>(band.rows) + 7) / 8, 1);
        DeepCompositor::barrier(command);
        return ok;
    }

    // See-through particles over each other, each with what lies in front of it.
    bool recordDiscs(Slot& slot, VkFormat format, VkSampleCountFlagBits samples, const Attachments& set, VkDescriptorSet blocks, VkDescriptorSet inputs, Pass band, bool surfaces,
                     QString* error) {
        const ScenePassKey key{ScenePass::Discs, format, samples, 0};
        band.renderPass = pipelines_.renderPass(key, error);
        band.framebuffer = set.over;
        if (!band.renderPass) {
            return false;
        }
        ScenePush values;
        values.view = surfaces ? 1 : 0; // HasSurfaces of scene3d_particle.frag
        beginPass(slot.command, band, std::vector<VkClearValue>(1));
        const bool ok = painter_.draw(slot.command, drawn_, SceneProgram::DiscMedia, key, values, blocks, inputs, error);
        vkCmdEndRenderPass(slot.command);
        return ok;
    }

    bool recordResolve(Slot& slot, VkFormat format, VkSampleCountFlagBits samples, VkDescriptorSet blocks, VkDescriptorSet inputs, Pass band, bool more,
                       std::uint8_t parts, std::int32_t moments, QString* error) {
        const VkCommandBuffer command = slot.command;
        const ScenePass pass = more ? ScenePass::ResolveMore : ScenePass::Resolve;
        band.renderPass = pipelines_.renderPass({pass, format, VK_SAMPLE_COUNT_1_BIT, 0}, error);
        const VkPipeline pipeline = band.renderPass ? pipelines_.pipeline({SceneProgram::Resolve, {pass, format, samples, 0}, CullingMode::DoubleSided, false, parts}, error)
                                                    : VK_NULL_HANDLE;
        if (!pipeline) {
            return false;
        }
        const VkPipelineLayout layout = pipelines_.volumeLayout();
        ScenePush values;
        values.layer = moments;
        beginPass(command, band, {});
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &blocks, 0, nullptr);
        if ((parts & ResolveVolumes) != 0) {
            vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &painter_.volumes().set, 0, nullptr);
        }
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 2, 1, &inputs, 0, nullptr);
        vkCmdPushConstants(command, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof values, &values);
        vkCmdDraw(command, 3, 1, 0, 0);
        vkCmdEndRenderPass(command);
        return true;
    }

    // How many surfaces the bands had, for the CPU; not if there was room for any case.
    bool countFragments(Slot& slot, const SceneFrameData& frame, std::uint32_t bands, QString* error) {
        const std::uint64_t pixels = static_cast<std::uint64_t>(frame.width) * static_cast<std::uint64_t>(frame.height);
        if (frame.thickBlends == 0 && bands == 1 && lists_.capacity() >= pixels * 2 * static_cast<std::uint64_t>(frame.flatBlends)) {
            return true;
        }
        const VkDeviceSize bytes = bands * sizeof(std::uint32_t);
        if (!ensureHost(slot.number, MostBands * sizeof(std::uint32_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT, error)) {
            return false;
        }
        const VkBufferCopy all{0, 0, bytes};
        vkCmdCopyBuffer(slot.command, lists_.heads.buffer, slot.number.buffer, 1, &all);
        VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(slot.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
        slot.bands = bands;
        return true;
    }

    // --- simulations ------------------------------------------------------------

    SimulationSolver::Recording stepsOf(Slot& slot) const {
        return {slot.command, &slot.descriptors, slot.frame, textures_.transparent(), finished_};
    }
    // Brings the simulations of a scene to the step it shows, in submissions of their
    // own. One that cannot be made shows nothing and says why; the scene is drawn.
    void simulateAll(const SceneRenderJob& job) {
        // One that found no room has cost those before it theirs: once more, on a GPU that is empty now.
        for (int tries = 0; !simulateOnce(job); ++tries) {
            if (tries == 1) {
                simulationError_ = QObject::tr("The GPU has too little free memory for all simulations of this picture.");
                break;
            }
        }
        painter_.release();
        if (SimulationPainter::isPaged(simulated_) || painter_.isCrowded(job.frame, simulated_)) {
            gatherParticles(job);
        }
    }
    // The step a scene shows of one of its simulations; null: it cannot be made (simulationError_) or has not begun.
    const SimulationState* shownState(const SceneRenderJob& job, std::size_t index) {
        QString error;
        const SimulationRecipe& recipe = *job.frame.simulations[index].recipe;
        const SimulationState* state = stateOf(recipe, *job.simulations, job.pictures, true, &error);
        // A draft shows what is there and is right a few pictures later; a final picture waits until it is known.
        for (int tries = 0; state && !recipe.mayCoarsen && lacksRoom(*state, &error); ++tries) {
            if (tries == MostTries) {
                error = QObject::tr("The simulation grows faster than the GPU can make room for it.");
                break;
            }
            state = stateOf(recipe, *job.simulations, job.pictures, true, &error);
        }
        if (state && state->coarser > 1) {
            error = QObject::tr("The GPU has too little free memory for this liquid: it is shown %1 times coarser.").arg(state->coarser);
        }
        simulationError_ = error.isEmpty() ? simulationError_ : error;
        return state;
    }
    // False: some that were there are gone again.
    bool simulateOnce(const SceneRenderJob& job) {
        simulated_.assign(job.frame.simulations.size(), nullptr);
        if (simulated_.empty()) {
            return true;
        }
        simulationError_.clear();
        states_.begin();
        std::size_t there = 0;
        for (std::size_t i = 0; job.simulations && i < job.frame.simulations.size(); ++i) {
            simulated_[i] = shownState(job, i); // a failure forgets all the states so far
            there += simulated_[i] ? 1 : 0;
        }
        return static_cast<std::size_t>(std::count_if(simulated_.begin(), simulated_.end(), [](const SimulationState* state) { return state; })) == there;
    }
    bool lacksRoom(const SimulationState& state, QString* error) {
        if (state.volumes.empty() && state.liquid.isEmpty() && state.grains.isEmpty()) {
            return false;
        }
        for (const std::unique_ptr<Slot>& slot : slots_) {
            if (!wait(*slot, error)) {
                return false;
            }
        }
        finished_ = frame_;
        states_.settle(finished_);
        return states_.isShort(state);
    }
    // `bytes` are free, if need be without the simulations of other renders. No slot is being
    // recorded. False with an empty error: there is not as much.
    bool roomFor(std::uint64_t bytes, QString* error) {
        const auto has = [&] { return bytes <= gpu_.context().availableDeviceMemory(); };
        return has() || (dropStates(error) && bytes <= gpu_.roomForFields());
    }
    // Every simulation no render holds leaves the GPU, once the GPU is done with it.
    bool dropStates(QString* error) {
        states_.release(frame_);
        solver_.dropScratch(UINT64_MAX);
        for (const std::unique_ptr<Slot>& slot : slots_) {
            if (!wait(*slot, error)) {
                return false;
            }
        }
        finished_ = frame_;
        states_.settle(finished_);
        gpu_.collect(finished_);
        return true;
    }
    // All that only the next picture of this renderer would need again leaves the GPU: others have more to do there.
    // No slot is being recorded.
    bool makeWay(QString* error) {
        painter_.trim(frame_ + 1);
        release(lamps_);
        release(dome_);
        const std::uint64_t wanted = lists_.wanted; // else the next picture would be begun twice
        release(lists_);
        lists_.wanted = wanted;
        if (!meshing_) {
            mesher_.dropScratch(UINT64_MAX);
        }
        meshes_.trim(frame_ + 1, true);
        textures_.trim(frame_ + 1, true);
        return dropStates(error);
    }
    void dropMatter() {
        const std::lock_guard<std::mutex> alone(matterMutex_);
        for (SimulationMatter& matter : oldMatter_) {
            matter.retire(gpu_, frame_);
        }
        oldMatter_.clear();
    }
    // What `moments` show of one simulation.
    bool matterOf(const std::vector<const SceneFrameData*>& moments, std::size_t index, SimulationMatter* out, QString* error) {
        const SceneSimulationDraw& simulation = moments.front()->simulations[index];
        const SimulationMoment& now = *simulation.recipe->now;
        const SimulationState& state = *simulated_[index];
        float earliest = 0.0F;
        float latest = 0.0F;
        float wider = 1.0F;
        for (const SceneFrameData* moment : moments) {
            const SceneSimulationDraw& draw = moment->simulations[index];
            earliest = std::min(earliest, draw.later);
            latest = std::max(latest, draw.later);
            const float scale = std::cbrt(std::abs(determinant3(draw.world)));
            for (const Vec3& axis : {Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}}) {
                wider = std::max(wider, scale / std::max(length(transformVector(draw.world, axis)), 1e-9F));
            }
        }
        const bool moves = earliest != 0.0F || latest != 0.0F;
        std::vector<const SimulationState*> only(simulated_.size(), nullptr);
        only[index] = &state;
        const auto recorded = [&](const auto& record) {
            Slot* slot = acquireSlot(error);
            if (slot && begin(*slot, error) && textures_.prepareBlanks(slot->command, slot->frame, error) && record(*slot) && submit(*slot, std::nullopt, error)) {
                return slot;
            }
            abandon(slot);
            return static_cast<Slot*>(nullptr);
        };
        std::uint64_t needed = 0;
        for (std::size_t v = 0; simulation.volume && v < std::min(state.volumes.size(), now.volumes.size()); ++v) {
            const VolumeState& volume = state.volumes[v];
            needed += now.volumes[v].shown ? volume.scalars.bytes + volume.table.bytes + (moves ? volume.velocity.bytes + volume.table.bytes : 0) : 0;
        }
        if (!roomFor(needed, error)) {
            if (!error->isEmpty()) {
                return false;
            }
            *error = QObject::tr("The GPU has too little free memory to trace paths through this simulation.");
            return false;
        }
        const Slot* slot = recorded([&](Slot& to) {
            for (std::size_t v = 0; simulation.volume && v < std::min(state.volumes.size(), now.volumes.size()); ++v) {
                const VolumeState& volume = state.volumes[v];
                if (!now.volumes[v].shown || volume.isEmpty() || out->volumes.size() >= pipelines_.mostVolumes()) {
                    continue;
                }
                const std::int32_t guide = now.volumes[v].guide;
                SimulationMatter::Volume& made = out->volumes.emplace_back();
                made.simulation = index;
                const SimulationRow& row = now.rows[static_cast<std::size_t>(now.volumes[v].solver)];
                std::copy_n(row.values.data() + volumeLookOf(row.op), made.look.size(), made.look.begin());
                if (!matters_.volume(stepsOf(to), volume, guide >= 0 ? state.volumes[static_cast<std::size_t>(guide)] : volume, moves, &made, error)) {
                    return false;
                }
            }
            return true;
        });
        if (!slot || !gatherAll(moments, only, true, error)) {
            return false;
        }
        // Room only for those that are there: a system may be made for many more.
        SimulationPainter::Drawn drawn;
        Slot* counting = recorded([&](Slot& to) {
            return painter_.gathered(stepsOf(to), moments, only, &drawn, error) && (!drawn.list || matters_.count(stepsOf(to), drawn.list, error));
        });
        if (!counting || !drawn.list) {
            return counting != nullptr;
        }
        if (!wait(*counting, error)) {
            return false;
        }
        const std::uint32_t count = matters_.counted();
        return count == 0 || recorded([&](Slot& to) {
            if (!painter_.gathered(stepsOf(to), moments, only, &drawn, error)) {
                return false;
            }
            SimulationMatter::Crowd& made = out->crowds.emplace_back();
            made.simulation = index;
            made.glows = drawn.soft;
            qCDebug(lcSceneRenderer, "simulation %zu: %u particles for the paths", index, count);
            return matters_.crowd(stepsOf(to), drawn.scene, drawn.list, count, earliest, latest, wider, &made, error);
        });
    }
    // The particles of `states` in one list, in submissions of their own. Where they may not all fit, those to be
    // drawn are counted first and get a list as long as they need.
    bool gatherAll(const std::vector<const SceneFrameData*>& moments, const std::vector<const SimulationState*>& states, bool everywhere, QString* error) {
        const auto recorded = [&](const auto& record) {
            Slot* slot = acquireSlot(error);
            if (slot && begin(*slot, error) && textures_.prepareBlanks(slot->command, slot->frame, error) && record(*slot) && submit(*slot, std::nullopt, error)) {
                return slot;
            }
            abandon(slot);
            return static_cast<Slot*>(nullptr);
        };
        const auto pass = [&](bool counting) {
            const Slot* slot = recorded([&](Slot& to) { return painter_.gather(stepsOf(to), moments, states, everywhere, counting, error); });
            return slot && painter_.gatherPages(states, textures_.transparent(), slot->frame, error);
        };
        painter_.release();
        if (painter_.isCrowded(*moments.front(), states)) {
            SimulationPainter::Drawn counted;
            Slot* slot = pass(true) ? recorded([&](Slot& to) {
                return painter_.gathered(stepsOf(to), moments, states, &counted, error) && (!counted.list || matters_.count(stepsOf(to), counted.list, error));
            }) : nullptr;
            if (!slot || !wait(*slot, error)) {
                return false;
            }
            if (counted.list) {
                painter_.expect(matters_.counted());
                qCDebug(lcSceneRenderer, "%u particles to be drawn", matters_.counted());
            }
        }
        return pass(false);
    }
    // What the frame and its moments of motion blur show of particles that do not fit on
    // the GPU; the CPU waits for it.
    void gatherParticles(const SceneRenderJob& job) {
        std::vector<const SceneFrameData*> moments{&job.frame};
        for (std::size_t i = 0; job.moments && i < job.moments->size(); ++i) {
            moments.push_back(&(*job.moments)[i]);
        }
        QString error;
        if (!gatherAll(moments, simulated_, false, &error)) {
            simulated_.assign(simulated_.size(), nullptr);
            painter_.release();
            simulationError_ = error;
        }
    }
    // Everything no submission needs any more goes at once, not with the next picture.
    void reclaim() {
        std::uint64_t underway = frame_ + 1;
        for (const std::unique_ptr<Slot>& slot : slots_) {
            underway = slot->pending ? std::min(underway, slot->frame) : underway;
        }
        gpu_.collect(underway - 1);
    }
    // `out`: the slot, while `record` runs.
    bool submitted(const std::function<bool(const SimulationSolver::Recording&, QString*)>& record, bool waits, Slot** out, QString* error) {
        Slot* slot = *out = acquireSlot(error);
        if (slot && begin(*slot, error) && textures_.prepareBlanks(slot->command, slot->frame, error) && record(stepsOf(*slot), error) &&
            submit(*slot, std::nullopt, error) && (!waits || wait(*slot, error))) {
            if (waits) {
                reclaim();
            }
            return true;
        }
        abandon(slot);
        return false;
    }
    const SimulationState* stateOf(const SimulationRecipe& recipe, SimulationSource& source, const std::vector<ScenePicture>* pictures, bool bakes,
                                   QString* error) {
        Slot* recording = nullptr;
        const SimulationStates::Submit submitSteps = [&](const auto& record, bool waits, QString* why) { return submitted(record, waits, &recording, why); };
        const auto picturesOf = [&](const SimulationSolver::Recording&, SimulationSolver::Pictures* shown, QString* why) {
            shown->assign(recipe.pictures.size(), {});
            for (std::size_t i = 0; i < recipe.pictures.size(); ++i) {
                const auto row = static_cast<std::size_t>(recipe.pictures[i]);
                if (recipe.pictures[i] < 0 || !pictures || row >= pictures->size() || !(*pictures)[row].image) {
                    continue;
                }
                (*shown)[i].sampler = pipelines_.smooth();
                SceneRenderJob none{SceneFrameData()};
                none.pictures = pictures;
                if (!viewOf(*recording, none, recipe.pictures[i], true, &(*shown)[i].view, why)) {
                    return false;
                }
            }
            return true;
        };
        return states_.prepare(recipe, source, picturesOf, bakes, submitSteps, error);
    }

    bool uploadOverlay(QString* error) {
        if (!overlayDirty_) {
            return true;
        }
        gpu_.retire(overlayBuffer_, frame_); // an earlier frame may still draw it
        const VkDeviceSize bytes = std::max<VkDeviceSize>(overlayLines_.size() * sizeof(float), 24);
        if (!gpu_.createBuffer(bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, SceneGpu::HostMemory, &overlayBuffer_, error)) {
            return false;
        }
        std::memcpy(overlayBuffer_.mapped, overlayLines_.data(), overlayLines_.size() * sizeof(float));
        overlayVertices_ = static_cast<std::uint32_t>(overlayLines_.size() / 6);
        overlayDirty_ = false;
        return true;
    }

    // --- the layers -------------------------------------------------------------

    static std::uint32_t dataLayers(const SceneRenderJob& job) {
        return (job.layers >> 1) & ((1U << ScenePipelines::DataLayers) - 1U);
    }

    // --- deep pictures ----------------------------------------------------------

    DeepCompositor::Recording recordingOf(Slot& slot) const {
        return {slot.command, &slot.descriptors, slot.frame, textures_.transparent()};
    }

    void release(DeepTargets& targets) {
        gpu_.retire(targets.solid, frame_);
        gpu_.retire(targets.layers, frame_);
        for (GpuImage* image : {&targets.color, &targets.distance, &targets.numbers, &targets.depth, &targets.reach}) {
            gpu_.retire(*image, frame_);
        }
    }
    ScenePassKey deepSolidPass() const {
        return {ScenePass::DeepSolid, VK_FORMAT_R16G16B16A16_SFLOAT, deepTargets_.taps, deepTargets_.numbers ? 1U : 0U};
    }
    ScenePassKey deepLayersPass() const { return {ScenePass::DeepLayers, VK_FORMAT_UNDEFINED, deepTargets_.taps, 0}; }
    // The most the GPU offers up to `wanted`.
    VkSampleCountFlagBits tapsOf(int wanted) const {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(gpu_.context().physicalDevice(), &properties);
        const VkPhysicalDeviceLimits& limits = properties.limits;
        const VkSampleCountFlags offered = limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts & limits.sampledImageColorSampleCounts;
        for (const VkSampleCountFlagBits taps : {VK_SAMPLE_COUNT_8_BIT, VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_2_BIT}) {
            if (static_cast<int>(taps) <= wanted && (offered & taps) != 0) {
                return taps;
            }
        }
        return VK_SAMPLE_COUNT_1_BIT;
    }
    bool ensureDeepTargets(int width, int height, VkSampleCountFlagBits taps, bool numbers, QString* error) {
        DeepTargets& targets = deepTargets_;
        if (targets.color && targets.color.width >= width && targets.color.height >= height && targets.taps == taps && (!numbers || targets.numbers)) {
            return true;
        }
        GpuImageShape shape;
        shape.width = std::max(width, targets.color.width);
        shape.height = std::max(height, targets.color.height);
        release(targets);
        targets.taps = shape.samples = taps;
        const auto image = [&](GpuImage& out, VkFormat format, VkImageUsageFlags usage) {
            shape.format = format;
            shape.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT;
            return gpu_.createImage(shape, &out, error);
        };
        constexpr VkImageUsageFlags Color = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        bool ok = image(targets.color, deepSolidPass().format, Color) && image(targets.distance, ScenePipelines::DistanceFormat, Color) &&
                  (!numbers || image(targets.numbers, ScenePipelines::NumbersFormat, Color)) &&
                  image(targets.depth, ScenePipelines::DepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        shape.samples = VK_SAMPLE_COUNT_1_BIT;
        ok = ok && image(targets.reach, ScenePipelines::DataFormat, VK_IMAGE_USAGE_STORAGE_BIT);
        const VkRenderPass solid = ok ? pipelines_.renderPass(deepSolidPass(), error) : VK_NULL_HANDLE;
        const VkRenderPass layers = solid ? pipelines_.renderPass(deepLayersPass(), error) : VK_NULL_HANDLE;
        std::vector<VkImageView> views{targets.color.view, targets.distance.view};
        if (numbers) {
            views.push_back(targets.numbers.view);
        }
        views.push_back(targets.depth.view);
        ok = layers && gpu_.createFramebuffer(solid, views, shape.width, shape.height, &targets.solid, error) &&
             gpu_.createFramebuffer(layers, {targets.depth.view}, shape.width, shape.height, &targets.layers, error);
        if (!ok) {
            release(targets);
        }
        return ok;
    }

    // The see-through surfaces before what is opaque: counted, or written.
    bool recordDeepLayers(Slot& slot, const SceneFrameData& frame, const std::vector<Bound>& bound, VkDescriptorSet blocks,
                          const DeepSamples& deep, SceneProgram program, QString* error) {
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (!slot.descriptors.allocate(pipelines_.deepSet(), &set, error)) {
            return false;
        }
        const VkDescriptorBufferInfo buffers[3] = {{deep.offsets->buffer, 0, VK_WHOLE_SIZE},
                                                   {(deep.samples ? deep.samples : deep.offsets)->buffer, 0, VK_WHOLE_SIZE},
                                                   {(deep.numbers ? deep.numbers : deep.offsets)->buffer, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.descriptorCount = 3;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = buffers;
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
        const VkPipelineLayout layout = pipelines_.deepLayout();
        vkCmdBindDescriptorSets(slot.command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &blocks, 0, nullptr);
        vkCmdBindDescriptorSets(slot.command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 2, 1, &set, 0, nullptr);
        const ScenePassKey pass = deepLayersPass();
        beginPass(slot.command, {pipelines_.renderPass(pass, error), deepTargets_.layers, frame.width, frame.height}, {});
        ScenePush numbered;
        numbered.layer = deep.numbers ? 1 : 0;
        push(slot.command, numbered);
        const bool counts = program == SceneProgram::DeepCount;
        const bool ok = draw(slot.command, frame, bound, pass, [program](const SceneDraw& surface) {
            return seesThrough(surface) ? std::optional(program) : std::nullopt;
        }, error) && painter_.draw(slot.command, drawn_, counts ? SceneProgram::DiscCount : SceneProgram::DiscFill, pass, {}, blocks, set, error) &&
                        painter_.draw(slot.command, drawn_, counts ? SceneProgram::VolumeCount : SceneProgram::VolumeFill, pass, {}, blocks, set, error);
        vkCmdEndRenderPass(slot.command);
        DeepCompositor::barrier(slot.command);
        return ok;
    }
    static bool seesThrough(const SceneDraw& surface) { return surface.catcher || surface.alpha == SurfaceAlpha::Blend; }

    static DeepCompositor::Rays raysOf(const SceneFrameData& frame) {
        Mat4 seen;
        std::copy(std::begin(frame.camera.viewProjection), std::end(frame.camera.viewProjection), seen.m.begin());
        const Mat4 back = inverted(seen);
        DeepCompositor::Rays rays;
        rays.eye = {frame.camera.cameraPosition[0], frame.camera.cameraPosition[1], frame.camera.cameraPosition[2]};
        const auto way = [&](float x, float y) {
            const Vec3 there = projectPoint(back, {(x + 0.5F) / static_cast<float>(frame.width) * 2.0F - 1.0F, (y + 0.5F) / static_cast<float>(frame.height) * 2.0F - 1.0F, 0.5F});
            const float distance = seen.at(3, 0) * there.x + seen.at(3, 1) * there.y + seen.at(3, 2) * there.z + seen.at(3, 3);
            return (there - rays.eye) * (1.0F / distance);
        };
        rays.first = way(0.0F, 0.0F);
        // Over the whole picture: a step is too small a difference.
        const auto across = static_cast<float>(frame.width);
        const auto down = static_cast<float>(frame.height);
        rays.right = (way(across, 0.0F) - rays.first) * (1.0F / across);
        rays.down = (way(0.0F, down) - rays.first) * (1.0F / down);
        return rays;
    }

    // `reach` as something to write, or to read.
    void turnReach(VkCommandBuffer command, bool writes) const {
        VkImageMemoryBarrier turn{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        turn.srcAccessMask = writes ? 0 : VK_ACCESS_SHADER_WRITE_BIT;
        turn.dstAccessMask = writes ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT;
        turn.oldLayout = writes ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
        turn.newLayout = writes ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        turn.srcQueueFamilyIndex = turn.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        turn.image = deepTargets_.reach.image;
        turn.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &turn);
    }

    // Every surface of a scene as samples: one submission counts them, the next
    // one writes them into a buffer of their size.
    bool renderSamples(const SceneRenderJob& job, bool numbers, DeepSamples* out, QString* error) {
        const SceneFrameData& frame = job.frame;
        if (!isValid(job, error) || !ensureDeepTargets(frame.width, frame.height, tapsOf(job.deepTaps), numbers, error)) {
            return false;
        }
        simulateAll(job);
        const auto readable = [&frame](const GpuImage& image) {
            return DeepCompositor::Picture{image.view, frame.width, frame.height, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        };
        DeepCompositor::Opaque opaque;
        opaque.color = readable(deepTargets_.color);
        opaque.distance = readable(deepTargets_.distance);
        opaque.numbers = deepTargets_.numbers ? readable(deepTargets_.numbers) : DeepCompositor::Picture{};
        opaque.taps = static_cast<int>(deepTargets_.taps);
        const auto prepare = [&](Slot& slot, std::vector<Bound>* bound, VkDescriptorSet* blocks) {
            if (!begin(slot, error)) {
                return false;
            }
            DeepCompositor::barrier(slot.command);
            return bindDraws(slot, job, bound, error) && ensureShadows(slot, frame, error) &&
                   painter_.prepare(stepsOf(slot), frame, simulated_, deepTargets_.reach.view, false, &drawn_, error) &&
                   writeBlocks(slot, job, blocks, error);
        };
        const auto count = [&](Slot& slot) {
            std::vector<Bound> bound;
            VkDescriptorSet blocks = VK_NULL_HANDLE;
            if (!prepare(slot, &bound, &blocks) || !ensureHost(slot.number, sizeof(std::uint32_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT, error)) {
                return false;
            }
            vkCmdBindDescriptorSets(slot.command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines_.meshLayout(), 0, 1, &blocks, 0, nullptr);
            if (!recordShadows(slot, job, bound, blocks, false, error)) {
                return false;
            }
            const ScenePassKey pass = deepSolidPass();
            beginPass(slot.command, {pipelines_.renderPass(pass, error), deepTargets_.solid, frame.width, frame.height},
                      std::vector<VkClearValue>(pass.layers != 0 ? 4 : 3));
            push(slot.command, {});
            const bool solid = draw(slot.command, frame, bound, pass, [](const SceneDraw& surface) {
                return seesThrough(surface) ? std::nullopt : std::optional(SceneProgram::DeepSolid);
            }, error) && painter_.draw(slot.command, drawn_, SceneProgram::SphereDeep, pass, {}, blocks, VK_NULL_HANDLE, error);
            vkCmdEndRenderPass(slot.command);
            const DeepCompositor::Recording to = recordingOf(slot);
            if (!solid || !deep_.begin(to, frame.width, frame.height, out, error)) {
                return false;
            }
            turnReach(slot.command, true);
            const bool reached = deep_.reach(to, *out, opaque, deepTargets_.reach.view, error);
            turnReach(slot.command, false);
            if (!reached || !recordDeepLayers(slot, frame, bound, blocks, *out, SceneProgram::DeepCount, error) ||
                !deep_.countOpaque(to, *out, opaque, error) || !deep_.sum(to, *out, true, error)) {
                return false;
            }
            const VkBufferCopy total{static_cast<VkDeviceSize>(out->pixels()) * sizeof(std::uint32_t), 0, sizeof(std::uint32_t)};
            vkCmdCopyBuffer(slot.command, out->offsets->buffer, slot.number.buffer, 1, &total);
            VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(slot.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
            return submit(slot, std::nullopt, error);
        };
        const auto fill = [&](Slot& slot) {
            std::vector<Bound> bound;
            VkDescriptorSet blocks = VK_NULL_HANDLE;
            const DeepCompositor::Recording to = recordingOf(slot);
            return prepare(slot, &bound, &blocks) && (!numbers || deep_.addNumbers(to, out, error)) &&
                   recordDeepLayers(slot, frame, bound, blocks, *out, SceneProgram::DeepFill, error) &&
                   deep_.finishScene(to, *out, opaque, raysOf(frame), error) && submit(slot, std::nullopt, error);
        };
        Slot* counting = acquireSlot(error);
        if (!counting || !count(*counting) || !wait(*counting, error)) {
            abandon(counting);
            return false;
        }
        out->most = *static_cast<const std::uint32_t*>(counting->number.mapped);
        out->samples = deepBuffers_.acquire(std::max<VkDeviceSize>(out->most, 1) * sizeof(DeepSample), error);
        Slot* filling = out->samples ? acquireSlot(error) : nullptr;
        if (!filling || !fill(*filling)) {
            abandon(filling);
            return false;
        }
        return true;
    }

    // A deep picture from memory. It is written where the GPU can copy it from in
    // one go; the buffer goes with the submission.
    // Files stay on the GPU while their picture is in memory and they are asked for:
    // a parameter behind them costs no second upload.
    bool samplesOf(Slot& slot, const std::shared_ptr<const DeepImage>& image, bool numbers, DeepSamples* out, QString* error) {
        numbers = numbers && !image->numbers.empty();
        const auto known = std::find_if(files_.begin(), files_.end(), [&image](const DeepFile& file) { return file.image.lock() == image; });
        if (known != files_.end() && (!numbers || known->samples.numbers)) {
            known->lastRender = statistics_.deepRenders;
            *out = known->samples;
            return true;
        }
        if (!upload(slot, *image, numbers, out, error)) {
            return false;
        }
        if (known != files_.end()) {
            files_.erase(known);
        }
        files_.push_back({image, *out, statistics_.deepRenders});
        return true;
    }
    void dropFiles() {
        constexpr std::uint64_t Unused = 4; // renders
        files_.erase(std::remove_if(files_.begin(), files_.end(), [this](const DeepFile& file) {
                         return file.image.expired() || statistics_.deepRenders - file.lastRender > Unused;
                     }), files_.end());
    }

    bool upload(Slot& slot, const DeepImage& image, bool numbers, DeepSamples* out, QString* error) {
        if (!image.isValid()) {
            *error = QObject::tr("The deep picture is damaged.");
            return false;
        }
        const VkDeviceSize offsets = image.offsets.size() * sizeof(std::uint32_t);
        const VkDeviceSize samples = image.samples.size() * sizeof(DeepSample);
        const VkDeviceSize along = numbers ? image.numbers.size() * sizeof(DeepNumbers) : 0;
        GpuBuffer staging;
        if (!deep_.begin(recordingOf(slot), image.width, image.height, out, error) ||
            !(out->samples = deepBuffers_.acquire(std::max<VkDeviceSize>(samples, 1), error)) ||
            (along > 0 && !(out->numbers = deepBuffers_.acquire(along, error))) ||
            !gpu_.createBuffer(offsets + std::max<VkDeviceSize>(samples + along, 4), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SceneGpu::HostMemory, &staging, error)) {
            return false;
        }
        std::memcpy(staging.mapped, image.offsets.data(), offsets);
        std::memcpy(static_cast<char*>(staging.mapped) + offsets, image.samples.data(), samples);
        const VkBufferCopy first{0, 0, offsets};
        const VkBufferCopy second{offsets, 0, samples};
        vkCmdCopyBuffer(slot.command, staging.buffer, out->offsets->buffer, 1, &first);
        if (samples > 0) {
            vkCmdCopyBuffer(slot.command, staging.buffer, out->samples->buffer, 1, &second);
        }
        if (along > 0) {
            std::memcpy(static_cast<char*>(staging.mapped) + offsets + samples, image.numbers.data(), along);
            const VkBufferCopy third{offsets + samples, 0, along};
            vkCmdCopyBuffer(slot.command, staging.buffer, out->numbers->buffer, 1, &third);
        }
        gpu_.retire(staging, slot.frame);
        DeepCompositor::barrier(slot.command);
        out->most = image.samples.size();
        return true;
    }

    bool recordSamples(Slot& slot, const DeepSamples& deep, bool numbers, QString* error) {
        const VkDeviceSize offsets = (static_cast<VkDeviceSize>(deep.pixels()) + 1) * sizeof(std::uint32_t);
        const VkDeviceSize samples = deep.most * sizeof(DeepSample);
        const VkDeviceSize along = numbers && deep.numbers ? deep.most * sizeof(DeepNumbers) : 0;
        if (!ensureHost(slot.readback, offsets + std::max<VkDeviceSize>(samples + along, 4), VK_BUFFER_USAGE_TRANSFER_DST_BIT, error,
                        VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) {
            return false;
        }
        const VkBufferCopy first{0, 0, offsets};
        const VkBufferCopy second{0, offsets, samples};
        vkCmdCopyBuffer(slot.command, deep.offsets->buffer, slot.readback.buffer, 1, &first);
        if (samples > 0) {
            vkCmdCopyBuffer(slot.command, deep.samples->buffer, slot.readback.buffer, 1, &second);
        }
        if (along > 0) {
            const VkBufferCopy third{0, offsets + samples, along};
            vkCmdCopyBuffer(slot.command, deep.numbers->buffer, slot.readback.buffer, 1, &third);
        }
        VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(slot.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0,
                             nullptr);
        return true;
    }
    // Without the samples that turned out to be nothing. `most`: room for samples before
    // the numbers, 0 = there are none.
    bool readSamples(Slot& slot, int width, int height, std::uint64_t most, DeepImage* out, QString* error) {
        if (!wait(slot, error)) {
            return false;
        }
        ++statistics_.readbacks;
        out->width = width;
        out->height = height;
        const std::size_t pixels = out->pixels();
        const auto* offsets = static_cast<const std::uint32_t*>(slot.readback.mapped);
        const auto* samples = reinterpret_cast<const DeepSample*>(offsets + pixels + 1);
        const auto* numbers = reinterpret_cast<const DeepNumbers*>(samples + most);
        out->offsets.resize(pixels + 1);
        out->samples.reserve(offsets[pixels]);
        out->numbers.reserve(most > 0 ? offsets[pixels] : 0);
        for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
            for (std::uint32_t i = offsets[pixel]; i < offsets[pixel + 1]; ++i) {
                if (samples[i].rgba[3] != 0) {
                    out->samples.push_back(samples[i]);
                    if (most > 0) {
                        out->numbers.push_back(numbers[i]);
                    }
                }
            }
            out->offsets[pixel + 1] = static_cast<std::uint32_t>(out->samples.size());
        }
        return true;
    }

    bool recordData(Slot& slot, const SceneRenderJob& job, const std::vector<Bound>& bound, VkDescriptorSet blocks,
                    const std::array<GpuImage, SceneLayerCount>& images, QString* error) {
        const SceneFrameData& frame = job.frame;
        const ScenePassKey key{ScenePass::Data, ScenePipelines::DataFormat, VK_SAMPLE_COUNT_1_BIT, dataLayers(job)};
        const VkRenderPass renderPass = pipelines_.renderPass(key, error);
        if (!renderPass) {
            return false;
        }
        // At least as large as every other attachment.
        if (!dataDepth_ || dataDepth_.width < frame.width || dataDepth_.height < frame.height) {
            GpuImageShape shape;
            shape.format = pipelines_.stencilFormat();
            shape.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            shape.width = std::max(frame.width, dataDepth_.width);
            shape.height = std::max(frame.height, dataDepth_.height);
            gpu_.retire(dataDepth_, frame_);
            if (!gpu_.createImage(shape, &dataDepth_, error)) {
                return false;
            }
        }
        std::vector<VkImageView> views;
        for (std::size_t layer = 1; layer <= ScenePipelines::DataLayers; ++layer) {
            if (images[layer]) {
                views.push_back(images[layer].view);
            }
        }
        const std::vector<VkClearValue> clears(views.size() + 1);
        views.push_back(dataDepth_.view);
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        if (!gpu_.createFramebuffer(renderPass, views, frame.width, frame.height, &framebuffer, error)) {
            return false;
        }
        const Pass pass{renderPass, framebuffer, frame.width, frame.height};
        gpu_.retire(framebuffer, slot.frame);

        // The centre of the pixel first, then where the picture has its samples
        // (the standard positions), for pixels that a surface covers in part.
        const bool primitive = frame.camera.counts[1] == static_cast<int>(Render3DOptions::Shading::Primitive);
        std::vector<std::array<float, 2>> positions{{0.0F, 0.0F}};
        if (!primitive && samples_ == VK_SAMPLE_COUNT_4_BIT) {
            positions.insert(positions.end(), {{-0.125F, -0.375F}, {0.375F, -0.125F}, {-0.375F, 0.125F}, {0.125F, 0.375F}});
        } else if (!primitive && samples_ == VK_SAMPLE_COUNT_2_BIT) {
            positions.insert(positions.end(), {{0.25F, 0.25F}, {-0.25F, -0.25F}});
        }
        // The picture's full-screen passes bound a set of another layout.
        vkCmdBindDescriptorSets(slot.command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines_.meshLayout(), 0, 1, &blocks, 0,
                                nullptr);
        beginPass(slot.command, pass, clears);
        bool ok = true;
        for (std::size_t i = 0; ok && i < positions.size(); ++i) {
            vkCmdSetStencilReference(slot.command, VK_STENCIL_FACE_FRONT_AND_BACK, 255U - static_cast<std::uint32_t>(i));
            ScenePush values;
            values.jitter[0] = -2.0F * positions[i][0] / static_cast<float>(frame.width);
            values.jitter[1] = -2.0F * positions[i][1] / static_cast<float>(frame.height);
            push(slot.command, values);
            ok = draw(slot.command, frame, bound, key, [](const SceneDraw&) { return std::optional(SceneProgram::Data); },
                      error) &&
                 painter_.draw(slot.command, drawn_, SceneProgram::SphereData, key, values, blocks, VK_NULL_HANDLE, error) &&
                 painter_.draw(slot.command, drawn_, SceneProgram::VolumeData, key, values, blocks, VK_NULL_HANDLE, error);
        }
        vkCmdEndRenderPass(slot.command);
        ++statistics_.dataPasses;
        return ok;
    }

    // 4x multisampling if every attachment offers it, read sample by sample in the
    // shaders; else 2x, else none.
    void chooseSamples() {
        const VkPhysicalDeviceLimits& limits = gpu_.context().limits();
        VkSampleCountFlags offered = gpu_.context().features().sampleRateShading ? ~0U : 0U;
        offered &= limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts &
                   limits.sampledImageColorSampleCounts & limits.sampledImageDepthSampleCounts;
        const auto check = [&](VkFormat format, VkImageUsageFlags usage) {
            VkImageFormatProperties properties{};
            const VkResult result = vkGetPhysicalDeviceImageFormatProperties(
                gpu_.context().physicalDevice(), format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                usage | VK_IMAGE_USAGE_SAMPLED_BIT, 0, &properties);
            offered &= result == VK_SUCCESS ? properties.sampleCounts : 0U;
        };
        check(VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        check(fullFormat_, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        check(ScenePipelines::DepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        samples_ = (offered & VK_SAMPLE_COUNT_4_BIT)   ? VK_SAMPLE_COUNT_4_BIT
                   : (offered & VK_SAMPLE_COUNT_2_BIT) ? VK_SAMPLE_COUNT_2_BIT
                                                       : VK_SAMPLE_COUNT_1_BIT;
    }

    static constexpr ScenePassKey ShadowPass{ScenePass::Shadow, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT, 0};

    SceneGpu gpu_;
    const VkDevice device_;
    const VulkanContext::Queue queue_;
    ScenePipelines pipelines_;
    SceneImagePool pool_;
    SceneMeshCache meshes_;
    SceneTextureCache textures_;
    DeepBufferPool deepBuffers_;
    DeepCompositor deep_;
    struct DeepFile {
        std::weak_ptr<const DeepImage> image;
        DeepSamples samples;
        std::uint64_t lastRender = 0; // Statistics::deepRenders
    };
    std::vector<DeepFile> files_; // after the pool their buffers go back to
    static constexpr std::uint64_t KeptScratch = 48; // submissions without a volume
    SimulationSolver solver_;
    SimulationStates states_;
    SimulationPainter painter_;
    SimulationMatters matters_{gpu_};
    std::mutex matterMutex_; // whoever lets go of one has not got mutex_
    std::vector<SimulationMatter> oldMatter_;
    SimulationReader reader_;
    static constexpr std::int32_t StepsAtOnce = 2;
    std::mutex meshMutex_; // of meshes(): before mutex_
    LiquidMesher mesher_;
    GpuBuffer bent_; // the state of what bends, for the CPU
    bool meshing_ = false;
    // Of the frame being recorded: by SceneFrameData::simulations, and what is drawn.
    std::vector<const SimulationState*> simulated_;
    SimulationPainter::Drawn drawn_;
    QString simulationError_;
    mutable std::mutex mutex_;
    VkFormat fullFormat_ = VK_FORMAT_UNDEFINED; // of Precision::Float
    VkSampleCountFlagBits samples_ = VK_SAMPLE_COUNT_1_BIT;
    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    std::array<std::unique_ptr<Slot>, SlotCount + 1> slots_; // a ring, and that of meshes()
    std::uint32_t nextSlot_ = 0;
    Slot* previewSlot_ = nullptr; // the preview awaiting finishPreview()
    bool previewWhole_ = true;
    std::uint64_t frame_ = 0;     // number of the last submission
    std::uint64_t finished_ = 0;  // up to which all are done
    double gpuMs_ = 0.0; // of all renders whose fence was seen
    GpuTimer timer_;
    std::map<std::pair<VkFormat, VkSampleCountFlagBits>, Attachments> attachments_;
    FragmentLists lists_;
    std::uint64_t fragmentBudget_ = 0; // 0 = a share of what is free
    GpuImage dataDepth_;
    DeepTargets deepTargets_;
    ShadowMaps lamps_; // SceneFrameData::shadows
    ShadowMaps dome_;  // of the environment
    SeenPicture seen_;
    VkImageView environmentView_ = VK_NULL_HANDLE; // of the frame being recorded
    GpuBuffer zeros_; // for what a draw does not have: tangents, lists
    GpuBuffer overlayBuffer_;
    std::vector<float> overlayLines_;
    std::uint32_t overlayVertices_ = 0;
    bool overlayDirty_ = true;
    Statistics statistics_;
};

std::unique_ptr<VulkanSceneRenderer> VulkanSceneRenderer::create(std::shared_ptr<VulkanContext> context, QString* error,
                                                                 VulkanContext::Queue queue) {
    if (!context) {
        *error = QObject::tr("No Vulkan device for the 3D renderer.");
        return nullptr;
    }
    auto impl = std::make_shared<Impl>(std::move(context), queue);
    if (!impl->initialize(error)) {
        return nullptr;
    }
    return std::unique_ptr<VulkanSceneRenderer>(new VulkanSceneRenderer(std::move(impl)));
}

VulkanSceneRenderer::VulkanSceneRenderer(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
VulkanSceneRenderer::~VulkanSceneRenderer() { impl_->close(); }

void VulkanSceneRenderer::setOverlay(const ViewportOverlaySettings& settings) {
    impl_->setOverlay(settings);
}

bool VulkanSceneRenderer::renderToDevice(const SceneRenderJob& job, SceneLayerImages* images, QString* error) {
    return impl_->renderToDevice(job, images, error);
}

bool VulkanSceneRenderer::composeDeep(const SceneDeepJob& job, SceneDeepResult* result, QString* error) {
    return impl_->composeDeep(job, result, error);
}

std::shared_ptr<const SimulationMatter> VulkanSceneRenderer::matter(const SceneRenderJob& job, QString* error) { return impl_->matter(job, error); }

bool VulkanSceneRenderer::render(const SceneRenderJob& job, SceneLayer layer, QImage* image, QString* error) {
    SceneRenderJob one = job;
    one.layers = sceneLayerBit(layer);
    SceneLayerImages images;
    if (!impl_->renderToDevice(one, &images, error)) {
        return false;
    }
    *image = images[static_cast<std::size_t>(layer)]->readback(error);
    return !image->isNull();
}

std::shared_ptr<const DeviceImage> VulkanSceneRenderer::texture(const ScenePicture& picture, QString* error) { return impl_->texture(picture, error); }

bool VulkanSceneRenderer::beginPreview(const SceneRenderJob& job, QString* error) {
    return impl_->beginPreview(job, error);
}

bool VulkanSceneRenderer::finishPreview(QImage* image, QString* error) {
    return impl_->finishPreview(image, error);
}

bool VulkanSceneRenderer::simulate(const SimulationRecipe& recipe, SimulationSource& source, const std::vector<ScenePicture>& pictures,
                                   SimulationFrame* out, QString* error) {
    return impl_->simulate(recipe, source, pictures, out, error);
}
SimulationMeshesHandle VulkanSceneRenderer::meshes(const SimulationRecipe& recipe, SimulationSource& source, const std::vector<ScenePicture>& pictures,
                                                 std::uint64_t content, const std::function<bool()>& goesOn, QString* error) {
    return impl_->meshes(recipe, source, pictures, content, goesOn, error);
}
bool VulkanSceneRenderer::meet(const SimulationRecipe& recipe, SimulationSource& source, const std::vector<ScenePicture>& pictures, const std::function<bool()>& goesOn,
                               QString* error) {
    return impl_->meet(recipe, source, pictures, goesOn, error);
}
QString VulkanSceneRenderer::simulationError() const { return impl_->simulationError(); }
void VulkanSceneRenderer::setParticleBudget(const ParticlePager::Budget& budget) { impl_->setParticleBudget(budget); }

VulkanSceneRenderer::Statistics VulkanSceneRenderer::statistics() const {
    return impl_->statistics();
}

void VulkanSceneRenderer::setFragmentBudget(std::uint64_t bytes) { impl_->setFragmentBudget(bytes); }

bool VulkanSceneRenderer::isLost() const { return impl_->isLost(); }
std::shared_ptr<SimulationStates::Saved> VulkanSceneRenderer::takeSimulations() { return impl_->takeSimulations(); }
void VulkanSceneRenderer::adoptSimulations(std::shared_ptr<SimulationStates::Saved> saved) { impl_->adoptSimulations(std::move(saved)); }

bool VulkanSceneRenderer::previewIsWhole() const { return impl_->previewIsWhole(); }

void VulkanSceneRenderer::setFieldsShared(bool always) { impl_->setFieldsShared(always); }
void VulkanSceneRenderer::setMostForSplats(std::uint64_t bytes) { impl_->setMostForSplats(bytes); }

void VulkanSceneRenderer::setMeshBudget(std::uint64_t bytes) {
    impl_->setMeshBudget(bytes);
}
