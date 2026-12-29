#include "PathRender.h"

#include "backend/RenderCore/Deep/DeepCompositor.h"
#include "backend/RenderCore/Frames/DeviceImageVulkan.h"
#include "backend/RenderCore/Frames/DeviceReadback.h"
#include "backend/RenderCore/Scene3D/HalfFloat.h"
#include "backend/RenderCore/Volumes/VolumeBricks.h"
#include "backend/Scene3D/Model/Hash64.h"

#include <QObject>

#include <algorithm>
#include <thread>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <map>
#include <mutex>
#include <tuple>

namespace {

using Program = PathPipelines::Program;
using Resource = PathPipelines::Resource;

// Shaders/PathTracing/blocks.glsl.
struct PathBlock {
    float cameraWorld[16];
    float lens[4];
    float background[4];
    std::int32_t counts[4];
    std::int32_t sky[4];
    float limits[4];
};
static_assert(sizeof(PathBlock) == 144, "std140 layout of Path");
struct SlicePush {
    std::int32_t first[2];
    std::int32_t size[2];
    std::int32_t sample;
    std::int32_t samples;
    std::int32_t moments;
};
struct FilterPush {
    std::int32_t size[2];
    std::int32_t samples;
    std::int32_t step;
    std::int32_t plain;
    std::int32_t catches;
};
struct MostPush { // Shaders/volume_most.comp
    std::int32_t size[4];
    float moved[4];
};
struct ReliefPush {
    float relief[4];
    std::int32_t points;
    std::int32_t isDistance;
};

// Bits of a body (Shaders/PathTracing/rays.glsl).
constexpr std::uint32_t SeenByAll = 1;
constexpr std::uint32_t CastsShadows = 2;
constexpr std::uint32_t SeenByCamera = 4;
constexpr std::uint32_t Glows = 8;

constexpr VkDeviceSize SumBytes = 48;
constexpr VkDeviceSize LightBytes = 8;
constexpr int SkyLevels = 9; // lights.glsl
constexpr VkDeviceSize SkyFloats = ((VkDeviceSize(1) << (2 * (SkyLevels + 1))) - 1) / 3;
constexpr int FilterSteps = 5;
constexpr double FirstRate = 4000.0; // samples a millisecond before anything was measured
constexpr std::uint64_t MostMadeBytes = std::uint64_t(256) << 20;
constexpr int BandRows = 64; // whose rate is known together
constexpr int TileRows = 8;
constexpr int TileColumns = 64;
constexpr int MostRefusals = 5;

std::uint32_t groups(int size, int of) { return static_cast<std::uint32_t>((size + of - 1) / of); }

bool canBeMet(const LightRecord& light) { // as lights.glsl
    const bool area = static_cast<int>(light.position[3]) == static_cast<int>(LightKind::Area);
    return light.reach[1] > 0.5F && (area || (static_cast<int>(light.shadow[1]) != 0 && light.shadow[3] > 0.0F));
}
std::uint32_t indicesOf(const SceneDraw& draw) { return draw.indices > 0 ? draw.indices : static_cast<std::uint32_t>(draw.mesh->indices.size()); }

} // namespace

struct PathRender::Output {
    Output(std::shared_ptr<VulkanContext> context, VulkanContext::Queue on) : gpu(std::move(context)), queue(on), pool(gpu) {}
    ~Output() { gpu.context().waitIdle(); } // a reader may still be at the last picture

    SceneGpu gpu;
    const VulkanContext::Queue queue;
    SceneImagePool pool;
};

// A picture that was handed out; goes back to the pool with its last reader.
class PathRender::Result final : public DeviceImage {
public:
    Result(std::shared_ptr<Output> owner, const GpuImage& image) : owner_(std::move(owner)), image_(image) {}
    ~Result() override { owner_->pool.retire(image_); }
    Result(const Result&) = delete;
    Result& operator=(const Result&) = delete;

    std::uint64_t imageHandle() const noexcept override { return DeviceImageVulkan::toValue(image_.image); }
    std::uint64_t viewHandle() const noexcept override { return DeviceImageVulkan::toValue(image_.view); }
    std::uint64_t deviceHandle() const noexcept override { return DeviceImageVulkan::deviceValue(owner_->gpu.device()); }
    QSize size() const noexcept override { return {image_.width, image_.height}; }
    int bitsPerChannel() const noexcept override { return image_.format == VK_FORMAT_R16G16B16A16_SFLOAT ? 16 : 32; }
    std::uint64_t byteSize() const noexcept override { return image_.bytes; }
    QImage readback(QString* error) const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!pixels_.isNull()) {
            return pixels_;
        }
        const std::shared_ptr<VulkanContext>& context = owner_->gpu.sharedContext();
        VulkanHostFramePool pool(context);
        QString failure;
        const std::shared_ptr<FrameBufferBlock> block = DeviceReadback(context, owner_->queue).read(*this, pool, &failure);
        QImage made = block ? QImage(size(), QImage::Format_RGBA32FPx4) : QImage();
        if (made.isNull()) {
            if (error) {
                *error = failure.isEmpty() ? QObject::tr("Out of memory for the 3D render.") : failure;
            }
            return made;
        }
        const std::size_t row = static_cast<std::size_t>(image_.width) * 4;
        for (int y = 0; y < image_.height; ++y) {
            auto* to = reinterpret_cast<float*>(made.scanLine(y));
            const std::size_t first = row * static_cast<std::size_t>(y);
            if (bitsPerChannel() == 16) {
                const auto* from = reinterpret_cast<const std::uint16_t*>(block->data) + first;
                std::transform(from, from + row, to, halfToFloat);
            } else {
                std::memcpy(to, reinterpret_cast<const float*>(block->data) + first, row * sizeof(float));
            }
        }
        return pixels_ = made;
    }

private:
    std::shared_ptr<Output> owner_;
    GpuImage image_;
    mutable std::mutex mutex_;
    mutable QImage pixels_;
};

std::unique_ptr<PathRender> PathRender::create(std::shared_ptr<VulkanContext> context, VulkanContext::Queue queue, bool byGpu, QString* error) {
    std::unique_ptr<PathRender> made(new PathRender(std::make_shared<Output>(std::move(context), queue), queue, byGpu));
    return made->initialize(error) ? std::move(made) : nullptr;
}

PathRender::PathRender(std::shared_ptr<Output> output, VulkanContext::Queue queue, bool byGpu)
    : output_(std::move(output)), gpu_(output_->gpu), queue_(queue), filters_(gpu_), descriptors_(gpu_), textures_(gpu_, filters_),
      meshes_(gpu_, RayStructures::meshUsage(byGpu && gpu_.context().hasRayQueries())), structures_(gpu_, byGpu), pipelines_(gpu_, structures_.isByGpu()) {}

PathRender::~PathRender() {
    end();
    gpu_.destroy(skyTree_);
    if (inGrid_) {
        vkDestroySampler(gpu_.device(), inGrid_, nullptr);
    }
    if (fence_) {
        vkDestroyFence(gpu_.device(), fence_, nullptr);
    }
    if (pool_) {
        vkDestroyCommandPool(gpu_.device(), pool_, nullptr);
    }
}

bool PathRender::initialize(QString* error) {
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex = gpu_.context().queueFamily();
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (!filters_.initialize(error) || !pipelines_.initialize(error) ||
        !SceneGpu::check(vkCreateCommandPool(gpu_.device(), &pool, nullptr, &pool_), "vkCreateCommandPool", error)) {
        return false;
    }
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (!SceneGpu::check(vkCreateSampler(gpu_.device(), &sampler, nullptr, &inGrid_), "vkCreateSampler", error)) {
        return false;
    }
    VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    info.commandPool = pool_;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = 1;
    const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return SceneGpu::check(vkAllocateCommandBuffers(gpu_.device(), &info, &command_), "vkAllocateCommandBuffers", error) &&
           SceneGpu::check(vkCreateFence(gpu_.device(), &fence, nullptr, &fence_), "vkCreateFence", error);
}

// --- submissions ------------------------------------------------------------------

bool PathRender::open(QString* error) {
    ++frame_;
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    open_ = SceneGpu::check(vkBeginCommandBuffer(command_, &info), "vkBeginCommandBuffer", error);
    if (open_) {
        DeepCompositor::barrier(command_); // pictures of others come from submissions before
    }
    return open_;
}

bool PathRender::submit(QString* error, double* milliseconds) {
    DeepCompositor::barrier(command_);
    open_ = false;
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1;
    info.pCommandBuffers = &command_;
    const auto start = std::chrono::steady_clock::now();
    if (!SceneGpu::check(vkEndCommandBuffer(command_), "vkEndCommandBuffer", error)) {
        return false;
    }
    const VkResult taken = milliseconds && refusals_ > 0 ? (--refusals_, VK_ERROR_OUT_OF_DEVICE_MEMORY) : gpu_.context().submit(queue_, info, fence_);
    refused_ = taken == VK_ERROR_OUT_OF_DEVICE_MEMORY || taken == VK_ERROR_OUT_OF_HOST_MEMORY;
    if (!SceneGpu::check(taken, "vkQueueSubmit", error)) {
        return false;
    }
    const bool ok = SceneGpu::check(gpu_.context().wait(fence_), "vkWaitForFences", error);
    vkResetFences(gpu_.device(), 1, &fence_);
    if (milliseconds) {
        *milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    descriptors_.reset();
    gpu_.collect(frame_);
    return ok;
}

// --- the scene --------------------------------------------------------------------

MeshHandle PathRender::kept(std::uint64_t identity) {
    const auto found = std::find_if(made_.begin(), made_.end(), [identity](const Made& each) { return each.identity == identity; });
    if (found == made_.end()) {
        return nullptr;
    }
    found->lastUsed = job_;
    return found->mesh;
}

void PathRender::keep(std::uint64_t identity, MeshHandle mesh) { made_.push_back({identity, std::move(mesh), job_}); }

// By their size, not their number: a sea takes hundreds of MB and has another shape in every picture.
void PathRender::forgetMeshes() {
    std::uint64_t bytes = 0;
    for (const Made& each : made_) {
        bytes += SceneMeshCache::bytesOf(*each.mesh);
    }
    while (bytes > MostMadeBytes) {
        const auto oldest = std::min_element(made_.begin(), made_.end(), [](const Made& a, const Made& b) { return a.lastUsed < b.lastUsed; });
        bytes -= SceneMeshCache::bytesOf(*oldest->mesh);
        made_.erase(oldest);
    }
}

bool PathRender::pictureOf(const PathJob& job, std::int32_t row, bool precise, VkImageView* out, QString* error) {
    const ScenePicture* picture = row >= 0 && static_cast<std::size_t>(row) < job.pictures.size() ? &job.pictures[static_cast<std::size_t>(row)] : nullptr;
    if (!picture || !picture->image) {
        *out = row < 0 ? textures_.white() : textures_.transparent();
        return true;
    }
    if (!DeviceImageVulkan::usableOn(*picture->image, gpu_.device())) {
        *error = QObject::tr("A picture of the 3D scene lies on another GPU.");
        return false;
    }
    return textures_.prepare(command_, descriptors_, frame_, *picture, precise, out, error);
}

// The mesh of a card as its depth map moves it, from the GPU.
MeshHandle PathRender::displaced(const SceneFrameData& frame, std::size_t index, const PathJob& job, QString* error) {
    const DrawRecord& draw = frame.draws[index];
    const SceneDraw& surface = frame.surfaces[index];
    const std::int32_t row = surface.pictures[DepthMapPicture];
    const MeshData& mesh = *surface.mesh;
    Hasher64 hasher(mesh.contentHash);
    hasher.add(row >= 0 && static_cast<std::size_t>(row) < job.pictures.size() ? job.pictures[static_cast<std::size_t>(row)].identity : std::uint64_t(0));
    hasher.add(draw.relief);
    hasher.add(draw.bits & DrawRecord::DepthDistance);
    const std::uint64_t identity = hasher.value();
    if (MeshHandle known = kept(identity)) {
        return known;
    }
    const std::size_t points = mesh.vertexCount();
    const VkDeviceSize third = points * 12;
    GpuBuffer values;
    GpuBuffer uvs;
    VkImageView depth = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    MeshHandle result;
    if (gpu_.createBuffer(2 * third, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, SceneGpu::HostMemory, &values, error, VK_MEMORY_PROPERTY_HOST_CACHED_BIT) &&
        gpu_.createBuffer(points * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, SceneGpu::HostMemory, &uvs, error) && open(error) &&
        textures_.prepareBlanks(command_, frame_, error) && pictureOf(job, row, true, &depth, error) &&
        pipelines_.bind(Program::Relief, {Resource::sampled(depth, filters_.smooth()), Resource::storage(values.buffer), Resource::storage(uvs.buffer)}, &set, error)) {
        std::memcpy(values.mapped, mesh.positions.data(), third);
        std::memcpy(uvs.mapped, mesh.uvs.data(), points * 8);
        ReliefPush push{};
        std::copy(std::begin(draw.relief), std::end(draw.relief), push.relief);
        push.points = static_cast<std::int32_t>(points);
        push.isDistance = (draw.bits & DrawRecord::DepthDistance) != 0 ? 1 : 0;
        DeepCompositor::barrier(command_);
        if (pipelines_.run(command_, Program::Relief, {set}, &push, sizeof push, groups(push.points, 64), 1, error) && submit(error)) {
            auto moved = std::make_shared<MeshData>(mesh);
            const auto* from = static_cast<const float*>(values.mapped);
            moved->positions.assign(from, from + points * 3);
            moved->normals.assign(from + points * 3, from + points * 6);
            moved->finalize();
            moved->contentHash = identity;
            result = moved;
            keep(identity, result);
        }
    }
    gpu_.destroy(values);
    gpu_.destroy(uvs);
    return result;
}

// A moving mesh lies on the GPU once for every place it has within the shutter. Of a very large one, a sea
// say, that would be more than there is: moments next to each other share a place, the middle one's. How
// many it has depends on the GPU and the mesh alone, so it is the same in every picture.
std::size_t PathRender::placeOf(const MeshData& mesh, std::size_t moment, std::size_t moments) const {
    constexpr std::uint64_t WithStructures = 3; // times what the mesh takes
    const std::uint64_t places = std::max<std::uint64_t>(gpu_.context().deviceMemory() / 8 / std::max<std::uint64_t>(SceneMeshCache::bytesOf(mesh) * WithStructures, 1), 2);
    if (places >= moments) {
        return moment;
    }
    const auto share = static_cast<std::size_t>(places);
    return (moment * share / moments * 2 + 1) * moments / (share * 2);
}

// The mesh of every draw as rays meet it.
bool PathRender::shapes(const PathJob& job, QString* error) {
    shapes_.clear();
    for (std::size_t m = 0; m < job.moments.size(); ++m) {
        const SceneFrameData& frame = job.moments[m];
        std::vector<MeshHandle>& row = shapes_.emplace_back();
        for (std::size_t i = 0; i < frame.draws.size(); ++i) {
            const SceneDraw& surface = frame.surfaces[i];
            MeshHandle mesh = surface.mesh;
            const float later = surface.nextMesh ? job.moments[placeOf(*mesh, m, job.moments.size())].draws[i].relief[3] : 0.0F;
            if (later != 0.0F) {
                Hasher64 hasher(mesh->contentHash);
                hasher.add(surface.nextMesh->contentHash);
                hasher.add(later);
                mesh = kept(hasher.value());
                if (!mesh) {
                    mesh = meshBetween(*surface.mesh, *surface.nextMesh, later);
                    keep(hasher.value(), mesh);
                }
            } else if ((frame.draws[i].flags[2] & (1 << DepthMapPicture)) != 0) {
                mesh = displaced(frame, i, job, error);
            }
            if (!mesh) {
                return false;
            }
            row.push_back(std::move(mesh));
        }
    }
    return true;
}

bool PathRender::sky(const PathJob& job, QString* error) {
    const std::int32_t row = job.moments.front().environmentPicture;
    if (!skyTree_.buffer && !gpu_.createBuffer(SkyFloats * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &skyTree_, error)) {
        return false;
    }
    const std::uint64_t identity = row >= 0 && static_cast<std::size_t>(row) < job.pictures.size() ? job.pictures[static_cast<std::size_t>(row)].identity : 0;
    if (row < 0 || (identity != 0 && identity == skyIdentity_)) {
        return true;
    }
    skyIdentity_ = 0;
    VkImageView view = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!pictureOf(job, row, false, &view, error) ||
        !pipelines_.bind(Program::Sky, {Resource::sampled(view, filters_.environment()), Resource::storage(skyTree_.buffer)}, &set, error)) {
        return false;
    }
    for (int level = SkyLevels; level >= 0; --level) {
        const std::int32_t push[2] = {level, SkyLevels};
        DeepCompositor::barrier(command_);
        if (!pipelines_.run(command_, Program::Sky, {set}, push, sizeof push, groups(1 << level, 8), groups(1 << level, 8), error)) {
            return false;
        }
    }
    skyIdentity_ = identity;
    return true;
}

bool PathRender::crowds(const PathJob& job, QString* error) {
    if (!job.matter || job.matter->crowds.empty()) {
        return true;
    }
    std::vector<GpuBuffer> seen(job.matter->crowds.size());
    bool ok = true;
    if (!structures_.isByGpu()) { // the CPU builds the trees
        ok = open(error);
        for (std::size_t i = 0; ok && i < seen.size(); ++i) {
            const GpuBuffer& boxes = job.matter->crowds[i].boxes;
            ok = gpu_.createBuffer(boxes.size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &seen[i], error, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
            const VkBufferCopy all{0, 0, boxes.size};
            if (ok) {
                vkCmdCopyBuffer(command_, boxes.buffer, seen[i].buffer, 1, &all);
            }
        }
        ok = ok && submit(error);
    }
    ok = ok && (open_ || open(error));
    for (std::size_t i = 0; ok && i < seen.size(); ++i) {
        const SimulationMatter::Crowd& crowd = job.matter->crowds[i];
        ok = structures_.crowd(command_, frame_, crowd.boxes, crowd.count, static_cast<const float*>(seen[i].mapped), &crowds_.emplace_back(), error);
    }
    ok = ok && submit(error);
    for (GpuBuffer& buffer : seen) {
        gpu_.destroy(buffer);
    }
    return ok;
}

bool PathRender::mostOf(const SimulationMatter::Volume& volume, const float (&moved)[4], GpuImage* out, QString* error) {
    GpuImageShape shape;
    shape.format = VolumeBricks::FieldFormat;
    shape.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    shape.width = volume.table.width;
    shape.height = volume.table.height;
    shape.depth = volume.table.depth;
    if (!gpu_.createImage(shape, out, error)) {
        return false;
    }
    most_.push_back(*out);
    VolumeBricks::makeReady(command_, {out->image});
    const auto field = [this](const GpuImage& image) { return Resource::sampled(image.view, inGrid_, VK_IMAGE_LAYOUT_GENERAL); };
    const bool flows = static_cast<bool>(volume.velocity);
    VkDescriptorSet set = VK_NULL_HANDLE;
    MostPush push{};
    std::copy(volume.grid.size, volume.grid.size + 3, push.size);
    std::copy(std::begin(moved), std::end(moved), push.moved);
    return pipelines_.bind(Program::Most, {field(volume.table), field(volume.scalars), field(flows ? volume.velocityTable : volume.table),
                                           field(flows ? volume.velocity : volume.scalars), Resource::written(out->view)}, &set, error) &&
           pipelines_.run(command_, Program::Most, {set}, &push, sizeof push, groups(shape.width, 4), groups(shape.height, 4), error, groups(shape.depth, 4));
}

// Some at a time: what copies and builds them needs as much memory again and goes back after each part.
bool PathRender::shapesOf(std::vector<RayStructures::Request>& requests, std::vector<const GpuMesh*>* meshes, std::vector<const RayShape*>* shapes, QString* error) {
    constexpr std::uint64_t Part = std::uint64_t(256) << 20;
    for (std::size_t next = 0; next < requests.size();) {
        std::vector<const MeshData*> wanted;
        const std::size_t first = next;
        for (std::uint64_t bytes = 0; next < requests.size() && (wanted.empty() || bytes < Part); ++next) {
            const MeshData& mesh = *requests[next].mesh;
            bytes += meshes_.has(mesh) ? 0 : SceneMeshCache::bytesOf(mesh);
            wanted.push_back(&mesh);
        }
        std::vector<const GpuMesh*> here;
        std::vector<const RayShape*> made;
        if (!meshes_.prepare(command_, frame_, wanted, &here, error)) {
            return false;
        }
        for (std::size_t i = 0; i < here.size(); ++i) {
            requests[first + i].gpu = here[i];
        }
        if (!structures_.shapes(command_, frame_, {requests.begin() + static_cast<std::ptrdiff_t>(first), requests.begin() + static_cast<std::ptrdiff_t>(next)}, &made, error)) {
            return false;
        }
        meshes->insert(meshes->end(), here.begin(), here.end());
        shapes->insert(shapes->end(), made.begin(), made.end());
        if (structures_.canCompact()) {
            if (!submit(error) || !open(error) || !structures_.compact(command_, error) || !submit(error)) {
                return false;
            }
            structures_.settle();
            if (!open(error)) {
                return false;
            }
        }
    }
    return true;
}

bool PathRender::scene(const PathJob& job, QString* error) {
    // Pictures: white, transparent, then those of the scene.
    std::vector<VkImageView> views{textures_.white(), textures_.transparent()};
    std::map<std::int32_t, std::int32_t> viewOf;
    const auto pictureRow = [&](std::int32_t row, std::int32_t* out) {
        const auto [entry, isNew] = viewOf.try_emplace(row, static_cast<std::int32_t>(views.size()));
        if (isNew) {
            VkImageView view = VK_NULL_HANDLE;
            if (!pictureOf(job, row, false, &view, error)) {
                return false;
            }
            views.push_back(view);
        }
        *out = entry->second;
        return true;
    };
    // Meshes, and the shapes of the draws of all moments.
    std::vector<RayStructures::Request> requests;
    std::map<std::tuple<std::uint64_t, std::uint32_t, std::uint32_t>, std::size_t> requestOf;
    std::vector<std::vector<std::size_t>> requestRows;
    std::vector<std::size_t> meshRows;
    for (std::size_t m = 0; m < job.moments.size(); ++m) {
        std::vector<std::size_t>& rows = requestRows.emplace_back();
        for (std::size_t i = 0; i < shapes_[m].size(); ++i) {
            const SceneDraw& surface = job.moments[m].surfaces[i];
            const MeshData* mesh = shapes_[m][i].get();
            const std::uint32_t count = indicesOf(surface) / 3 * 3;
            const auto [entry, isNew] = requestOf.try_emplace(std::make_tuple(mesh->contentHash, surface.firstIndex, count), requests.size());
            if (isNew) {
                requests.push_back({mesh, nullptr, surface.firstIndex, count});
            }
            rows.push_back(entry->second);
        }
    }
    std::vector<const GpuMesh*> meshes;
    std::vector<const RayShape*> shapes;
    if (!shapesOf(requests, &meshes, &shapes, error)) {
        return false;
    }
    std::vector<VkBuffer> buffers;
    std::map<VkBuffer, std::int32_t> bufferOf;
    const auto bufferRow = [&](VkBuffer buffer) {
        const auto [entry, isNew] = bufferOf.try_emplace(buffer, static_cast<std::int32_t>(buffers.size()));
        if (isNew) {
            buffers.push_back(buffer);
        }
        return entry->second;
    };
    // The blocks of every moment, one after the other.
    const VkPhysicalDeviceLimits& limits = gpu_.context().limits();
    const VkDeviceSize alignment = std::max({limits.minUniformBufferOffsetAlignment, limits.minStorageBufferOffsetAlignment, VkDeviceSize(16)});
    std::vector<unsigned char> bytes;
    const auto put = [&](const void* data, std::size_t size, std::size_t least) {
        const Block block{bytes.size(), std::max(size, least)};
        bytes.resize((bytes.size() + block.bytes + alignment - 1) / alignment * alignment);
        if (size > 0) {
            std::memcpy(bytes.data() + block.offset, data, size);
        }
        return block;
    };
    constexpr std::size_t Blocks = 11;
    static const SimulationMatter Nothing;
    const SimulationMatter& matter = job.matter ? *job.matter : Nothing;
    std::vector<std::vector<VkImageView>> fields; // by moment
    std::vector<std::array<Block, Blocks>> ranges;
    catches_ = false;
    for (std::size_t m = 0; m < job.moments.size(); ++m) {
        const SceneFrameData& frame = job.moments[m];
        std::vector<const MeshData*> seen;
        for (const MeshHandle& mesh : shapes_[m]) {
            seen.push_back(mesh.get());
        }
        PathEmitters emitters = pathEmittersOf(frame, seen);
        std::vector<PathDraw> draws;
        std::vector<RayStructures::Body> bodies;
        bool catches = false;
        for (std::size_t i = 0; i < frame.draws.size(); ++i) {
            const DrawRecord& record = frame.draws[i];
            const SceneDraw& surface = frame.surfaces[i];
            const std::size_t request = requestRows[m][i];
            const GpuMesh& mesh = *meshes[request];
            PathDraw draw;
            draw.mesh = bufferRow(mesh.buffer.buffer);
            draw.normals = static_cast<std::uint32_t>(mesh.normals / 4);
            draw.uvs = static_cast<std::uint32_t>(mesh.uvs / 4);
            draw.tangents = mesh.hasTangents ? static_cast<std::uint32_t>(mesh.tangents / 4) : PathDraw::None;
            draw.indices = static_cast<std::uint32_t>(mesh.indices / 4) + surface.firstIndex;
            for (std::size_t slot = 0; slot < draw.pictures.size(); ++slot) {
                if (surface.pictures[slot] >= 0 && !pictureRow(surface.pictures[slot], &draw.pictures[slot])) {
                    return false;
                }
            }
            draw.pictures[0] = record.flags[3] >= 0 ? std::max(draw.pictures[0], 0) : draw.pictures[0]; // projections always read one
            draw.emitter = emitters.byDraw[i];
            draw.clamps = surface.clampsPictures ? 1 : 0;
            draws.push_back(draw);
            catches = catches || surface.catcher;
            if (requests[request].indices == 0) {
                continue;
            }
            RayStructures::Body body;
            body.shape = shapes[request];
            body.tree = structures_.isByGpu() ? 0 : bufferRow(body.shape->buffer.buffer);
            body.draw = static_cast<std::uint32_t>(i);
            body.mask = (surface.catcher ? SeenByCamera : SeenByAll) | (surface.castsShadows && !surface.catcher ? CastsShadows : 0U);
            const bool glass = record.glass[0] > 0.0F && record.flags[0] == static_cast<std::int32_t>(SurfaceShading::Pbr);
            body.opaque = surface.alpha == SurfaceAlpha::Opaque && !glass;
            body.culling = surface.culling;
            if ((record.bits & DrawRecord::Mirrored) != 0 && surface.culling != CullingMode::DoubleSided) {
                body.culling = surface.culling == CullingMode::Backface ? CullingMode::Frontface : CullingMode::Backface; // as it was made
            }
            // Glass has two sides: light leaves through the other one.
            body.culling = glass ? CullingMode::DoubleSided : body.culling;
            std::copy(std::begin(record.model), std::end(record.model), body.model.m.begin());
            body.low = seen[i]->boundsMin;
            body.high = seen[i]->boundsMax;
            bodies.push_back(body);
        }
        std::vector<PathCrowd> crowds;
        bool glows = false;
        for (std::size_t i = 0; i < crowds_.size(); ++i) {
            const SceneSimulationDraw& simulation = frame.simulations[matter.crowds[i].simulation];
            PathCrowd crowd;
            std::copy(simulation.world.m.begin(), simulation.world.m.end(), crowd.model);
            crowd.later = simulation.later;
            crowd.scale = std::cbrt(std::abs(determinant3(simulation.world)));
            crowd.particles = bufferRow(matter.crowds[i].particles.buffer);
            RayStructures::Body body;
            body.shape = &crowds_[i];
            body.tree = structures_.isByGpu() ? 0 : bufferRow(body.shape->buffer.buffer);
            body.draw = PathCrowd::InCrowd | static_cast<std::uint32_t>(i);
            body.mask = SeenByAll | CastsShadows | (matter.crowds[i].glows ? Glows : 0U);
            body.opaque = false;
            body.model = simulation.world;
            body.low = {-1e6F, -1e6F, -1e6F}; // the GPU alone knows; the tree within it is quick to say
            body.high = {1e6F, 1e6F, 1e6F};
            if (body.shape->triangles > 0 || structures_.isByGpu()) {
                bodies.push_back(body);
            }
            glows = glows || matter.crowds[i].glows;
            crowds.push_back(crowd);
        }
        std::vector<PathVolume> volumes;
        std::vector<VkImageView>& views3 = fields.emplace_back();
        for (std::size_t i = 0; i < matter.volumes.size(); ++i) {
            using namespace VolumeLook;
            const SimulationMatter::Volume& volume = matter.volumes[i];
            const SceneSimulationDraw& simulation = frame.simulations[volume.simulation];
            const SimulationGrid& grid = volume.grid;
            const float scale = std::cbrt(std::abs(determinant3(simulation.world)));
            PathVolume record{};
            const Mat4 cells = scaling({1.0F / grid.voxel, 1.0F / grid.voxel, 1.0F / grid.voxel}) * translation(grid.origin * -1.0F) * inverted(simulation.world);
            std::copy(cells.m.begin(), cells.m.end(), record.cellsFromWorld);
            std::copy_n(volume.look.begin() + SmokeColor, 3, record.smoke);
            record.smoke[3] = volume.look[Thickness] / std::max(scale, 1e-6F); // as thick however large it is shown
            record.fire[0] = volume.look[Fire];
            record.fire[1] = volume.look[FireTemperature];
            record.fire[2] = volume.look[Shadow];
            record.fire[3] = volume.look[HeatLight];
            std::copy_n(volume.look.begin() + Absorption, 3, record.shadow);
            record.shadow[3] = volume.look[ObjectShadow];
            std::copy_n(volume.look.begin() + Scattering, 4, record.scatter);
            const bool moves = simulation.later != 0.0F && volume.velocity;
            std::fill_n(record.moved, 3, moves ? simulation.later / grid.voxel : 0.0F);
            record.moved[3] = moves ? 1.0F : 0.0F;
            std::copy_n(grid.size, 3, record.size);
            record.size[3] = static_cast<std::int32_t>(views3.size());
            VkImageView most = m > 0 && !moves && !fields.front().empty() && job.moments.front().simulations[volume.simulation].later == 0.0F ? fields.front()[i * 5 + 4] : VK_NULL_HANDLE;
            if (!most) {
                GpuImage made;
                if (!mostOf(volume, record.moved, &made, error)) {
                    return false;
                }
                most = made.view;
            }
            for (VkImageView view : {volume.table.view, volume.scalars.view, volume.velocity ? volume.velocityTable.view : volume.table.view,
                                     volume.velocity ? volume.velocity.view : volume.scalars.view, most}) {
                views3.push_back(view);
            }
            volumes.push_back(record);
        }
        catches_ = catches_ || catches;
        Moment& moment = moments_.emplace_back();
        if (!structures_.world(command_, frame_, bodies, &moment.world, error)) {
            return false;
        }
        const FrustumSlope slope = frustumSlope(frame.view.optics, frame.width, frame.height);
        const CameraOptics optics = frame.view.optics.sanitized();
        PathBlock path{};
        std::copy(frame.view.cameraWorld.m.begin(), frame.view.cameraWorld.m.end(), path.cameraWorld);
        path.lens[0] = slope.right;
        path.lens[1] = slope.top;
        path.lens[2] = optics.nearClip;
        path.lens[3] = optics.farClip;
        std::copy(job.background.begin(), job.background.end(), path.background);
        path.counts[0] = std::clamp(job.paths.bounces, 0, 32);
        path.counts[1] = static_cast<std::int32_t>(emitters.rows.size());
        path.counts[2] = static_cast<std::int32_t>(std::count_if(frame.lights.begin(), frame.lights.end(), canBeMet));
        path.counts[3] = catches ? 1 : 0;
        path.sky[0] = frame.environmentPicture >= 0 ? 1 : 0;
        path.sky[1] = frame.domeRadius > 0.0F ? 1 : 0;
        path.sky[2] = bodies.empty() ? 0 : static_cast<std::int32_t>(moment.world.rows);
        path.sky[3] = static_cast<std::int32_t>(volumes.size());
        hasMatter_ = hasMatter_ || !volumes.empty() || !crowds.empty();
        path.limits[0] = job.paths.clamp;
        path.limits[3] = glows ? 1.0F : 0.0F;
        path.limits[1] = 2.0F * slope.top / static_cast<float>(frame.height);
        path.limits[2] = std::any_of(frame.surfaces.begin(), frame.surfaces.end(), [](const SceneDraw& draw) { return draw.water; }) ? 1.0F : 0.0F;
        ranges.push_back({put(&frame.camera, sizeof(CameraBlock), 0), put(frame.draws.data(), frame.draws.size() * sizeof(DrawRecord), sizeof(DrawRecord)),
                          put(frame.lights.data(), frame.lights.size() * sizeof(LightRecord), sizeof(LightRecord)), Block{},
                          put(frame.projectors.data(), frame.projectors.size() * sizeof(ProjectorRecord), sizeof(ProjectorRecord)), put(&path, sizeof path, 0),
                          put(draws.data(), draws.size() * sizeof(PathDraw), sizeof(PathDraw)),
                          put(emitters.rows.data(), emitters.rows.size() * sizeof(PathEmitter), sizeof(PathEmitter)),
                          put(emitters.shares.data(), emitters.shares.size() * sizeof(float), sizeof(float)),
                          put(volumes.data(), volumes.size() * sizeof(PathVolume), sizeof(PathVolume)), put(crowds.data(), crowds.size() * sizeof(PathCrowd), sizeof(PathCrowd))});
        ranges.back()[3] = ranges.back()[1]; // shadow maps: there are none, and nobody looks
    }
    if (buffers.empty()) {
        buffers.push_back(skyTree_.buffer); // nobody looks
    }
    std::int32_t environment = 0;
    if (job.moments.front().environmentPicture >= 0 && !pictureRow(job.moments.front().environmentPicture, &environment)) {
        return false;
    }
    if (buffers.size() > pipelines_.mostBuffers() || views.size() > pipelines_.mostPictures()) {
        *error = QObject::tr("The scene has more meshes or pictures than the GPU can hold at once.");
        return false;
    }
    if (!gpu_.createBuffer(bytes.size(), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &blocks_, error,
                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ||
        !pipelines_.lists(buffers, views, &lists_, error)) {
        return false;
    }
    std::memcpy(blocks_.mapped, bytes.data(), bytes.size());
    if (catches_ && !gpu_.createBuffer(VkDeviceSize(width_) * static_cast<VkDeviceSize>(height_) * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &catchers_, error)) {
        return false;
    }
    constexpr std::size_t Scene = 9; // blocks of set 0; the rest is of set 3
    for (std::size_t m = 0; m < moments_.size(); ++m) {
        const auto storage = [&](std::size_t i) { return Resource::storage(blocks_.buffer, ranges[m][i].offset, ranges[m][i].bytes); };
        for (std::size_t i = 0; i < matter.volumes.size(); ++i) {
            const VkBufferCopy box{0, ranges[m][Scene].offset + i * sizeof(PathVolume) + offsetof(PathVolume, box), sizeof(PathVolume::box)};
            vkCmdCopyBuffer(command_, matter.volumes[i].box.buffer, blocks_.buffer, 1, &box);
        }
        if (!pipelines_.matter(storage(Scene), storage(Scene + 1), inGrid_, fields[m], &moments_[m].matter, error)) {
            return false;
        }
        std::vector<Resource> resources;
        for (std::size_t i = 0; i < Scene; ++i) {
            const Block& block = ranges[m][i];
            resources.push_back(i == 0 || i == 5 ? Resource::uniform(blocks_.buffer, block.offset, block.bytes) : Resource::storage(blocks_.buffer, block.offset, block.bytes));
        }
        resources.push_back(Resource::storage(skyTree_.buffer));
        resources.push_back(Resource::storage(sums_.buffer));
        resources.push_back(Resource::storage(catches_ ? catchers_.buffer : sums_.buffer));
        resources.push_back(Resource::sampled(views[static_cast<std::size_t>(environment)], filters_.environment()));
        resources.push_back(Resource::sampler(filters_.tiled()));
        resources.push_back(Resource::sampler(filters_.clamped()));
        resources.push_back(structures_.isByGpu() ? Resource::world(moments_[m].world.structure) : Resource::storage(moments_[m].world.buffer.buffer));
        if (!pipelines_.bind(Program::Trace, resources, &moments_[m].blocks, error)) {
            return false;
        }
    }
    return true;
}

bool PathRender::room(const PathJob& job, QString* error) {
    width_ = job.moments.front().width;
    height_ = job.moments.front().height;
    if (width_ <= 0 || height_ <= 0 || width_ > 16384 || height_ > 16384) {
        *error = QObject::tr("Invalid 3D render size.");
        return false;
    }
    rates_.assign(static_cast<std::size_t>((height_ + BandRows - 1) / BandRows), 0.0);
    const VkDeviceSize pixels = VkDeviceSize(width_) * static_cast<VkDeviceSize>(height_);
    const VkDeviceSize needed = pixels * (SumBytes + 2 * LightBytes + 32);
    if (pixels * SumBytes > gpu_.context().limits().maxStorageBufferRange || needed > gpu_.roomForFields()) {
        *error = QObject::tr("The GPU has too little free memory to trace paths at %1 x %2.").arg(width_).arg(height_);
        return false;
    }
    return gpu_.createBuffer(pixels * SumBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, gpu_.memoryFor(pixels * SumBytes), &sums_, error);
}

bool PathRender::begin(const PathJob& job, QString* error) {
    end();
    ++job_;
    output_->pool.recycle();
    current_ = &job;
    place_ = {};
    const bool ok = room(job, error) && shapes(job, error) && crowds(job, error) && open(error) && textures_.prepareBlanks(command_, frame_, error) && sky(job, error) &&
                    scene(job, error) && submit(error);
    if (!ok) {
        if (open_) { // nothing of it reached the GPU
            vkEndCommandBuffer(command_);
            open_ = false;
            structures_.discard(frame_);
            meshes_.discard(frame_);
            textures_.discard(frame_);
            descriptors_.reset();
            gpu_.collect(frame_);
            skyIdentity_ = 0;
        }
        end();
        return false;
    }
    return true;
}

void PathRender::end() {
    current_ = nullptr;
    for (Moment& moment : moments_) {
        structures_.release(&moment.world);
    }
    moments_.clear();
    shapes_.clear();
    forgetMeshes();
    for (RayShape& crowd : crowds_) {
        structures_.release(&crowd);
    }
    crowds_.clear();
    hasMatter_ = false;
    for (GpuImage& image : most_) {
        gpu_.destroy(image);
    }
    most_.clear();
    pipelines_.drop();
    for (GpuBuffer* buffer : {&blocks_, &sums_, &catchers_, &light_[0], &light_[1]}) {
        gpu_.destroy(*buffer);
    }
    gpu_.collect(frame_);
    // Whoever draws next needs it more than the next picture.
    const bool all = gpu_.context().availableDeviceMemory() < gpu_.context().deviceMemory() / 2;
    meshes_.trim(frame_ + 1, all);
    textures_.trim(all ? frame_ + 1 : frame_, all);
    structures_.trim(frame_ + 1, all);
    gpu_.collect(frame_);
}

// --- the picture --------------------------------------------------------------------

// However a picture is divided, it is the same to the last bit: what a pixel gets depends on
// itself and the number of the sample alone (path_trace.comp).
bool PathRender::trace(double milliseconds, int samples, QString* error) {
    const Place from = place_;
    for (int tries = 0;; ++tries) {
        refused_ = false;
        if (traceOnce(milliseconds, samples, error)) {
            return true;
        }
        if (!refused_ || tries == MostRefusals) {
            return false;
        }
        // The GPU had no memory for it and did nothing: the same again, in smaller steps.
        place_ = from;
        milliseconds /= 4.0;
        error->clear();
        std::this_thread::sleep_for(std::chrono::milliseconds(50 << tries));
    }
}

double PathRender::rateOf(int row) const {
    const double known = rates_[static_cast<std::size_t>(row / BandRows)];
    return known > 0.0 ? known : rate_ > 0.0 ? rate_ : FirstRate;
}

bool PathRender::traceOnce(double milliseconds, int samples, QString* error) {
    const auto count = static_cast<int>(moments_.size());
    double left = milliseconds;
    double done = 0.0;
    std::vector<std::size_t> bands;
    if (!open(error)) {
        return false;
    }
    while (place_.sample < samples && (done == 0.0 || left > 0.0)) {
        // Whole pictures if there is time for them, else rows, else a piece of some. Parts of a
        // picture differ by a hundred times: how long one takes is known from the sample before.
        const auto band = static_cast<std::size_t>(place_.row / BandRows);
        const bool known = rates_[band] > 0.0;
        const double picture = static_cast<double>(width_) * height_;
        const int whole = count > 1 || place_.row > 0 || place_.column > 0 || !known ? 0 : static_cast<int>(std::min(left * rate_ / picture, static_cast<double>(samples - place_.sample)));
        const double most = left * rateOf(place_.row);
        SlicePush push{{0, 0}, {width_, height_}, place_.sample, std::max(whole, 1), count};
        if (whole == 0) {
            const int rows = std::clamp(static_cast<int>(most / width_) / TileRows * TileRows, TileRows, known ? BandRows : 2 * TileRows);
            const int columns = place_.column > 0 || most < static_cast<double>(width_) * TileRows ? std::max(static_cast<int>(most / TileRows) / TileColumns, 1) * TileColumns : width_;
            push.first[0] = place_.column;
            push.first[1] = place_.row;
            push.size[0] = std::min(columns, width_ - place_.column);
            push.size[1] = std::min({columns < width_ || place_.column > 0 ? TileRows : rows, (static_cast<int>(band) + 1) * BandRows - place_.row, height_ - place_.row});
        }
        DeepCompositor::barrier(command_);
        const Moment& moment = moments_[static_cast<std::size_t>(place_.sample % count)];
        if (!pipelines_.run(command_, hasMatter_ ? Program::TraceMatter : Program::Trace, {moment.blocks, lists_.buffers, lists_.pictures, moment.matter}, &push,
                            sizeof push, groups(push.size[0], 8), groups(push.size[1], 8), error)) {
            vkEndCommandBuffer(command_);
            open_ = false;
            return false;
        }
        const double traced = static_cast<double>(push.size[0]) * push.size[1] * push.samples;
        left -= traced / (whole > 0 ? rate_ : rateOf(place_.row));
        done += traced;
        if (whole == 0 && (bands.empty() || bands.back() != band)) {
            bands.push_back(band);
        }
        place_.column += push.size[0];
        if (place_.column >= width_) {
            place_.column = 0;
            place_.row += push.size[1];
        }
        if (place_.row >= height_) {
            place_.row = 0;
            place_.sample += push.samples;
        }
        if (!known) {
            break; // measured before there is more of it
        }
    }
    double took = 0.0;
    if (!submit(error, &took)) {
        return false;
    }
    if (done > 0.0) {
        const double rate = done / std::max(took, 0.05);
        rate_ = rate_ > 0.0 ? std::clamp(rate, rate_ * 0.25, rate_ * 4.0) : std::min(rate, FirstRate * 8.0);
        for (const std::size_t band : bands) {
            rates_[band] = rate;
        }
    }
    return true;
}

bool PathRender::show(Render3DOptions::Precision precision, std::shared_ptr<const DeviceImage>* out, QString* error) {
    const VkDeviceSize pixels = VkDeviceSize(width_) * static_cast<VkDeviceSize>(height_);
    const bool smooths = current_->paths.denoise;
    for (GpuBuffer& buffer : light_) {
        if (smooths && !buffer.buffer &&
            !gpu_.createBuffer(pixels * LightBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &buffer, error)) {
            return false;
        }
    }
    GpuImage image;
    const bool half = precision == Render3DOptions::Precision::Half;
    if (!output_->pool.acquire(half ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R32G32B32A32_SFLOAT, width_, height_, &image, error)) {
        return false;
    }
    const auto result = std::make_shared<Result>(output_, image);
    if (!open(error)) {
        return false;
    }
    VkImageMemoryBarrier begins{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    begins.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    begins.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    begins.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    begins.srcQueueFamilyIndex = begins.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    begins.image = image.image;
    begins.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(command_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &begins);
    const VkBuffer catchers = catches_ ? catchers_.buffer : sums_.buffer;
    VkDescriptorSet set = VK_NULL_HANDLE;
    bool ok = true;
    const auto pass = [&](Program program, std::size_t from, int step) {
        const VkBuffer read = smooths ? light_[from].buffer : sums_.buffer;
        const VkBuffer written = smooths ? light_[1 - from].buffer : sums_.buffer;
        ok = ok && pipelines_.bind(program, {Resource::storage(sums_.buffer), Resource::storage(catchers), Resource::storage(read), Resource::storage(written), Resource::written(image.view)},
                                   &set, error);
        const FilterPush push{{width_, height_}, place_.sample, step, smooths ? 0 : 1, catches_ ? 1 : 0};
        DeepCompositor::barrier(command_);
        ok = ok && pipelines_.run(command_, program, {set}, &push, sizeof push, groups(width_, 8), groups(height_, 8), error);
    };
    std::size_t from = 1; // Start writes 0
    if (smooths) {
        pass(Program::Start, 1, 0);
        from = 0;
        for (int i = 0; i < FilterSteps; ++i) {
            pass(Program::Smooth, from, 1 << i);
            from = 1 - from;
        }
    }
    pass(half ? Program::Show : Program::ShowFloat, from, 0);
    if (!ok) {
        vkEndCommandBuffer(command_);
        open_ = false;
        return false;
    }
    if (!submit(error)) {
        return false;
    }
    *out = result;
    return true;
}
