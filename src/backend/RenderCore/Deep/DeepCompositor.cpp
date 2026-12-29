#include "DeepCompositor.h"

#include "backend/Deep/DeepImage.h"

#include <QObject>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr std::uint32_t Group = 256; // entries a scan group sums
constexpr std::uint32_t Tile = 8;
constexpr std::uint32_t Across = 32768; // groups in a row of a scan dispatch
constexpr std::size_t Lattices = 4;
constexpr std::uint32_t Buffers = 10;
constexpr std::uint32_t FirstNumbers = 7;
constexpr std::uint32_t Pictures = 3;
constexpr std::uint32_t Images = 2;

struct Level {
    std::uint32_t base = 0;
    std::uint32_t count = 0;
};
// The offsets, the sums of their groups, the sums of those ...
std::vector<Level> levelsOf(std::uint32_t entries) {
    std::vector<Level> levels{{0, entries}};
    while (levels.back().count > Group) {
        const Level& last = levels.back();
        levels.push_back({last.base + last.count, (last.count + Group - 1) / Group});
    }
    return levels;
}

VkDeviceSize bytesOf(std::uint64_t samples) { return std::max<std::uint64_t>(samples, 1) * sizeof(DeepSample); }
VkDeviceSize bytesOfNumbers(std::uint64_t samples) { return std::max<std::uint64_t>(samples, 1) * sizeof(DeepNumbers); }

} // namespace

DeepCompositor::~DeepCompositor() {
    for (Lattice& entry : lattices_) {
        gpu_.destroy(entry.buffer);
    }
    for (VkPipeline pipeline : pipelines_) {
        if (pipeline) vkDestroyPipeline(gpu_.device(), pipeline, nullptr);
    }
    if (nearest_) vkDestroySampler(gpu_.device(), nearest_, nullptr);
    if (layout_) vkDestroyPipelineLayout(gpu_.device(), layout_, nullptr);
    if (set_) vkDestroyDescriptorSetLayout(gpu_.device(), set_, nullptr);
}

bool DeepCompositor::initialize(QString* error) {
    std::array<VkDescriptorSetLayoutBinding, Buffers + Pictures + Images> bindings{};
    for (std::uint32_t i = 0; i < bindings.size(); ++i) {
        const VkDescriptorType type = i < Buffers ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                      : i < Buffers + Pictures ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                                               : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[i] = {i, type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    }
    VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set.bindingCount = static_cast<std::uint32_t>(bindings.size());
    set.pBindings = bindings.data();
    if (!SceneGpu::check(vkCreateDescriptorSetLayout(gpu_.device(), &set, nullptr, &set_), "vkCreateDescriptorSetLayout", error)) {
        return false;
    }
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &set_;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &push;
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    return SceneGpu::check(vkCreatePipelineLayout(gpu_.device(), &layout, nullptr, &layout_), "vkCreatePipelineLayout", error) &&
           SceneGpu::check(vkCreateSampler(gpu_.device(), &sampler, nullptr, &nearest_), "vkCreateSampler", error);
}

VkPipeline DeepCompositor::pipeline(Pass pass, QString* error) {
    VkPipeline& made = pipelines_[static_cast<std::size_t>(pass)];
    if (made) {
        return made;
    }
    static constexpr const char* Names[PassCount] = {"scan", "scene", "scene_ms", "reach", "reach_ms", "picture", "place", "merge", "map", "flatten", "numbers"};
    const QByteArray code = gpu_.context().loadShader(
        QStringLiteral("deep.comp.%1.spv").arg(QLatin1String(Names[static_cast<std::size_t>(pass)])), error);
    const VkShaderModule module = code.isEmpty() ? VK_NULL_HANDLE : gpu_.context().createShaderModule(code, error);
    if (!module) {
        return VK_NULL_HANDLE;
    }
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = "main";
    info.layout = layout_;
    SceneGpu::check(vkCreateComputePipelines(gpu_.device(), VK_NULL_HANDLE, 1, &info, nullptr, &made), "vkCreateComputePipelines", error);
    vkDestroyShaderModule(gpu_.device(), module, nullptr);
    return made;
}

void DeepCompositor::barrier(VkCommandBuffer command) {
    VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    memory.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    memory.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &memory, 0,
                         nullptr, 0, nullptr);
}

bool DeepCompositor::run(const Recording& to, Pass pass, const Push& given, const Bindings& bindings, QString* error,
                         std::uint32_t groups) {
    Push push = given;
    const VkPipeline program = pipeline(pass, error);
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!program || !to.descriptors->allocate(set_, &set, error)) {
        return false;
    }
    std::array<VkDescriptorBufferInfo, Buffers> buffers{};
    std::array<VkDescriptorImageInfo, Pictures + Images> images{};
    std::array<VkWriteDescriptorSet, Buffers + Pictures + Images> writes{};
    std::uint32_t written = 0;
    const auto write = [&](std::uint32_t binding, VkDescriptorType type) -> VkWriteDescriptorSet& {
        VkWriteDescriptorSet& entry = writes[written++];
        entry.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        entry.dstSet = set;
        entry.dstBinding = binding;
        entry.descriptorCount = 1;
        entry.descriptorType = type;
        return entry;
    };
    // What this pass does not touch is still named by its shader: something valid.
    const DeepSamples* pairs[] = {bindings.a, bindings.b, bindings.out};
    const VkBuffer any = (bindings.out ? bindings.out : bindings.a)->offsets->buffer;
    const auto buffer = [&](std::uint32_t binding, VkBuffer handle) {
        buffers[binding] = {handle ? handle : any, 0, VK_WHOLE_SIZE};
        write(binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &buffers[binding];
    };
    for (std::uint32_t pair = 0; pair < 3; ++pair) {
        const DeepSamples* deep = pairs[pair];
        buffer(pair * 2, deep ? deep->offsets->buffer : VK_NULL_HANDLE);
        buffer(pair * 2 + 1, deep && deep->samples ? deep->samples->buffer : VK_NULL_HANDLE);
        buffer(FirstNumbers + pair, deep && deep->numbers ? deep->numbers->buffer : VK_NULL_HANDLE);
        push.numbers |= deep && deep->numbers ? 1 << pair : 0;
    }
    buffer(6, bindings.lattice);
    for (std::uint32_t i = 0; i < Pictures; ++i) {
        const Picture& picture = bindings.pictures[i];
        images[i] = picture.view ? VkDescriptorImageInfo{nearest_, picture.view, picture.layout}
                                 : VkDescriptorImageInfo{nearest_, to.blank, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        write(Buffers + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER).pImageInfo = &images[i];
    }
    for (std::uint32_t i = 0; i < Images; ++i) {
        if (const VkImageView view = bindings.images[i] ? bindings.images[i] : bindings.images[1 - i]) {
            images[Pictures + i] = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
            write(Buffers + Pictures + i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE).pImageInfo = &images[Pictures + i];
        }
    }
    vkUpdateDescriptorSets(gpu_.device(), written, writes.data(), 0, nullptr);
    vkCmdBindPipeline(to.command, VK_PIPELINE_BIND_POINT_COMPUTE, program);
    vkCmdBindDescriptorSets(to.command, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(to.command, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
    if (groups > 0) {
        vkCmdDispatch(to.command, std::min(groups, Across), (groups + Across - 1) / Across, 1);
    } else {
        vkCmdDispatch(to.command, (static_cast<std::uint32_t>(push.size[0]) + Tile - 1) / Tile,
                      (static_cast<std::uint32_t>(push.size[1]) + Tile - 1) / Tile, 1);
    }
    barrier(to.command);
    return true;
}

bool DeepCompositor::begin(const Recording& to, int width, int height, DeepSamples* out, QString* error) {
    *out = {};
    out->width = width;
    out->height = height;
    const std::vector<Level> levels = levelsOf(out->pixels() + 1);
    out->offsets = pool_.acquire((static_cast<VkDeviceSize>(levels.back().base) + levels.back().count) * sizeof(std::uint32_t), error);
    if (!out->offsets) {
        return false;
    }
    vkCmdFillBuffer(to.command, out->offsets->buffer, 0, (static_cast<VkDeviceSize>(out->pixels()) + 1) * sizeof(std::uint32_t), 0);
    barrier(to.command);
    return true;
}

bool DeepCompositor::sum(const Recording& to, const DeepSamples& deep, bool included, QString* error) {
    constexpr int Sum = 0;
    constexpr int Spread = 1;
    constexpr int Top = 2;
    constexpr int Included = 4;
    const std::vector<Level> levels = levelsOf(deep.pixels() + 1);
    Bindings bindings;
    bindings.out = &deep;
    const auto step = [&](std::size_t level, int mode) {
        Push push;
        push.mode = mode | (included && level == 0 && mode != Sum ? Included : 0);
        push.count = static_cast<std::int32_t>(levels[level].count);
        push.base = static_cast<std::int32_t>(levels[level].base);
        push.above = level + 1 < levels.size() ? static_cast<std::int32_t>(levels[level + 1].base) : 0;
        return run(to, Pass::Scan, push, bindings, error, (levels[level].count + Group - 1) / Group);
    };
    bool ok = true;
    for (std::size_t level = 0; ok && level + 1 < levels.size(); ++level) {
        ok = step(level, Sum);
    }
    ok = ok && step(levels.size() - 1, Top);
    for (std::size_t level = levels.size() - 1; ok && level-- > 0;) {
        ok = step(level, Spread);
    }
    return ok;
}

DeepCompositor::Bindings DeepCompositor::bindingsOf(const Opaque& opaque, const DeepSamples& deep) {
    Bindings bindings;
    bindings.out = &deep;
    bindings.pictures[0] = opaque.color;
    bindings.pictures[1] = opaque.distance;
    bindings.pictures[2] = opaque.numbers.view ? opaque.numbers : opaque.color; // as many taps
    return bindings;
}

bool DeepCompositor::reach(const Recording& to, const DeepSamples& deep, const Opaque& opaque, VkImageView image, QString* error) {
    Push push;
    push.size[0] = deep.width;
    push.size[1] = deep.height;
    push.count = opaque.taps;
    Bindings bindings = bindingsOf(opaque, deep);
    bindings.images[0] = image;
    return run(to, opaque.taps > 1 ? Pass::ReachTaps : Pass::Reach, push, bindings, error);
}

bool DeepCompositor::countOpaque(const Recording& to, const DeepSamples& deep, const Opaque& opaque, QString* error) {
    Push push;
    push.size[0] = deep.width;
    push.size[1] = deep.height;
    push.count = opaque.taps;
    return run(to, opaque.taps > 1 ? Pass::SceneTaps : Pass::Scene, push, bindingsOf(opaque, deep), error);
}

bool DeepCompositor::finishScene(const Recording& to, const DeepSamples& deep, const Opaque& opaque, const Rays& rays, QString* error) {
    Push push;
    push.size[0] = deep.width;
    push.size[1] = deep.height;
    push.count = opaque.taps;
    const Vec3 parts[4] = {rays.first, rays.right, rays.down, rays.eye};
    for (std::size_t i = 0; i < 4; ++i) {
        push.values[3 * i] = parts[i].x;
        push.values[3 * i + 1] = parts[i].y;
        push.values[3 * i + 2] = parts[i].z;
    }
    for (push.mode = 1; push.mode <= 2; ++push.mode) { // a pixel sorts only when its neighbour has its first place
        if (!run(to, opaque.taps > 1 ? Pass::SceneTaps : Pass::Scene, push, bindingsOf(opaque, deep), error)) {
            return false;
        }
    }
    return true;
}

bool DeepCompositor::addNumbers(const Recording& to, DeepSamples* out, QString* error) {
    out->numbers = pool_.acquire(bytesOfNumbers(out->most), error);
    if (!out->numbers) {
        return false;
    }
    vkCmdFillBuffer(to.command, out->numbers->buffer, 0, VK_WHOLE_SIZE, DeepNumbers::None);
    barrier(to.command);
    return true;
}

bool DeepCompositor::make(const Recording& to, Pass pass, Push push, Bindings bindings, std::uint64_t most, DeepSamples* out,
                          QString* error) {
    if (most > UINT32_MAX) {
        *error = QObject::tr("The deep picture would have more than four thousand million samples.");
        return false;
    }
    push.size[0] = out->width;
    push.size[1] = out->height;
    push.mode = 0;
    bindings.out = out;
    if (!begin(to, out->width, out->height, out, error) || !run(to, pass, push, bindings, error) || !sum(to, *out, false, error)) {
        return false;
    }
    out->most = most;
    out->samples = pool_.acquire(bytesOf(most), error);
    const bool carries = (bindings.a && bindings.a->numbers) || (bindings.b && bindings.b->numbers);
    out->numbers = carries && out->samples ? pool_.acquire(bytesOfNumbers(most), error) : nullptr;
    push.mode = 1;
    return out->samples && (!carries || out->numbers) && run(to, pass, push, bindings, error);
}

bool DeepCompositor::place(const Recording& to, const DeepSamples& in, const DeepRecipeNode* node, const Picture* where, int width,
                           int height, DeepSamples* out, QString* error) {
    namespace Values = DeepPlaceValues;
    // As a picture fits into another: whole, in the middle.
    const float size = node && node->values[Values::Size] > 0.0F ? node->values[Values::Size] : 1.0F;
    const float step = std::max(static_cast<float>(in.width) / static_cast<float>(width),
                                static_cast<float>(in.height) / static_cast<float>(height)) / size;
    const float right = node ? node->values[Values::Right] * static_cast<float>(width) : 0.0F;
    const float down = node ? -node->values[Values::Up] * static_cast<float>(height) : 0.0F;
    const auto firstOf = [step](int from, int to, float moved) { // pixels that fit whole stay whole
        const float middle = (static_cast<float>(from) - static_cast<float>(to) * step) * 0.5F;
        return (step == 1.0F ? std::floor(middle) : middle) - moved * step;
    };
    Push push;
    push.count = in.width;
    push.base = in.height;
    push.above = where ? 1 : 0;
    push.values[0] = push.values[1] = step;
    push.values[2] = where ? -right : firstOf(in.width, width, right);
    push.values[3] = where ? -down : firstOf(in.height, height, down);
    push.values[4] = node ? node->values[Values::Scale] : 1.0F;
    push.values[5] = node ? node->values[Values::Offset] : 0.0F;
    push.values[6] = 1.0F / step;
    Bindings bindings;
    bindings.a = &in;
    if (where) {
        bindings.pictures[0] = *where;
    }
    *out = {};
    out->width = width;
    out->height = height;
    // How often a pixel can be read each way: through a lens at most twice, else by all it
    // lies under in part.
    const auto isWhole = [](float value) { return std::fabs(value - std::round(value)) < 1.0F / 512.0F; };
    const bool whole = step == 1.0F && isWhole(push.values[2]) && isWhole(push.values[3]);
    const auto often = static_cast<std::uint64_t>(where ? 2.0F : whole ? 1.0F : std::ceil((1.0F + std::max(step, 1.0F)) / step));
    return make(to, Pass::Place, push, bindings, in.most * often * often, out, error);
}

bool DeepCompositor::own(const Recording& to, DeepSamples* in, QString* error) {
    if (in->samples.use_count() == 1) {
        return true;
    }
    DeepBufferPool::Buffer copy = pool_.acquire(bytesOf(in->most), error);
    if (!copy) {
        return false;
    }
    const VkBufferCopy all{0, 0, bytesOf(in->most)};
    vkCmdCopyBuffer(to.command, in->samples->buffer, copy->buffer, 1, &all);
    barrier(to.command);
    in->samples = std::move(copy);
    return true;
}

VkBuffer DeepCompositor::latticeOf(const std::shared_ptr<const ColorLut3D>& lut, std::uint64_t frame, QString* error) {
    const auto known = std::find_if(lattices_.begin(), lattices_.end(), [&lut](const Lattice& entry) { return entry.lut == lut; });
    if (known != lattices_.end()) {
        std::rotate(known, known + 1, lattices_.end());
        return lattices_.back().buffer.buffer;
    }
    const std::size_t points = lut->rgb.size() / 3;
    Lattice made;
    made.lut = lut;
    if (!gpu_.createBuffer((points + 1) * 4 * sizeof(float), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, SceneGpu::HostMemory, &made.buffer, error,
                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
        return VK_NULL_HANDLE;
    }
    auto* to = static_cast<float*>(made.buffer.mapped);
    const float shaper[4] = {static_cast<float>(lut->shaper.kind), lut->shaper.minimum, lut->shaper.maximum, 0.0F};
    std::memcpy(to, shaper, sizeof shaper);
    for (std::size_t point = 0; point < points; ++point) {
        std::memcpy(to + (point + 1) * 4, lut->rgb.data() + point * 3, 3 * sizeof(float));
    }
    if (lattices_.size() == Lattices) {
        gpu_.retire(lattices_.front().buffer, frame);
        lattices_.erase(lattices_.begin());
    }
    lattices_.push_back(std::move(made));
    return lattices_.back().buffer.buffer;
}

bool DeepCompositor::compose(const Recording& to, const DeepRecipe& recipe, std::vector<DeepSamples> sources,
                             const std::vector<Picture>& pictures,
                             const std::vector<std::shared_ptr<const ColorLut3D>>& conversions, DeepSamples* out, QString* error) {
    if (recipe.nodes.empty()) {
        *error = QObject::tr("There is no deep picture.");
        return false;
    }
    std::vector<DeepSamples> results(recipe.nodes.size());
    std::vector<std::size_t> lastUse(recipe.nodes.size());
    for (std::size_t i = 0; i < recipe.nodes.size(); ++i) {
        for (const std::int32_t input : recipe.nodes[i].inputs) {
            if (input >= 0) {
                lastUse[static_cast<std::size_t>(input)] = i;
            }
        }
    }
    const auto pictureOf = [&pictures](std::int32_t row) {
        return row >= 0 && static_cast<std::size_t>(row) < pictures.size() ? pictures[static_cast<std::size_t>(row)] : Picture{};
    };
    enum Mode { Grade = 0, Recolor = 1, Crop = 2, Holdout = 3 };
    for (std::size_t i = 0; i < recipe.nodes.size(); ++i) {
        const DeepRecipeNode& node = recipe.nodes[i];
        DeepSamples& result = results[i];
        std::array<DeepSamples, 2> in;
        for (std::size_t input = 0; input < in.size(); ++input) {
            if (node.inputs[input] >= 0) { // given on, so a step can write where it reads
                const auto row = static_cast<std::size_t>(node.inputs[input]);
                in[input] = results[row];
                if (lastUse[row] == i) {
                    results[row] = {};
                }
            }
        }
        const Picture first = pictureOf(node.sources[0]);
        const Picture second = pictureOf(node.sources[1]);
        Push push;
        Bindings bindings;
        std::copy(node.values.begin(), node.values.end(), push.values.begin());
        const auto map = [&](Mode mode) { // every sample by itself, where it is
            result = std::move(in[0]);
            if (!own(to, &result, error)) {
                return false;
            }
            push.mode = mode;
            push.size[0] = result.width;
            push.size[1] = result.height;
            bindings.out = &result;
            return run(to, Pass::Map, push, bindings, error);
        };
        bool ok = true;
        switch (node.op) {
        case DeepOp::Scene:
        case DeepOp::File:
            result = i < sources.size() ? std::move(sources[i]) : DeepSamples{};
            break;
        case DeepOp::Picture:
            if (first.view && second.view) {
                result.width = first.width;
                result.height = first.height;
                bindings.pictures[0] = first;
                bindings.pictures[1] = second;
                ok = make(to, Pass::Picture, push, bindings, result.pixels(), &result, error);
            }
            break;
        case DeepOp::Place:
            if (in[0]) { // where to look is a picture of the size wanted
                ok = place(to, in[0], &node, first.view ? &first : nullptr, first.view ? first.width : in[0].width,
                           first.view ? first.height : in[0].height, &result, error);
            }
            break;
        case DeepOp::Merge:
        case DeepOp::Holdout:
            if (!in[0] || !in[1]) { // one alone is the result; nothing held out of nothing
                result = in[0] ? std::move(in[0]) : node.op == DeepOp::Merge ? std::move(in[1]) : DeepSamples{};
                break;
            }
            if (in[1].width != in[0].width || in[1].height != in[0].height) {
                DeepSamples fitted;
                if (!place(to, in[1], nullptr, nullptr, in[0].width, in[0].height, &fitted, error)) {
                    return false;
                }
                in[1] = std::move(fitted);
            }
            bindings.b = &in[1];
            if (node.op == DeepOp::Holdout) {
                ok = map(Holdout);
            } else {
                bindings.a = &in[0];
                result.width = in[0].width;
                result.height = in[0].height;
                ok = make(to, Pass::Merge, push, bindings, in[0].most + in[1].most, &result, error);
            }
            break;
        case DeepOp::Grade:
            // The shader names the lattice also where it does not read it.
            if (in[0]) {
                const bool converts = i < conversions.size() && conversions[i];
                bindings.lattice = converts ? latticeOf(conversions[i], to.frame, error) : in[0].offsets->buffer;
                push.count = converts ? conversions[i]->size : 0;
                ok = bindings.lattice && map(Grade);
            }
            break;
        case DeepOp::Recolor:
            if (in[0] && first.view) {
                bindings.pictures[0] = first;
                ok = map(Recolor);
            } else {
                result = std::move(in[0]);
            }
            break;
        case DeepOp::Crop:
            ok = !in[0] || map(Crop);
            break;
        }
        if (!ok) {
            return false;
        }
    }
    *out = std::move(results.back());
    return true;
}

bool DeepCompositor::flatten(const Recording& to, const DeepSamples& deep, const std::array<GpuImage, SceneLayerCount>& images,
                             QString* error) {
    std::array<VkImageMemoryBarrier, SceneLayerCount> ready{};
    std::uint32_t count = 0;
    for (const GpuImage& image : images) {
        if (image) {
            VkImageMemoryBarrier& entry = ready[count++];
            entry.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            entry.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            entry.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            entry.srcQueueFamilyIndex = entry.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            entry.image = image.image;
            entry.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        }
    }
    vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, count, ready.data());
    Push push;
    push.size[0] = deep.width;
    push.size[1] = deep.height;
    Bindings bindings;
    bindings.out = &deep;
    const auto at = [&images](SceneLayer layer) -> const GpuImage& { return images[static_cast<std::size_t>(layer)]; };
    const GpuImage& picture = at(SceneLayer::Picture);
    const GpuImage& distance = at(SceneLayer::Depth);
    if (picture || distance) { // the shader names both: the one that is not wanted stands in
        push.mode = (picture ? 1 : 0) | (distance ? 2 : 0);
        bindings.images[0] = picture ? picture.view : distance.view;
        bindings.images[1] = distance ? distance.view : picture.view;
        if (!run(to, Pass::Flatten, push, bindings, error)) {
            return false;
        }
    }
    constexpr SceneLayer Numbered[] = {SceneLayer::Normal, SceneLayer::Position, SceneLayer::Velocity};
    for (push.mode = 0; push.mode < 3; ++push.mode) {
        const GpuImage& image = at(Numbered[push.mode]);
        bindings.images[0] = bindings.images[1] = image.view;
        if (image && !run(to, Pass::Numbers, push, bindings, error)) {
            return false;
        }
    }
    return true;
}
