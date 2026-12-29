#pragma once

#include "backend/Color/ColorGpuShader.h"

#include <QString>

#include <vulkan/vulkan.h>

#include <memory>
#include <string>

class VulkanContext;

// The GPU resources of an OpenColorIO shader program (ColorGpuProgram) on
// the shared device: per stage a uniform buffer and the lookup textures,
// bound as descriptor sets 1 (input -> working) and 2 (working -> output).
// Set 0 belongs to the shader that includes the stages.
class VulkanColorStages final {
public:
    explicit VulkanColorStages(std::shared_ptr<VulkanContext> context);
    ~VulkanColorStages();
    VulkanColorStages(const VulkanColorStages&) = delete;
    VulkanColorStages& operator=(const VulkanColorStages&) = delete;

    // Uploads the program's uniforms and textures (synchronously) and writes
    // the descriptor sets. False and *error when the device cannot hold them
    // (e.g. no linear filtering of float textures).
    bool create(const ColorGpuProgram& program, QString* error);

    // GLSL for both stages: OCIO's code, or a pass-through for an identity
    // stage, so fxOcioToWorking() and fxOcioToOutput() always exist.
    std::string shaderSource() const;
    // Layouts of sets 1 and 2, for the pipeline layout.
    const VkDescriptorSetLayout* setLayouts() const;
    static constexpr std::uint32_t SetCount = 2;
    // Binds sets 1 and 2 for a compute pipeline with that layout.
    void bind(VkCommandBuffer command, VkPipelineLayout layout) const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
