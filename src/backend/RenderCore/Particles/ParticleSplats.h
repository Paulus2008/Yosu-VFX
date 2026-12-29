#pragma once

#include "ParticleSolver.h"

#include "backend/RenderCore/Deep/DeepBuffers.h"

#include <array>
#include <cstdint>
#include <vector>

// What is drawn of all particles of a scene (Shaders/particle_cull.comp,
// particle_sort.comp): each stretch of places gives those that can be seen into one list,
// which indirect draws go over; its discs are then sorted by distance. So however many
// particles there are, only a chunk of them has to be on the GPU at a time. Only records.
class ParticleSplats final {
public:
    // Of a picture: what 65535 workgroups can sort. Of more a share is drawn, each larger.
    static constexpr std::int64_t MostSplats = 65535 * 256;

    struct List {
        DeepBufferPool::Buffer splats; // 48 bytes each
        DeepBufferPool::Buffer counters;
        DeepBufferPool::Buffer order; // of the discs, front to back; null: not sorted
        DeepBufferPool::Buffer groups;
        std::uint32_t capacity = 0;
        float keep = 1.0F;
        bool counts = false; // only how many there would be

        explicit operator bool() const noexcept { return splats != nullptr; }
        VkDeviceSize splatBytes() const noexcept { return counts ? 48 : static_cast<VkDeviceSize>(capacity) * 48; }
    };
    // Where they are seen from, and how they look (Shaders/Scene3D/splats.glsl).
    struct Scene {
        ComputeBinding looks;
        ComputeBinding simulations;
        ComputeBinding views; // matrices, cameras first
        std::int32_t viewCount = 0;
        std::int32_t cameraCount = 0;
        float spare = 0.0F; // seconds they may move on until they are drawn
    };
    struct Stretch { // of a system
        ParticleSolver::Window window;
        std::int32_t capacity = 0; // of the system
        std::int32_t look = 0;
        bool discs = false;
        std::uint32_t first = 0; // places
        std::uint32_t count = 0;
    };

    ParticleSplats(SceneGpu& gpu, DeepBufferPool& pool);

    // How many a list can take now.
    std::int64_t room() const;
    // Nothing is kept but their number: the first two words of the counters, spheres and discs.
    bool beginCount(const ComputeRecording& to, List* out, QString* error);
    // For `particles` there are; as many as fit are drawn.
    bool begin(const ComputeRecording& to, std::int64_t particles, List* out, QString* error);
    // Those of one buffer.
    bool cull(const ComputeRecording& to, const Scene& scene, const List& list, VkBuffer words, const std::vector<Stretch>& stretches, QString* error);
    // After the last of them.
    bool finish(const ComputeRecording& to, const Scene& scene, const List& list, QString* error);
    // The discs front to back, without those behind something opaque. `depth`: of the
    // picture with `samples` a pixel, reversed.
    struct Behind {
        ComputeBinding depth;
        int samples = 1;
        int width = 0;
        int height = 0;
        std::array<float, 16> clip{}; // of the camera
    };
    bool sort(const ComputeRecording& to, const Scene& scene, const Behind& behind, List* list, QString* error);

    enum class Draw : std::uint8_t { Spheres, Discs, SortedDiscs };
    static void draw(VkCommandBuffer command, const List& list, Draw what);

private:
    bool open(const ComputeRecording& to, List* list, QString* error);
    enum Program : std::size_t { Mark, Sum, Write, Arguments, Tiles, TilesMs, Keys, Count, SumDigits, Scatter };
    enum Layout : std::size_t { CullLayout, SortLayout };

    SceneGpu& gpu_;
    DeepBufferPool& pool_;
    ComputePrograms programs_;
};
