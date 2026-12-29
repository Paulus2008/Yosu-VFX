#include "SimulationPainter.h"

#include "backend/Scene3D/Model/Hash64.h"
#include "backend/Scene3D/Render/SceneClusters.h"
#include "backend/Simulation/LifeCurves.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace {

constexpr std::size_t MostShadowViews = 16; // of more, spheres are not asked which of them see them
constexpr std::size_t KeptLights = 16;
constexpr int MostLit = 160; // cells of the light along an edge, half as many as the volume has at most
constexpr int MostSky = 64;
constexpr std::uint64_t LightShare = 8; // of the free memory the light of one volume may take
constexpr int LightSlabs = VolumeSolver::LightsASlab;
constexpr int Knots = 32; // of a ray through the volumes, where discs look; a power of two
constexpr int SightSlices = Knots + Knots / 4; // and where they lie (scene3d_volume.comp)
constexpr std::uint64_t MostSight = std::uint64_t(160) << 20; // bytes: large pictures look at it more coarsely

struct LookRecord { // std430, Shaders/Scene3D/splats.glsl
    static constexpr int Samples = 128;
    float shape[4];
    std::int32_t kind[4];
    float color[Samples][4];
    float form[Samples][4];
};
static_assert(sizeof(LookRecord) == 32 + 2 * 128 * 16, "std430 layout of ParticleLook");
constexpr std::int32_t Hidden = 3;
struct SimulationRecord {
    float model[16];
    float nextModel[16];
    float time[4];
};
static_assert(sizeof(SimulationRecord) == 144, "std430 layout of Simulation");
struct VolumeRecord { // std430, Shaders/Scene3D/volumes.glsl
    float gridFromWorld[16];
    float model[16];
    float nextModel[16];
    float grid[4];
    float smoke[4];
    float fire[4];
    float shadow[4];
    float moved[4];
    std::int32_t light[4];
    float scatter[4];
    std::int32_t skySlices;
    float heatLight;
    std::int32_t unused[2];
    std::int32_t box[8]; // of the bricks there are: VolumeBricks::Head
};
static_assert(sizeof(VolumeRecord) == 352, "std430 layout of VolumeRecord");
struct VolumeTable { // the records follow it
    float worldFromClip[16];
    std::int32_t count[4];
};
static_assert(sizeof(VolumeTable) == 80, "std430 layout of Volumes");

void put(const Mat4& matrix, float* out) { std::memcpy(out, matrix.m.data(), sizeof(float) * 16); }
Mat4 matrixOf(const float* values) {
    Mat4 matrix;
    std::copy(values, values + 16, matrix.m.begin());
    return matrix;
}

float smoothFade(float t, float in, float out) {
    return (in > 0.0F ? std::min(t / in, 1.0F) : 1.0F) * (out > 0.0F ? std::min((1.0F - t) / out, 1.0F) : 1.0F);
}

// The look of a system over the life of its particles, its Age node applied.
LookRecord lookOf(const SimulationMoment& now, const SimulationMoment::System& system, float larger) {
    using namespace ParticleLook;
    const SimulationRow& row = now.rows[static_cast<std::size_t>(system.emitter)];
    const float* v = row.values.data() + particleLookOf(row.op);
    const SimulationRow* age = system.age >= 0 ? &now.rows[static_cast<std::size_t>(system.age)] : nullptr;
    const LifeCurves curves = age ? LifeCurves::parse(age->text) : LifeCurves();
    const auto from = age ? static_cast<LifeColor>(std::clamp(static_cast<int>(std::lround(age->values[AgeValues::Color])), 0, 2)) : LifeColor::Emitter;
    const float intensity = age ? age->values[AgeValues::Intensity] : 1.0F;
    const float spin = age ? age->values[AgeValues::Spin] * 0.01745329252F : 0.0F;

    LookRecord look{};
    look.shape[0] = v[SizeVariation];
    look.shape[1] = v[Streak];
    look.shape[2] = v[Elongation];
    look.shape[3] = age ? age->values[AgeValues::SpinVariation] : 0.0F;
    look.kind[0] = system.shown ? std::clamp(static_cast<int>(std::lround(v[Kind])), 0, 2) : Hidden;
    look.kind[3] = static_cast<std::int32_t>(std::lround(row.values[static_cast<std::size_t>(particleSeedOf(row.op))]));
    float turned = 0.0F;
    for (int i = 0; i < LookRecord::Samples; ++i) {
        constexpr float Width = 1.0F / (LookRecord::Samples - 1);
        const float t = static_cast<float>(i) * Width;
        float emission = v[Emission];
        std::array<float, 3> color{};
        for (std::size_t c = 0; c < 3; ++c) {
            color[c] = (v[ColorBirth + c] + (v[ColorDeath + c] - v[ColorBirth + c]) * t) * (age ? intensity : 1.0F);
        }
        float own = emission / (1.0F + emission);
        if (from == LifeColor::Ramp) {
            color = curves.colorAt(t);
            std::transform(color.begin(), color.end(), color.begin(), [intensity](float c) { return c * intensity; });
        } else if (from == LifeColor::BlackBody) { // it glows as hot as it is
            const float share = curves.valueAt(LifeCurves::Temperature, t);
            color = LifeCurves::blackBody(age->values[AgeValues::Temperature] * share);
            const float power = intensity * std::min(share * share * share * share, 1.0e4F);
            std::transform(color.begin(), color.end(), color.begin(), [power](float c) { return c * power; });
            own = 1.0F;
        }
        for (std::size_t c = 0; c < 3; ++c) {
            look.color[i][c] = color[c] * (1.0F + emission);
        }
        look.color[i][3] = v[Opacity] * smoothFade(t, v[FadeIn], v[FadeOut]) * curves.valueAt(LifeCurves::Opacity, t);
        look.form[i][0] = (v[SizeBirth] + (v[SizeDeath] - v[SizeBirth]) * t) * larger * curves.valueAt(LifeCurves::Scale, t);
        look.form[i][1] = turned;
        look.form[i][2] = own;
        look.form[i][3] = v[Tint];
        turned += spin * Width * curves.valueAt(LifeCurves::Spin, t + 0.5F * Width);
    }
    return look;
}

VkImageMemoryBarrier toGeneral(VkImage image) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return barrier;
}
void makeReady(VkCommandBuffer command, VkImage image) {
    const VkImageMemoryBarrier ready = toGeneral(image);
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &ready);
}

} // namespace

SimulationPainter::~SimulationPainter() {
    for (Light& light : lights_) {
        gpu_.destroy(light.image);
    }
    gpu_.destroy(blankField_);
    gpu_.destroy(sight_);
    if (smooth_) vkDestroySampler(gpu_.device(), smooth_, nullptr);
}

bool SimulationPainter::initialize(const SimulationSolver::Recording& to, QString* error) {
    if (!smooth_) {
        VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
        // Beyond the grid there is nothing.
        sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        sampler.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        if (!SceneGpu::check(vkCreateSampler(gpu_.device(), &sampler, nullptr, &smooth_), "vkCreateSampler", error)) {
            return false;
        }
    }
    if (!blankField_) {
        GpuImageShape shape;
        shape.format = VolumeBricks::FieldFormat;
        shape.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        shape.width = shape.height = shape.depth = 1;
        if (!gpu_.createImage(shape, &blankField_, error)) {
            return false;
        }
    }
    makeReady(to.command, blankField_.image);
    const VkClearColorValue nothing{};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(to.command, blankField_.image, VK_IMAGE_LAYOUT_GENERAL, &nothing, 1, &all);
    SimulationSolver::barrier(to.command);
    return true;
}

namespace {
// How fine light is worked out over a volume: along each edge `most` at most.
std::array<int, 3> litCells(const SimulationGrid& grid, int most) {
    const float share = std::min(0.5F, static_cast<float>(most) / static_cast<float>(*std::max_element(grid.size, grid.size + 3)));
    std::array<int, 3> cells{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        cells[axis] = std::max(static_cast<int>(static_cast<float>(grid.size[axis]) * share), 4);
    }
    return cells;
}
} // namespace

bool SimulationPainter::lightOf(const SimulationSolver::Recording& to, const SceneFrameData& frame, const Medium& medium, LightGrid* out, QString* error) {
    const SimulationGrid& grid = medium.state.grid;
    const Mat4& world = medium.simulation.world;
    // Lights in cells of the grid.
    const Mat4 cells = scaling({1.0F / grid.voxel, 1.0F / grid.voxel, 1.0F / grid.voxel}) * translation(grid.origin * -1.0F) * inverted(world);
    std::vector<VolumeSolver::Light> lights;
    *out = {&blankField_, std::vector<std::int32_t>(frame.lights.size(), -1), 1, 1};
    const std::array<int, 3> size = litCells(grid, MostLit);
    // As many as there is room for, the brightest at the volume first.
    const VkDeviceSize slab = static_cast<VkDeviceSize>(size[0]) * static_cast<VkDeviceSize>(size[1]) * static_cast<VkDeviceSize>(size[2]) * 8;
    const std::uint64_t slabs = std::min<std::uint64_t>(gpu_.context().limits().maxImageDimension3D / static_cast<std::uint32_t>(size[2]),
                                                        gpu_.context().availableDeviceMemory() / LightShare / slab);
    std::vector<std::pair<float, std::size_t>> order;
    const Vec3 half = Vec3{static_cast<float>(grid.size[0]), static_cast<float>(grid.size[1]), static_cast<float>(grid.size[2])} * (0.5F * grid.voxel);
    const Vec3 middle = transformPoint(world, grid.origin + half);
    const float radius = length(transformVector(world, half));
    for (std::size_t i = 0; i < frame.lights.size(); ++i) {
        const LightRecord& light = frame.lights[i];
        const float power = std::max({light.color[0], light.color[1], light.color[2]});
        const float away = std::max(length(Vec3{light.position[0], light.position[1], light.position[2]} - middle) - radius, 0.1F * radius);
        if (light.position[3] == 0.0F || light.reach[0] <= 0.0F || away < light.reach[0]) {
            order.emplace_back(light.position[3] == 0.0F ? power : power / std::max(away * away, 1e-4F), i);
        }
    }
    const auto fitting = static_cast<std::size_t>(std::max<std::uint64_t>(slabs, 1) * LightSlabs);
    if (order.size() > fitting) {
        std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        order.resize(fitting);
    }
    for (const auto& chosen : order) {
        const LightRecord& light = frame.lights[chosen.second];
        out->places[chosen.second] = static_cast<std::int32_t>(lights.size());
        const bool parallel = light.position[3] == 0.0F;
        const Vec3 at = parallel ? transformVector(cells, {-light.direction[0], -light.direction[1], -light.direction[2]})
                                 : transformPoint(cells, {light.position[0], light.position[1], light.position[2]});
        lights.push_back({at.x, at.y, at.z, parallel ? 0.0F : 1.0F});
    }
    return lights.empty() || shine(to, medium, lights, size, 1.0F, out, error);
}

bool SimulationPainter::skyOf(const SimulationSolver::Recording& to, const Medium& medium, LightGrid* out, QString* error) {
    const Mat4 cells = inverted(medium.simulation.world);
    std::vector<VolumeSolver::Light> ways; // Volumes/scattering.glsl
    for (int i = 0; i < 8; ++i) {
        const Vec3 way = transformVector(cells, {(i & 1) == 0 ? -1.0F : 1.0F, (i & 2) == 0 ? -1.0F : 1.0F, (i & 4) == 0 ? -1.0F : 1.0F});
        ways.push_back({way.x, way.y, way.z, 0.0F});
    }
    *out = {&blankField_, {}, 1, 1};
    return shine(to, medium, ways, litCells(medium.state.grid, MostSky), 4.0F, out, error);
}

bool SimulationPainter::shine(const SimulationSolver::Recording& to, const Medium& medium, const std::vector<VolumeSolver::Light>& lights, const std::array<int, 3>& cells,
                              float stride, LightGrid* out, QString* error) {
    out->slices = cells[2];
    out->slabs = (static_cast<std::int32_t>(lights.size()) + LightSlabs - 1) / LightSlabs;
    Hasher64 hasher(medium.content);
    hasher.add(medium.absorption);
    hasher.add(stride);
    hasher.addArray(lights);
    const std::uint64_t key = hasher.value() | 1U;
    const auto known = std::find_if(lights_.begin(), lights_.end(), [key](const Light& l) { return l.key == key; });
    if (known != lights_.end()) {
        known->frame = to.frame;
        out->image = &known->image;
        return true;
    }
    const int size[3] = {cells[0], cells[1], out->slices * out->slabs};
    // Take over the longest unused; the recordings follow each other, so nobody reads it any more.
    Light* target = nullptr;
    for (Light& light : lights_) {
        const bool fits = light.image.width == size[0] && light.image.height == size[1] && light.image.depth == size[2];
        target = light.frame != to.frame && fits && (!target || light.frame < target->frame) ? &light : target;
    }
    if (!target || lights_.size() < KeptLights) {
        if (lights_.size() >= KeptLights) {
            const auto oldest = std::min_element(lights_.begin(), lights_.end(), [](const Light& a, const Light& b) { return a.frame < b.frame; });
            if (oldest->frame != to.frame) {
                gpu_.retire(oldest->image, to.frame);
                lights_.erase(oldest);
            }
        }
        GpuImageShape shape;
        shape.format = VolumeBricks::FieldFormat;
        shape.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
        shape.width = size[0];
        shape.height = size[1];
        shape.depth = size[2];
        Light made;
        if (!gpu_.createImage(shape, &made.image, error)) {
            return false;
        }
        makeReady(to.command, made.image.image);
        lights_.push_back(made);
        target = &lights_.back();
    }
    target->key = 0;
    target->frame = to.frame;
    if (!solver_.volumes().light(to, medium.state, medium.absorption, lights, target->image, out->slices, stride, error)) {
        return false;
    }
    target->key = key;
    out->image = &target->image;
    return true;
}

bool SimulationPainter::prepareVolumes(const SimulationSolver::Recording& to, const SceneFrameData& frame, const std::vector<const SimulationState*>& states,
                                       VkImageView opaqueDistance, QString* error) {
    VolumeTable table{};
    put(inverted(matrixOf(frame.camera.viewProjection)), table.worldFromClip);
    std::vector<VolumeRecord> records;
    std::vector<Mat4> worlds; // from the unit cube
    std::vector<VkDescriptorImageInfo> fields;
    const auto add = [&](const SceneSimulationDraw& simulation, const SimulationState& state, std::size_t index) {
        const SimulationMoment& now = *simulation.recipe->now;
        const VolumeState& volume = state.volumes[index];
        const SimulationRow& row = now.rows[static_cast<std::size_t>(now.volumes[index].solver)];
        const float* v = row.values.data() + volumeLookOf(row.op);
        const SimulationGrid& grid = volume.grid;
        VolumeRecord record{};
        const Vec3 whole = Vec3{static_cast<float>(grid.size[0]), static_cast<float>(grid.size[1]), static_cast<float>(grid.size[2])} * grid.voxel;
        put(scaling({1.0F / whole.x, 1.0F / whole.y, 1.0F / whole.z}) * translation(grid.origin * -1.0F) * inverted(simulation.world), record.gridFromWorld);
        worlds.push_back(simulation.world * translation(grid.origin) * scaling(whole));
        put(simulation.world, record.model);
        put(simulation.nextWorld, record.nextModel);
        const float scale = std::cbrt(std::abs(determinant3(simulation.world)));
        for (int axis = 0; axis < 3; ++axis) {
            record.grid[axis] = static_cast<float>(grid.size[axis]);
            record.smoke[axis] = v[VolumeLook::SmokeColor + axis];
            record.shadow[axis] = v[VolumeLook::Absorption + axis];
        }
        record.grid[3] = grid.voxel * scale;
        record.moved[0] = simulation.later / whole.x;
        record.moved[1] = simulation.later / whole.y;
        record.moved[2] = simulation.later / whole.z;
        record.moved[3] = simulation.later != 0.0F ? 1.0F : 0.0F;
        record.smoke[3] = v[VolumeLook::Thickness] / std::max(scale, 1e-6F); // as thick however large it is shown
        record.shadow[3] = v[VolumeLook::ObjectShadow];
        record.fire[0] = v[VolumeLook::Fire];
        record.fire[1] = v[VolumeLook::FireTemperature];
        record.fire[2] = v[VolumeLook::Shadow];
        record.fire[3] = static_cast<float>(1.0 / std::max(simulation.recipe->framesPerSecond, 1.0));
        record.heatLight = v[VolumeLook::HeatLight];
        std::copy_n(v + VolumeLook::Scattering, 4, record.scatter);
        Hasher64 content(state.content);
        content.add(index);
        const Medium medium{simulation, volume, content.value(), v[VolumeLook::Thickness]};
        LightGrid light{&blankField_, std::vector<std::int32_t>(frame.lights.size(), -1), 1, 1};
        LightGrid sky{&blankField_, {}, 0, 1};
        const bool dark = frame.isHoldout(); // smoke only hides there
        if (!dark && !lightOf(to, frame, medium, &light, error)) {
            return false;
        }
        const VkImageView lit = light.image->view; // the next may make the list longer
        const bool shaded = !dark && frame.camera.counts[2] != 0 && v[VolumeLook::SkyShadow] > 0.0F;
        if (shaded) {
            Medium thinner = medium;
            thinner.absorption *= v[VolumeLook::SkyShadow];
            if (!skyOf(to, thinner, &sky, error)) {
                return false;
            }
        }
        record.light[0] = static_cast<std::int32_t>(light.places.size());
        record.light[1] = light.slices;
        record.light[2] = light.slabs;
        record.light[3] = static_cast<std::int32_t>(volumes_.lists.size());
        for (const std::int32_t place : light.places) {
            volumes_.lists.push_back(static_cast<std::uint32_t>(place));
        }
        record.skySlices = sky.slices;
        // One that follows another has no velocity of its own.
        const std::int32_t guide = now.volumes[index].guide;
        const VolumeState& moves = guide >= 0 ? state.volumes[static_cast<std::size_t>(guide)] : volume;
        for (const VkImageView view : {volume.table.view, volume.scalars.view, moves.velocity ? moves.table.view : blankField_.view,
                                       moves.velocity ? moves.velocity.view : blankField_.view}) {
            fields.push_back({VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL});
        }
        for (const VkImageView view : {lit, sky.image->view}) {
            volumes_.lights.push_back({VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL});
        }
        volumes_.boxes.push_back({volume.bricks.buffer,
                                  {offsetof(VolumeBricks::Head, low), sizeof(VolumeTable) + records.size() * sizeof(VolumeRecord) + offsetof(VolumeRecord, box), sizeof(VolumeRecord::box)}});
        records.push_back(record);
        return true;
    };
    for (std::size_t i = 0; i < states.size(); ++i) {
        const SceneSimulationDraw& simulation = frame.simulations[i];
        const std::size_t count = states[i] && simulation.volume ? std::min(states[i]->volumes.size(), simulation.recipe->now->volumes.size()) : 0;
        for (std::size_t index = 0; index < count && records.size() < pipelines_.mostVolumes(); ++index) {
            if (simulation.recipe->now->volumes[index].shown && !states[i]->volumes[index].isEmpty() && !add(simulation, *states[i], index)) {
                return false;
            }
        }
    }
    volumes_.count = static_cast<std::int32_t>(records.size());
    table.count[0] = volumes_.count;
    table.count[2] = SceneClusters::addVolumes(frame, worlds, &volumes_.lists);
    volumes_.table.resize(sizeof table + records.size() * sizeof(VolumeRecord));
    std::memcpy(volumes_.table.data(), &table, sizeof table);
    if (records.empty()) {
        return true;
    }
    std::memcpy(volumes_.table.data() + sizeof table, records.data(), records.size() * sizeof(VolumeRecord));
    if (!to.descriptors->allocate(pipelines_.volumeSet(), &volumes_.set, error, static_cast<std::uint32_t>(fields.size()))) {
        return false;
    }
    const VkDescriptorImageInfo distance{pipelines_.nearest(), opaqueDistance ? opaqueDistance : to.blank, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo inGrid{smooth_, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    constexpr std::array<VkDescriptorType, 3> Types{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE};
    const std::array<const VkDescriptorImageInfo*, 3> infos{&distance, &inGrid, fields.data()};
    std::array<VkWriteDescriptorSet, 3> writes{};
    for (std::uint32_t b = 0; b < writes.size(); ++b) {
        writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[b].dstSet = volumes_.set;
        writes[b].dstBinding = b;
        writes[b].descriptorCount = b == 2 ? static_cast<std::uint32_t>(fields.size()) : 1;
        writes[b].descriptorType = Types[b];
        writes[b].pImageInfo = infos[b];
    }
    vkUpdateDescriptorSets(gpu_.device(), static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return true;
}

bool SimulationPainter::ensureSight(const SimulationSolver::Recording& to, int width, int height, QString* error) {
    int coarser = 2;
    const auto across = [&coarser](int pixels) { return std::max((pixels + coarser - 1) / coarser, 1); };
    while (static_cast<std::uint64_t>(across(width)) * static_cast<std::uint64_t>(across(height)) * SightSlices * 8 > MostSight) {
        ++coarser;
    }
    sightFrame_ = to.frame;
    if (sight_ && sight_.width == across(width) && sight_.height == across(height)) {
        return true;
    }
    gpu_.retire(sight_, to.frame);
    GpuImageShape shape;
    shape.format = VolumeBricks::FieldFormat;
    shape.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    shape.width = across(width);
    shape.height = across(height);
    shape.depth = SightSlices;
    if (!gpu_.createImage(shape, &sight_, error)) {
        return false;
    }
    makeReady(to.command, sight_.image);
    return true;
}

bool SimulationPainter::look(const SimulationSolver::Recording& to, VkDescriptorSet blocks, QString* error) {
    if (!volumes_.sight) {
        return true;
    }
    const VkPipeline pipeline = pipelines_.sight(error);
    VkDescriptorSet target = VK_NULL_HANDLE;
    if (!pipeline || !to.descriptors->allocate(pipelines_.sightSet(), &target, error)) {
        return false;
    }
    const VkDescriptorImageInfo image{VK_NULL_HANDLE, sight_.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = target;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(gpu_.device(), 1, &write, 0, nullptr);
    const VkDescriptorSet sets[3] = {blocks, volumes_.set, target};
    const ScenePush push;
    SimulationSolver::barrier(to.command);
    vkCmdBindPipeline(to.command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(to.command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_.sightLayout(), 0, 3, sets, 0, nullptr);
    vkCmdPushConstants(to.command, pipelines_.sightLayout(), VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
    vkCmdDispatch(to.command, (static_cast<std::uint32_t>(sight_.width) + 7) / 8, (static_cast<std::uint32_t>(sight_.height) + 7) / 8, 1);
    SimulationSolver::barrier(to.command);
    return true;
}

void SimulationPainter::trim(std::uint64_t frame) {
    if (sight_ && sightFrame_ < frame) {
        gpu_.retire(sight_, sightFrame_);
    }
    for (Light& light : lights_) {
        if (light.frame < frame) {
            gpu_.retire(light.image, light.frame);
        }
    }
    lights_.erase(std::remove_if(lights_.begin(), lights_.end(), [frame](const Light& light) { return light.frame < frame; }), lights_.end());
}

bool SimulationPainter::describe(const SimulationSolver::Recording& to, const std::vector<const SceneFrameData*>& moments, const std::vector<const SimulationState*>& states,
                                 Shown* shown, Drawn* out, QString* error) {
    const SceneFrameData& frame = *moments.front();
    std::vector<LookRecord> looks;
    std::vector<SimulationRecord> records;
    Hasher64 content;
    float later = 0.0F;
    for (std::size_t i = 0; i < states.size(); ++i) {
        const SceneSimulationDraw& simulation = frame.simulations[i];
        if (!states[i] || !simulation.particles) {
            continue;
        }
        const SimulationState& state = *states[i];
        const SimulationMoment& now = *simulation.recipe->now;
        // Fewer of them in a draft: each as much larger as it takes to fill the same.
        const float larger = std::cbrt(state.particleShare);
        const std::size_t known = looks.size();
        bool solid = false;
        Shown::Part part{&state, {}};
        // Also of those nobody sees: a look has the same place at every moment.
        for (std::size_t s = 0; s < state.systems.size() && s < now.systems.size(); ++s) {
            const bool grains = now.rows[static_cast<std::size_t>(now.systems[s].emitter)].op == SimulationOp::Granular;
            LookRecord look = lookOf(now, now.systems[s], grains ? static_cast<float>(simulation.recipe->voxelShare) : larger);
            const ParticleSystem& system = state.systems[s];
            look.kind[2] = static_cast<std::int32_t>(records.size());
            ParticleSplats::Stretch& stretch = part.stretches.emplace_back();
            stretch.window = {system.base, 0, static_cast<std::uint32_t>(system.capacity), 0};
            stretch.capacity = system.capacity;
            stretch.look = static_cast<std::int32_t>(looks.size());
            stretch.discs = look.kind[0] != static_cast<int>(ParticleLookKind::Solid);
            stretch.count = look.kind[0] == Hidden ? 0U : static_cast<std::uint32_t>(system.used());
            looks.push_back(look);
            if (stretch.count > 0) {
                shown->particles += system.used();
                solid = solid || !stretch.discs;
                out->soft = out->soft || stretch.discs;
            }
        }
        if (part.stretches.empty()) {
            continue;
        }
        SimulationRecord record{};
        put(simulation.world, record.model);
        put(simulation.nextWorld, record.nextModel);
        record.time[0] = static_cast<float>(1.0 / std::max(simulation.recipe->framesPerSecond, 1.0));
        record.time[1] = simulation.later;
        for (const SceneFrameData* moment : moments) {
            later = std::max(later, std::abs(moment->simulations[i].later));
        }
        if (solid) {
            out->solid = true;
            content.add(state.content);
            content.addBytes(&looks[known], (looks.size() - known) * sizeof(LookRecord));
            content.add(record);
            out->content = content.value() | 1U;
        }
        records.push_back(record);
        shown->parts.push_back(std::move(part));
    }
    if (shown->particles == 0) {
        return true;
    }
    std::vector<std::array<float, 16>> views;
    bool shadows = false;
    bool everywhere = false;
    const auto look = [&views](const auto& matrix) { std::copy(std::begin(matrix), std::end(matrix), views.emplace_back().begin()); };
    for (const SceneFrameData* moment : moments) {
        look(moment->camera.viewProjection);
        shadows = shadows || !moment->shadows.empty() || moment->domeRadius > 0.0F;
        everywhere = everywhere || moment->domeRadius > 0.0F || moment->shadows.size() * moments.size() > MostShadowViews;
    }
    for (const SceneFrameData* moment : moments) {
        for (std::size_t i = 0; i < moment->shadows.size() && !everywhere; ++i) {
            look(moment->shadows[i].viewProjection);
        }
    }
    const VkDeviceSize alignment = std::max<VkDeviceSize>(gpu_.context().limits().minStorageBufferOffsetAlignment, 16);
    const auto aligned = [alignment](VkDeviceSize bytes) { return (bytes + alignment - 1) / alignment * alignment; };
    const VkDeviceSize lookBytes = looks.size() * sizeof(LookRecord);
    const VkDeviceSize recordBytes = records.size() * sizeof(SimulationRecord);
    const VkDeviceSize viewBytes = views.size() * sizeof(views[0]);
    const VkDeviceSize second = aligned(lookBytes);
    const VkDeviceSize third = second + aligned(recordBytes);
    GpuBuffer blocks;
    if (!gpu_.createBuffer(third + viewBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, SceneGpu::HostMemory, &blocks, error, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
        return false;
    }
    auto* bytes = static_cast<unsigned char*>(blocks.mapped);
    std::memcpy(bytes, looks.data(), lookBytes);
    std::memcpy(bytes + second, records.data(), recordBytes);
    std::memcpy(bytes + third, views.data(), viewBytes);
    out->scene.looks = ComputeBinding::of(blocks.buffer, 0, lookBytes);
    out->scene.simulations = ComputeBinding::of(blocks.buffer, second, recordBytes);
    out->scene.views = ComputeBinding::of(blocks.buffer, third, viewBytes);
    out->scene.viewCount = everywhere ? 0 : static_cast<std::int32_t>(views.size());
    out->scene.cameraCount = static_cast<std::int32_t>(moments.size());
    out->scene.spare = later;
    gpu_.retire(blocks, to.frame);
    return true;
}

bool SimulationPainter::isPaged(const std::vector<const SimulationState*>& states) {
    return std::any_of(states.begin(), states.end(), [](const SimulationState* state) { return state && state->pages; });
}
bool SimulationPainter::isCrowded(const SceneFrameData& frame, const std::vector<const SimulationState*>& states) const {
    std::int64_t particles = 0;
    for (std::size_t i = 0; i < states.size(); ++i) {
        if (states[i] && frame.simulations[i].particles) {
            for (const ParticleSystem& system : states[i]->systems) {
                particles += system.used();
            }
        }
    }
    return particles > 0 && particles > splats_.room();
}
bool SimulationPainter::gathered(const SimulationSolver::Recording& to, const std::vector<const SceneFrameData*>& moments, const std::vector<const SimulationState*>& states,
                                 Drawn* out, QString* error) {
    Shown shown;
    *out = {};
    out->list = gathered_.list;
    return !out->list || describe(to, moments, states, &shown, out, error);
}
bool SimulationPainter::gather(const SimulationSolver::Recording& to, const std::vector<const SceneFrameData*>& moments, const std::vector<const SimulationState*>& states,
                               bool everywhere, bool counting, QString* error) {
    gathered_ = {};
    Drawn drawn;
    Shown shown;
    SimulationSolver::barrier(to.command);
    if (!describe(to, moments, states, &shown, &drawn, error)) {
        return false;
    }
    if (shown.particles == 0) {
        return true;
    }
    if (everywhere) {
        drawn.scene.viewCount = drawn.scene.cameraCount = 0;
    }
    if (!(counting ? splats_.beginCount(to, &gathered_.list, error) : splats_.begin(to, std::min(shown.particles, expected_.value_or(shown.particles)), &gathered_.list, error))) {
        return false;
    }
    for (const Shown::Part& part : shown.parts) {
        if (!part.state->pages && !splats_.cull(to, drawn.scene, gathered_.list, part.state->particles.buffer, part.stretches, error)) {
            return false;
        }
    }
    gathered_.scene = drawn.scene;
    gathered_.shown = std::move(shown);
    return true;
}
bool SimulationPainter::gatherPages(const std::vector<const SimulationState*>& states, VkImageView blank, std::uint64_t frame, QString* error) {
    if (!gathered_.list || !isPaged(states)) {
        return true;
    }
    for (const Shown::Part& part : gathered_.shown.parts) {
        if (!part.state->pages) {
            continue;
        }
        std::vector<bool> wanted(part.state->systems.size(), false);
        for (std::size_t s = 0; s < part.stretches.size(); ++s) {
            wanted[s] = part.stretches[s].count > 0;
        }
        const auto cull = [&](const ComputeRecording& to, VkBuffer words, std::size_t system, const ParticleSolver::Window& window, std::uint32_t first, std::uint32_t count,
                              QString* why) {
            ParticleSplats::Stretch stretch = part.stretches[system];
            stretch.window = window;
            stretch.first = first;
            stretch.count = count;
            return splats_.cull(to, gathered_.scene, gathered_.list, words, {stretch}, why);
        };
        if (!solver_.pager().visit(*part.state->pages, part.state->systems, wanted, blank, frame, cull, error)) {
            return false;
        }
    }
    return true;
}

bool SimulationPainter::prepareParticles(const SimulationSolver::Recording& to, const SceneFrameData& frame, const std::vector<const SimulationState*>& states,
                                         bool sorted, Drawn* out, QString* error) {
    Shown shown;
    if (!describe(to, {&frame}, states, &shown, out, error)) {
        return false;
    }
    if (shown.particles == 0) {
        return true;
    }
    out->list = gathered_.list;
    if (!out->list) {
        if (!splats_.begin(to, shown.particles, &out->list, error)) {
            return false;
        }
        for (const Shown::Part& part : shown.parts) {
            if (!splats_.cull(to, out->scene, out->list, part.state->particles.buffer, part.stretches, error)) {
                return false;
            }
        }
    }
    volumes_.sight = volumes_.count > 0 && sorted && out->soft;
    return splats_.finish(to, out->scene, out->list, error) && (!volumes_.sight || ensureSight(to, frame.width, frame.height, error)) && bindParticles(to, out, error);
}

bool SimulationPainter::bindParticles(const SimulationSolver::Recording& to, Drawn* drawn, QString* error) {
    const ComputeBinding splats = ComputeBinding::of(drawn->list.splats->buffer, 0, drawn->list.splatBytes());
    const std::array<ComputeBinding, 5> bindings{drawn->scene.looks, drawn->scene.simulations, splats,
                                                 drawn->list.order ? ComputeBinding::of(*drawn->list.order) : splats, // else not read
                                                 ComputeBinding::sampled(pipelines_.smooth(), volumes_.sight ? sight_.view : blankField_.view)};
    if (!to.descriptors->allocate(pipelines_.simulationSet(), &drawn->set, error)) {
        return false;
    }
    std::array<VkWriteDescriptorSet, 5> writes{};
    for (std::size_t i = 0; i < writes.size(); ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = drawn->set;
        writes[i].dstBinding = static_cast<std::uint32_t>(i);
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = bindings[i].type;
        writes[i].pBufferInfo = &bindings[i].buffer;
        writes[i].pImageInfo = &bindings[i].image;
    }
    vkUpdateDescriptorSets(gpu_.device(), static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return true;
}

bool SimulationPainter::order(const SimulationSolver::Recording& to, const SceneFrameData& frame, VkImageView depth, int samples, Drawn* drawn, QString* error) {
    if (!drawn->soft) {
        return true;
    }
    ParticleSplats::Behind behind;
    behind.depth = ComputeBinding::sampled(pipelines_.nearest(), depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    behind.samples = samples;
    behind.width = frame.width;
    behind.height = frame.height;
    std::copy(std::begin(frame.camera.viewProjection), std::end(frame.camera.viewProjection), behind.clip.begin());
    SimulationSolver::barrier(to.command);
    return splats_.sort(to, drawn->scene, behind, &drawn->list, error) && bindParticles(to, drawn, error);
}

bool SimulationPainter::prepare(const SimulationSolver::Recording& to, const SceneFrameData& frame, const std::vector<const SimulationState*>& states,
                                VkImageView opaqueDistance, bool sorted, Drawn* drawn, QString* error) {
    *drawn = {};
    if (!initialize(to, error)) {
        return false;
    }
    volumes_ = {};
    volumes_.table.assign(sizeof(VolumeTable) + sizeof(VolumeRecord), 0);
    volumes_.lists = frame.lists;
    if (std::none_of(states.begin(), states.end(), [](const SimulationState* s) { return s != nullptr; })) {
        return true;
    }
    SimulationSolver::barrier(to.command);
    if (!prepareVolumes(to, frame, states, opaqueDistance, error)) {
        return false;
    }
    if (!prepareParticles(to, frame, states, sorted, drawn, error)) {
        return false;
    }
    if (volumes_.sight) {
        reinterpret_cast<VolumeTable*>(volumes_.table.data())->count[1] = Knots;
    }
    SimulationSolver::barrier(to.command);
    return true;
}

bool SimulationPainter::draw(VkCommandBuffer command, const Drawn& drawn, SceneProgram program, const ScenePassKey& pass,
                             const ScenePush& push, VkDescriptorSet blocks, VkDescriptorSet set2, QString* error) {
    const bool volume = program >= SceneProgram::VolumeData;
    const bool discs = program >= SceneProgram::DiscMedia && !volume;
    if (volume ? volumes_.count == 0 : !(discs ? drawn.soft : drawn.solid)) {
        return true;
    }
    const VkPipeline pipeline = pipelines_.pipeline({program, pass, CullingMode::DoubleSided, false}, error);
    if (!pipeline) {
        return false;
    }
    const bool deep = pass.pass == ScenePass::DeepLayers;
    const VkPipelineLayout layout = volume ? (deep ? pipelines_.volumeDeepLayout() : pipelines_.volumeLayout())
                                           : (deep ? pipelines_.simulationDeepLayout() : pipelines_.simulationLayout());
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &blocks, 0, nullptr);
    vkCmdPushConstants(command, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, volume ? &volumes_.set : &drawn.set, 0, nullptr);
    if (set2) {
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 2, 1, &set2, 0, nullptr);
    }
    if (volume) {
        vkCmdDraw(command, 3, 1, 0, 0);
    } else {
        ParticleSplats::draw(command, drawn.list,
                             program == SceneProgram::DiscMedia ? ParticleSplats::Draw::SortedDiscs : discs ? ParticleSplats::Draw::Discs : ParticleSplats::Draw::Spheres);
    }
    return true;
}
