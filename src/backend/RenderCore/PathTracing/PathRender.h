#pragma once

#include "PathPipelines.h"
#include "RayStructures.h"

#include "backend/RenderCore/Scene3D/SceneImagePool.h"
#include "backend/RenderCore/Scene3D/SceneTextureCache.h"
#include "backend/RenderCore/Simulation/SimulationMatter.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Render/PathScene.h"

#include <memory>
#include <vector>

// One picture to be traced.
struct PathJob {
    std::vector<SceneFrameData> moments; // while the shutter is open; at least one
    std::vector<ScenePicture> pictures;  // by the picture rows of the scene
    std::shared_ptr<const SimulationMatter> matter; // of its simulations; null: there is none
    std::array<float, 4> background{0.0F, 0.0F, 0.0F, 0.0F}; // straight alpha
    Render3DOptions::Paths paths;
    Render3DOptions::Precision precision = Render3DOptions::Precision::Half;
};

// The GPU side of the path tracer, for the one thread that uses it: a job is begun, traced
// in slices short enough that the viewer goes on meanwhile, and can be shown after any
// whole number of samples. Every call waits for what it has submitted.
class PathRender final {
public:
    static std::unique_ptr<PathRender> create(std::shared_ptr<VulkanContext> context, VulkanContext::Queue queue, bool byGpu, QString* error);
    ~PathRender();
    PathRender(const PathRender&) = delete;
    PathRender& operator=(const PathRender&) = delete;

    bool isByGpu() const noexcept { return structures_.isByGpu(); }

    // `job` stays until end().
    bool begin(const PathJob& job, QString* error);
    // A slice of about `milliseconds`, not beyond `samples` of a pixel.
    bool trace(double milliseconds, int samples, QString* error);
    int samples() const noexcept { return place_.sample; } // every pixel has
    // The picture as it is, straight alpha, GENERAL; it may outlive this.
    bool show(Render3DOptions::Precision precision, std::shared_ptr<const DeviceImage>* out, QString* error);
    void end();
    // For tests: the GPU takes the next `count` slices for too large.
    void refuse(int count) noexcept { refusals_ = count; }

private:
    // Lives as long as its pictures.
    struct Output;
    class Result;
    // A moment of the job on the GPU.
    struct Moment {
        RayStructures::World world;
        VkDescriptorSet blocks = VK_NULL_HANDLE;
        VkDescriptorSet matter = VK_NULL_HANDLE;
    };
    struct Block {
        VkDeviceSize offset = 0;
        VkDeviceSize bytes = 0;
    };

    PathRender(std::shared_ptr<Output> output, VulkanContext::Queue queue, bool byGpu);
    bool initialize(QString* error);

    bool open(QString* error);
    bool submit(QString* error, double* milliseconds = nullptr); // and waits
    bool traceOnce(double milliseconds, int samples, QString* error);
    double rateOf(int row) const;
    bool shapes(const PathJob& job, QString* error);
    // The moment whose place a moving mesh has at `moment`.
    std::size_t placeOf(const MeshData& mesh, std::size_t moment, std::size_t moments) const;
    MeshHandle displaced(const SceneFrameData& frame, std::size_t draw, const PathJob& job, QString* error);
    bool sky(const PathJob& job, QString* error);
    bool pictureOf(const PathJob& job, std::int32_t row, bool precise, VkImageView* out, QString* error);
    // Of the particles of the job what rays are followed through.
    bool crowds(const PathJob& job, QString* error);
    // What there may be of a volume where, when it has moved on by `moved` (PathVolume).
    bool mostOf(const SimulationMatter::Volume& volume, const float (&moved)[4], GpuImage* out, QString* error);
    bool shapesOf(std::vector<RayStructures::Request>& requests, std::vector<const GpuMesh*>* meshes, std::vector<const RayShape*>* shapes, QString* error);
    bool scene(const PathJob& job, QString* error);
    bool room(const PathJob& job, QString* error);
    MeshHandle kept(std::uint64_t identity);
    void keep(std::uint64_t identity, MeshHandle mesh);
    void forgetMeshes();

    std::shared_ptr<Output> output_;
    SceneGpu& gpu_;
    const VulkanContext::Queue queue_;
    ScenePipelines filters_; // of the texture cache
    SceneDescriptors descriptors_;
    SceneTextureCache textures_;
    SceneMeshCache meshes_;
    RayStructures structures_;
    PathPipelines pipelines_;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer command_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkSampler inGrid_ = VK_NULL_HANDLE;
    std::uint64_t frame_ = 0;
    bool open_ = false;

    // Meshes that are made here: moved by a depth map or between two frames.
    struct Made {
        std::uint64_t identity = 0;
        MeshHandle mesh;
        std::uint64_t lastUsed = 0;
    };
    std::vector<Made> made_;
    std::uint64_t job_ = 0;
    GpuBuffer skyTree_;
    std::uint64_t skyIdentity_ = 0;

    // The job.
    const PathJob* current_ = nullptr;
    std::vector<std::vector<MeshHandle>> shapes_; // by moment and draw
    std::vector<Moment> moments_;
    std::vector<RayShape> crowds_; // by crowd of the matter
    bool hasMatter_ = false;       // particles or smoke, at some moment
    std::vector<GpuImage> most_;
    GpuBuffer blocks_;
    PathPipelines::Lists lists_;
    GpuBuffer sums_;
    GpuBuffer catchers_;
    std::array<GpuBuffer, 2> light_; // of the filter
    int width_ = 0;
    int height_ = 0;
    struct Place {
        int sample = 0;
        int row = 0;
        int column = 0;
    };
    Place place_;               // where the next slice begins
    double rate_ = 0.0;         // samples a millisecond, as the last slices went
    std::vector<double> rates_; // the same of each band of the picture, 0: not measured
    bool refused_ = false;      // the last submission, for want of memory
    int refusals_ = 0;
    bool catches_ = false;
};
