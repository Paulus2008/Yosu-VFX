#pragma once

#include "DeepBuffers.h"

#include "backend/Color/ColorLut3D.h"
#include "backend/Deep/DeepRecipe.h"

#include <array>
#include <memory>
#include <vector>

// The steps of a deep graph as compute passes (Shaders/deep.comp). It only
// records: the renderer that owns it brings command buffer, descriptors and lock,
// and waits for nothing here. How many samples a step can make is known before it
// runs, so a whole graph is one submission.
class DeepCompositor final {
public:
    // A picture of a recipe on the device, by its row.
    struct Picture {
        VkImageView view = VK_NULL_HANDLE;
        int width = 0;
        int height = 0;
        VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
    };
    struct Recording {
        VkCommandBuffer command = VK_NULL_HANDLE;
        SceneDescriptors* descriptors = nullptr;
        std::uint64_t frame = 0;
        // Any small picture, ready to be read: a pass names every picture its
        // shader could read, also one it does not (SceneTextureCache::prepareBlanks).
        VkImageView blank = VK_NULL_HANDLE;
    };

    DeepCompositor(SceneGpu& gpu, DeepBufferPool& pool) : gpu_(gpu), pool_(pool) {}
    ~DeepCompositor(); // the device is idle

    bool initialize(QString* error);

    // Room for the offsets of a picture, all zero.
    bool begin(const Recording& to, int width, int height, DeepSamples* out, QString* error);
    // Counts to offsets. `included`: each its own count too (filled from behind).
    bool sum(const Recording& to, const DeepSamples& deep, bool included, QString* error);
    // What is opaque in a 3D render, `taps` to a pixel. `numbers`: normals and motion,
    // where the samples carry them.
    struct Opaque {
        Picture color;
        Picture distance;
        Picture numbers;
        int taps = 1;
    };
    // The way to a pixel at a distance of a metre: of the first one, what the next to the
    // right and the next one down add. And where the camera is.
    struct Rays {
        Vec3 first;
        Vec3 right;
        Vec3 down;
        Vec3 eye;
    };
    // How far one can see past what is opaque (0 = without end) into `image` (GENERAL).
    bool reach(const Recording& to, const DeepSamples& deep, const Opaque& opaque, VkImageView image, QString* error);
    // It is counted, and at the end put to the rest and every pixel sorted. What covers
    // some of the taps counts as much.
    bool countOpaque(const Recording& to, const DeepSamples& deep, const Opaque& opaque, QString* error);
    bool finishScene(const Recording& to, const DeepSamples& deep, const Opaque& opaque, const Rays& rays, QString* error);
    // Room for the numbers of `out`, none of them known.
    bool addNumbers(const Recording& to, DeepSamples* out, QString* error);

    // The nodes of `recipe`. `sources`: the samples of its Scene and File nodes, by
    // node; `pictures`: by picture row; `conversions`: of its Grade nodes, by node.
    bool compose(const Recording& to, const DeepRecipe& recipe, std::vector<DeepSamples> sources,
                 const std::vector<Picture>& pictures, const std::vector<std::shared_ptr<const ColorLut3D>>& conversions,
                 DeepSamples* out, QString* error);
    // What a camera sees, by SceneLayer; a null image is not written. In: any layout, out:
    // GENERAL.
    bool flatten(const Recording& to, const DeepSamples& deep, const std::array<GpuImage, SceneLayerCount>& images, QString* error);

    // Everything before is done, everything after sees it.
    static void barrier(VkCommandBuffer command);

private:
    enum class Pass : std::uint8_t { Scan, Scene, SceneTaps, Reach, ReachTaps, Picture, Place, Merge, Map, Flatten, Numbers };
    static constexpr std::size_t PassCount = 11;
    static constexpr std::uint32_t ValueCount = 18;
    struct Push {
        std::int32_t size[2] = {0, 0};
        std::int32_t mode = 0;
        std::int32_t count = 0;
        std::int32_t base = 0;
        std::int32_t above = 0;
        std::int32_t numbers = 0;
        std::array<float, ValueCount> values{};
    };
    struct Bindings {
        const DeepSamples* a = nullptr;
        const DeepSamples* b = nullptr;
        const DeepSamples* out = nullptr;
        VkBuffer lattice = VK_NULL_HANDLE;
        Picture pictures[3];
        VkImageView images[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    };

    VkPipeline pipeline(Pass pass, QString* error);
    // One dispatch per pixel tile (`groups` empty) or of so many groups.
    bool run(const Recording& to, Pass pass, const Push& push, const Bindings& bindings, QString* error, std::uint32_t groups = 0);
    static Bindings bindingsOf(const Opaque& opaque, const DeepSamples& deep);
    // Counting pass, sums, room for the samples and the pass itself.
    bool make(const Recording& to, Pass pass, Push push, Bindings bindings, std::uint64_t most, DeepSamples* out, QString* error);
    bool place(const Recording& to, const DeepSamples& in, const DeepRecipeNode* node, const Picture* where, int width, int height,
               DeepSamples* out, QString* error);
    // `in` to be written: itself if nobody else holds it, else a copy. Not its numbers.
    bool own(const Recording& to, DeepSamples* in, QString* error);
    VkBuffer latticeOf(const std::shared_ptr<const ColorLut3D>& lut, std::uint64_t frame, QString* error);

    SceneGpu& gpu_;
    DeepBufferPool& pool_;
    VkDescriptorSetLayout set_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkSampler nearest_ = VK_NULL_HANDLE;
    std::array<VkPipeline, PassCount> pipelines_{};
    struct Lattice {
        std::shared_ptr<const ColorLut3D> lut;
        GpuBuffer buffer;
    };
    std::vector<Lattice> lattices_; // the last ones used, front = oldest
};
