#pragma once

#include "VolumeState.h"

#include "backend/RenderCore/Compute/ComputePrograms.h"

#include <array>
#include <cstdint>
#include <vector>

// Which bricks of a volume are there: gives them memory and takes it away, on the GPU
// (Shaders/volume_bricks.comp). Only records; how many there are is known once a
// submission is done, so there is always more room than was needed then.
class VolumeBricks final {
public:
    struct Box { // bricks, both ends included
        std::array<std::int32_t, 3> low{};
        std::array<std::int32_t, 3> high{};
    };
    static constexpr VkFormat FieldFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    static constexpr VkFormat NumberFormat = VK_FORMAT_R32_SFLOAT;
    struct Head { // of VolumeState::bricks; Shaders/Volumes/bricks.glsl
        std::uint32_t used;
        std::int32_t spares;
        std::uint32_t given;
        std::uint32_t lost;
        std::uint32_t all[4]; // of an indirect dispatch: a workgroup a brick
        std::uint32_t newOnes[4];
        std::int32_t low[4]; // the box round those that hold something, bricks
        std::int32_t high[4];
    };
    struct Row { // behind it, one for each place
        std::uint32_t brick;
        std::uint32_t slot;
        std::uint32_t spare;
        std::uint32_t fresh;
    };
    static_assert(sizeof(Head) == 80 && sizeof(Row) == 16, "std430");

    explicit VolumeBricks(SceneGpu& gpu);
    ~VolumeBricks(); // the device is idle

    // Atlases for `state.room` bricks; undefined contents, GENERAL. `flows`: with velocity
    // and pressure.
    bool allocate(const ComputeRecording& to, bool flows, VolumeState* state, QString* error);
    void retire(VolumeState& state, std::uint64_t frame);
    void clear(const ComputeRecording& to, const VolumeState& state) const;
    // Room for a first step in which sources fill `sources` bricks.
    static std::int32_t roomOf(const SimulationGrid& grid, std::uint64_t sources, float spare);
    // More room, before a step, if there soon may be none.
    bool grow(const ComputeRecording& to, std::uint64_t sources, VolumeState* state, QString* error);

    // What asks for bricks, then update(). `seconds`: the flow goes on for so long.
    bool begin(const ComputeRecording& to, const VolumeState& state, QString* error);
    bool keep(const ComputeRecording& to, const VolumeState& state, double seconds, QString* error);
    bool ask(const ComputeRecording& to, const VolumeState& state, const std::vector<Box>& boxes, QString* error);
    // By brick of the domain, x first: not 0 asks for it.
    VkBuffer marks() const noexcept { return marks_.buffer; }
    // `drops`: those nobody asked for go.
    bool update(const ComputeRecording& to, const VolumeState& state, bool drops, QString* error);

    // After a step: marks what light and sight have to go through.
    bool see(const ComputeRecording& to, const VolumeState& state, QString* error);

    // What a file or a bake holds, in the place of what is there.
    bool load(const ComputeRecording& to, const VolumeFrame& frame, VolumeState* state, QString* error);
    // How it went with `step`.
    void report(const ComputeRecording& to, std::int32_t step, VolumeState* state) const;

    // A brick in a buffer and in an atlas.
    static VkBufferImageCopy regionOf(std::int32_t slot, VkDeviceSize offset);
    bool createAtlas(std::int32_t room, VkFormat format, bool roomy, GpuImage* out, QString* error);
    static void makeReady(VkCommandBuffer command, const std::vector<VkImage>& images);
    void dropScratch(std::uint64_t frame);

private:
    enum Program : std::size_t { Keep, Ask, Free, Take, Count, Clear, See };
    struct Push;
    Push pushOf(const VolumeState& state) const;
    bool bind(const ComputeRecording& to, const VolumeState& state, VkDescriptorSet* out, QString* error);

    SceneGpu& gpu_;
    ComputePrograms programs_;
    VkSampler nearest_ = VK_NULL_HANDLE;
    GpuBuffer marks_;
    std::uint64_t used_ = 0; // last frame
};
