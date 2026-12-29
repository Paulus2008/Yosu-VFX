#pragma once

#include "SceneGpu.h"

#include "backend/Scene3D/Model/SceneSurface.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <tuple>

// What the passes of the 3D renderer look like: render passes, descriptor
// layouts, samplers and pipelines, each made when a scene first needs it.
//
//   Shadow     depth of one layer of the shadow maps
//   Opaque     what is opaque or cut out, shadow catchers, overlay lines
//   Reflect    onto that: what it reflects of itself
//   Collect    see-through surfaces into the lists of the pixels
//   Discs      see-through particles front to back
//   Resolve    everything over each other, the samples to one picture; ResolveMore:
//              onto one that is begun (bands, moments of motion blur)
//   Data       the layers of numbers (SceneLayer), one attachment each
//   DeepSolid  of a deep picture what is opaque: colour, distance, depth
//   DeepLayers its see-through surfaces before that, into buffers
//   Texture    a picture into the first level of a texture
enum class ScenePass : std::uint8_t { Shadow, Opaque, Reflect, Collect, Discs, Resolve, ResolveMore, Data, DeepSolid, DeepLayers, Texture };

struct ScenePassKey {
    ScenePass pass = ScenePass::Opaque;
    VkFormat format = VK_FORMAT_UNDEFINED; // of the colour attachments
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    // Data: bit per attachment in use. DeepSolid: 1 = with numbers.
    std::uint32_t layers = 0;

    bool operator<(const ScenePassKey& o) const {
        return std::tie(pass, format, samples, layers) < std::tie(o.pass, o.format, o.samples, o.layers);
    }
};

enum class SceneProgram : std::uint8_t {
    ShadowSolid, ShadowTested, Surface, Wire, Catcher, Reflect, Line, Collect, Resolve, Data, DeepSolid, DeepCount, DeepFill,
    // Full-screen: pictures from one form into another, the velocity blur
    Colour, Numbers, Straight, SmearTiles, SmearAround, Smear,
    // Simulations (Shaders/Scene3D/simulation.glsl): spheres, discs, volumes
    SphereShadow, Sphere, SphereDeep, SphereData, DiscMedia, DiscCount, DiscFill, VolumeData, VolumeCount, VolumeFill
};
// What the resolve puts over what is opaque (ScenePipelineKey::parts).
enum ResolvePart : std::uint8_t { ResolveDiscs = 1, ResolveSurfaces = 2, ResolveVolumes = 4, ResolveShares = 8, ResolveAdds = 16, ResolveWater = 32 };

struct ScenePipelineKey {
    SceneProgram program = SceneProgram::Surface;
    ScenePassKey pass;
    CullingMode culling = CullingMode::DoubleSided;
    bool tangents = false;
    std::uint8_t parts = 0; // of ResolvePart

    bool operator<(const ScenePipelineKey& o) const {
        return std::tie(program, pass, culling, tangents, parts) < std::tie(o.program, o.pass, o.culling, o.tangents, o.parts);
    }
};

struct ScenePush {
    float jitter[2] = {0.0F, 0.0F};
    std::int32_t view = 0;
    std::int32_t layer = 0;
};

class ScenePipelines final {
public:
    static constexpr VkFormat DepthFormat = VK_FORMAT_D32_SFLOAT;
    static constexpr VkFormat DataFormat = VK_FORMAT_R32G32B32A32_SFLOAT;
    static constexpr std::uint32_t DataLayers = 5;
    static constexpr VkFormat DistanceFormat = VK_FORMAT_R32_SFLOAT;           // of DeepSolid
    static constexpr VkFormat NumbersFormat = VK_FORMAT_R16G16B16A16_SFLOAT;   // normal and motion
    static constexpr std::uint32_t MaterialPictures = 6;

    explicit ScenePipelines(SceneGpu& gpu) : gpu_(gpu) {}
    ~ScenePipelines();

    bool initialize(QString* error);
    VkRenderPass renderPass(const ScenePassKey& key, QString* error);
    VkPipeline pipeline(const ScenePipelineKey& key, QString* error);

    // Set 0 of the meshes: blocks, shadow maps, environment and its shadow maps, the
    // picture for its reflections, light in the volumes (open).
    VkDescriptorSetLayout frameSet() const noexcept { return frameSet_; }
    VkDescriptorSetLayout materialSet() const noexcept { return materialSet_; }
    // Up to four pictures read as they are (set 0 of screenLayout()).
    VkDescriptorSetLayout screenSet() const noexcept { return screenSet_; }
    // Offsets, samples and numbers of a deep picture (set 2 of deepLayout(), which is
    // meshLayout() otherwise).
    VkDescriptorSetLayout deepSet() const noexcept { return deepSet_; }
    // All particles as they are drawn, or all volumes (set 1, both open), and what the
    // picture is put together from (set 2, Shaders/Scene3D/fragments.glsl).
    // Simulations of a render that can be bound at once: what the GPU offers.
    std::uint32_t mostVolumes() const noexcept { return mostVolumes_; }
    VkDescriptorSetLayout simulationSet() const noexcept { return simulationSet_; }
    VkDescriptorSetLayout volumeSet() const noexcept { return volumeSet_; }
    VkDescriptorSetLayout fragmentSet() const noexcept { return fragmentSet_; }
    VkPipelineLayout simulationLayout() const noexcept { return simulationLayout_; }
    VkPipelineLayout simulationDeepLayout() const noexcept { return simulationDeepLayout_; }
    VkPipelineLayout volumeLayout() const noexcept { return volumeLayout_; }
    VkPipelineLayout volumeDeepLayout() const noexcept { return volumeDeepLayout_; }
    // The compute pass that writes what the discs see of the volumes (scene3d_volume.comp):
    // frame, volumes, a storage image.
    VkDescriptorSetLayout sightSet() const noexcept { return sightSet_; }
    VkPipelineLayout sightLayout() const noexcept { return sightLayout_; }
    VkPipeline sight(QString* error);
    // The compute pass that puts the lists in order (scene3d_sort.comp): frame, volumes
    // (unused), fragments.
    VkPipelineLayout sortLayout() const noexcept { return sortLayout_; }
    VkPipeline sort(QString* error);
    // The compute pass that makes lights of the environment (scene3d_dome.comp): frame.
    VkPipelineLayout domeLayout() const noexcept { return sightLayout_; }
    VkPipeline dome(QString* error);
    // The compute passes that make the levels of what is seen (scene3d_seen.comp), the
    // first from `samples` a pixel: frame, volumes (unused), two pictures and two images.
    VkDescriptorSetLayout seenSet() const noexcept { return seenSet_; }
    VkPipelineLayout seenLayout() const noexcept { return seenLayout_; }
    VkPipeline seen(bool first, VkSampleCountFlagBits samples, QString* error);
    VkPipelineLayout meshLayout() const noexcept { return meshLayout_; }
    VkPipelineLayout deepLayout() const noexcept { return deepLayout_; }
    VkPipelineLayout screenLayout() const noexcept { return screenLayout_; }
    VkSampler nearest() const noexcept { return nearest_; }
    VkSampler compare() const noexcept { return compare_; } // of shadow maps
    VkSampler environment() const noexcept { return environment_; }
    // Bilinear, no smaller levels: positions, depth maps.
    VkSampler smooth() const noexcept { return smooth_; }
    VkSampler tiled() const noexcept { return tiled_; }
    VkSampler clamped() const noexcept { return clamped_; }
    // With depth and stencil, for the data pass.
    VkFormat stencilFormat() const noexcept { return stencilFormat_; }

private:
    VkShaderModule shader(const char* name, QString* error);
    bool createSampler(VkSamplerAddressMode across, VkSamplerAddressMode down, bool anisotropic, float levels,
                       VkFilter filter, VkSampler* out, QString* error);
    bool createLayouts(QString* error);
    VkPipeline compute(const char* name, VkPipelineLayout layout, VkPipeline* out, QString* error, std::int32_t samples = 1);

    SceneGpu& gpu_;
    VkFormat stencilFormat_ = VK_FORMAT_UNDEFINED;
    VkPipelineCache cache_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout frameSet_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout materialSet_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout screenSet_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout deepSet_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout simulationSet_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout fragmentSet_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout volumeSet_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout sightSet_ = VK_NULL_HANDLE;
    std::uint32_t mostVolumes_ = 0;
    VkPipelineLayout simulationLayout_ = VK_NULL_HANDLE;     // frame, simulation, fragments
    VkPipelineLayout simulationDeepLayout_ = VK_NULL_HANDLE; // frame, simulation, deep
    VkPipelineLayout volumeLayout_ = VK_NULL_HANDLE;         // frame, volumes, fragments
    VkPipelineLayout volumeDeepLayout_ = VK_NULL_HANDLE;     // frame, volumes, deep
    VkPipelineLayout sightLayout_ = VK_NULL_HANDLE;
    VkPipeline sight_ = VK_NULL_HANDLE;
    VkPipelineLayout sortLayout_ = VK_NULL_HANDLE;
    VkPipeline sort_ = VK_NULL_HANDLE;
    VkPipeline dome_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout seenSet_ = VK_NULL_HANDLE;
    VkPipelineLayout seenLayout_ = VK_NULL_HANDLE;
    VkPipeline seenNext_ = VK_NULL_HANDLE;
    std::map<VkSampleCountFlagBits, VkPipeline> seenFirst_;
    VkPipelineLayout meshLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout deepLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout screenLayout_ = VK_NULL_HANDLE;
    VkSampler nearest_ = VK_NULL_HANDLE;
    VkSampler compare_ = VK_NULL_HANDLE;
    VkSampler environment_ = VK_NULL_HANDLE;
    VkSampler smooth_ = VK_NULL_HANDLE;
    VkSampler tiled_ = VK_NULL_HANDLE;
    VkSampler clamped_ = VK_NULL_HANDLE;
    std::map<ScenePassKey, VkRenderPass> passes_;
    std::map<ScenePipelineKey, VkPipeline> pipelines_;
    std::map<std::string, VkShaderModule> shaders_;
};
