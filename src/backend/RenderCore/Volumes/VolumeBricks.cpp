#include "VolumeBricks.h"

#include <QObject>

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace {

constexpr VkBufferUsageFlags ListUsage =
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr VkImageUsageFlags FieldUsage =
    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr std::int32_t Around = 10;          // cells kept round what is there: the air it pushes
constexpr std::int32_t LeastRoom = VolumeState::Layer; // as much as a dense grid of 128^3
constexpr std::int32_t Groups = 256;         // BrickGroups of bricks.glsl

std::uint32_t groupsOf(std::int32_t bricks) { return static_cast<std::uint32_t>((bricks + 3) / 4); }

} // namespace

struct VolumeBricks::Push { // Shaders/volume_bricks.comp
    std::int32_t across[4];
    std::int32_t low[4];
    float cells;
    std::int32_t around;
    std::int32_t flows;
};

VolumeState::Report VolumeState::report(std::uint64_t finished) const {
    Report latest;
    for (std::size_t i = 0; reports.mapped && i < Reports; ++i) {
        if (sent[i].frame > 0 && sent[i].frame <= finished && (latest.frame == 0 || sent[i].step > latest.step)) {
            VolumeBricks::Head head;
            std::memcpy(&head, static_cast<const unsigned char*>(reports.mapped) + i * sizeof head, sizeof head);
            latest = {sent[i].frame, sent[i].step, head.used, head.lost};
        }
    }
    return latest;
}

VolumeBricks::VolumeBricks(SceneGpu& gpu)
    : gpu_(gpu), programs_(gpu,
                           {{{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                              VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                              VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
                             sizeof(Push)}},
                           {{"volume_bricks.comp.keep", 0}, {"volume_bricks.comp.box", 0}, {"volume_bricks.comp.free", 0}, {"volume_bricks.comp.take", 0},
                            {"volume_bricks.comp.count", 0}, {"volume_bricks.comp.clear", 0}, {"volume_bricks.comp.see", 0}}) {}
VolumeBricks::~VolumeBricks() {
    dropScratch(UINT64_MAX);
    if (nearest_) vkDestroySampler(gpu_.device(), nearest_, nullptr);
}
void VolumeBricks::dropScratch(std::uint64_t frame) {
    if (used_ <= frame) {
        gpu_.retire(marks_, used_);
    }
}

// --- memory -----------------------------------------------------------------------

void VolumeBricks::makeReady(VkCommandBuffer command, const std::vector<VkImage>& images) {
    std::vector<VkImageMemoryBarrier> barriers;
    for (VkImage image : images) {
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barriers.push_back(barrier);
    }
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, static_cast<std::uint32_t>(barriers.size()), barriers.data());
}

VkBufferImageCopy VolumeBricks::regionOf(std::int32_t slot, VkDeviceSize offset) {
    constexpr std::int32_t B = VolumeState::Brick;
    VkBufferImageCopy region{};
    region.bufferOffset = offset;
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageOffset = {slot % VolumeState::Across * B, slot / VolumeState::Across % VolumeState::Across * B, slot / VolumeState::Layer * B};
    region.imageExtent = {B, B, B};
    return region;
}

bool VolumeBricks::createAtlas(std::int32_t room, VkFormat format, bool roomy, GpuImage* out, QString* error) {
    GpuImageShape shape;
    shape.format = format;
    shape.usage = FieldUsage;
    shape.roomy = roomy;
    shape.width = shape.height = VolumeState::Across * VolumeState::Brick;
    shape.depth = (room + VolumeState::Layer - 1) / VolumeState::Layer * VolumeState::Brick;
    return gpu_.createImage(shape, out, error);
}

std::int32_t VolumeBricks::roomOf(const SimulationGrid& grid, std::uint64_t sources, float spare) {
    constexpr std::uint64_t Cells = std::uint64_t(VolumeState::Brick) * VolumeState::Brick * VolumeState::Brick;
    const std::uint64_t whole = grid.voxels() / Cells + 1;
    const auto wanted = static_cast<std::uint64_t>(static_cast<double>(std::max<std::uint64_t>(sources * 3, LeastRoom)) * static_cast<double>(spare));
    const std::uint64_t layers = (std::min(whole, wanted) + VolumeState::Layer - 1) / VolumeState::Layer;
    return static_cast<std::int32_t>(layers * VolumeState::Layer);
}

bool VolumeBricks::allocate(const ComputeRecording& to, bool flows, VolumeState* state, QString* error) {
    if (static_cast<std::uint32_t>(state->room / VolumeState::Layer * VolumeState::Brick) > gpu_.context().limits().maxImageDimension3D) {
        *error = QObject::tr("The volume is too large for this GPU.");
        return false;
    }
    const std::uint64_t cells = static_cast<std::uint64_t>(state->room) * VolumeState::Brick * VolumeState::Brick * VolumeState::Brick;
    const std::uint64_t needed = cells * (flows ? 20 : 8) + state->domain() * 4;
    if (needed > gpu_.roomForFields()) {
        *error = QObject::tr("The simulation needs %1 MB, more than the GPU has free.").arg(needed >> 20);
        return false;
    }
    GpuImageShape table;
    table.format = NumberFormat;
    table.usage = FieldUsage;
    table.width = state->across(0);
    table.height = state->across(1);
    table.depth = state->across(2);
    const bool ok = createAtlas(state->room, FieldFormat, false, &state->scalars, error) &&
                    (!flows || (createAtlas(state->room, NumberFormat, false, &state->pressure, error) && createAtlas(state->room, FieldFormat, true, &state->velocity, error))) &&
                    gpu_.createImage(table, &state->table, error) &&
                    gpu_.createBuffer(sizeof(Head) + static_cast<VkDeviceSize>(state->room) * sizeof(Row), ListUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &state->bricks, error) &&
                    gpu_.createBuffer(sizeof(Head) * VolumeState::Reports, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &state->reports, error);
    if (!ok) {
        retire(*state, to.frame);
        return false;
    }
    std::vector<VkImage> images{state->scalars.image, state->table.image};
    if (flows) {
        images.insert(images.end(), {state->velocity.image, state->pressure.image});
    }
    makeReady(to.command, images);
    return true;
}

void VolumeBricks::retire(VolumeState& state, std::uint64_t frame) {
    for (GpuImage* image : {&state.scalars, &state.velocity, &state.pressure, &state.table}) {
        gpu_.retire(*image, frame);
    }
    gpu_.retire(state.bricks, frame);
    gpu_.retire(state.reports, frame);
    state.sent = {};
}

void VolumeBricks::clear(const ComputeRecording& to, const VolumeState& state) const {
    const VkClearColorValue nothing{};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    for (const GpuImage* image : {&state.scalars, &state.velocity, &state.pressure, &state.table}) {
        if (*image) {
            vkCmdClearColorImage(to.command, image->image, VK_IMAGE_LAYOUT_GENERAL, &nothing, 1, &all);
        }
    }
    vkCmdFillBuffer(to.command, state.bricks.buffer, 0, VK_WHOLE_SIZE, 0);
    ComputePrograms::barrier(to.command);
}

bool VolumeBricks::grow(const ComputeRecording& to, std::uint64_t sources, VolumeState* state, QString* error) {
    const VolumeState::Report known = state->report(to.finished);
    const auto unknown = static_cast<double>(1 + std::count_if(state->sent.begin(), state->sent.end(), [&](const VolumeState::Sent& s) { return s.frame > to.finished; }));
    const double wanted = (known.used * (1.25 + 0.1 * unknown) + 256.0 * unknown) * static_cast<double>(state->spare);
    const double most = static_cast<double>(state->domain() + 1);
    const auto needed = static_cast<std::int64_t>(std::min(std::max(wanted, static_cast<double>(sources)), most));
    if (needed <= state->room) {
        return true;
    }
    const auto layers = static_cast<std::int32_t>((std::min(std::max(static_cast<double>(needed), state->room * 1.5), most) + VolumeState::Layer - 1) / VolumeState::Layer);
    VolumeState larger = *state;
    larger.room = layers * VolumeState::Layer;
    for (GpuImage* image : {&larger.scalars, &larger.velocity, &larger.pressure}) {
        *image = {};
    }
    larger.bricks = {};
    std::vector<VkImage> made;
    const auto atlas = [&](const GpuImage& old, bool roomy, GpuImage* out) {
        if (!old) {
            return true;
        }
        if (!createAtlas(larger.room, old.format, roomy, out, error)) {
            return false;
        }
        made.push_back(out->image);
        return true;
    };
    if (!atlas(state->scalars, false, &larger.scalars) || !atlas(state->pressure, false, &larger.pressure) || !atlas(state->velocity, true, &larger.velocity) ||
        !gpu_.createBuffer(sizeof(Head) + static_cast<VkDeviceSize>(larger.room) * sizeof(Row), ListUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &larger.bricks, error)) {
        for (GpuImage* image : {&larger.scalars, &larger.velocity, &larger.pressure}) {
            gpu_.retire(*image, to.frame);
        }
        gpu_.retire(larger.bricks, to.frame);
        return false;
    }
    makeReady(to.command, made);
    ComputePrograms::barrier(to.command);
    for (const auto& [from, into] : {std::pair(&state->scalars, &larger.scalars), std::pair(&state->velocity, &larger.velocity), std::pair(&state->pressure, &larger.pressure)}) {
        if (*from) {
            VkImageCopy all{};
            all.srcSubresource = all.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            all.extent = {static_cast<std::uint32_t>(from->width), static_cast<std::uint32_t>(from->height), static_cast<std::uint32_t>(from->depth)};
            vkCmdCopyImage(to.command, from->image, VK_IMAGE_LAYOUT_GENERAL, into->image, VK_IMAGE_LAYOUT_GENERAL, 1, &all);
            gpu_.retire(*from, to.frame);
        }
    }
    const VkBufferCopy lists{0, 0, state->bricks.size};
    vkCmdCopyBuffer(to.command, state->bricks.buffer, larger.bricks.buffer, 1, &lists);
    gpu_.retire(state->bricks, to.frame);
    ComputePrograms::barrier(to.command);
    *state = larger;
    return true;
}

// --- which are there ----------------------------------------------------------------

VolumeBricks::Push VolumeBricks::pushOf(const VolumeState& state) const {
    Push push{};
    for (int axis = 0; axis < 3; ++axis) {
        push.across[axis] = state.across(axis);
    }
    push.across[3] = state.room;
    push.around = Around;
    push.flows = state.velocity ? 1 : 0;
    return push;
}

bool VolumeBricks::bind(const ComputeRecording& to, const VolumeState& state, VkDescriptorSet* out, QString* error) {
    if (!nearest_) {
        VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (!SceneGpu::check(vkCreateSampler(gpu_.device(), &sampler, nullptr, &nearest_), "vkCreateSampler", error)) {
            return false;
        }
    }
    const VkImageView velocity = state.velocity ? state.velocity.view : state.scalars.view; // else nobody looks
    const VkImageView pressure = state.pressure ? state.pressure.view : state.table.view;
    return programs_.bind(to, 0,
                          {ComputeBinding::of(state.bricks), ComputeBinding::of(marks_), ComputeBinding::stored(state.table.view), ComputeBinding::sampled(nearest_, state.scalars.view),
                           ComputeBinding::sampled(nearest_, velocity), ComputeBinding::stored(state.scalars.view), ComputeBinding::stored(velocity), ComputeBinding::stored(pressure)},
                          out, error);
}

bool VolumeBricks::begin(const ComputeRecording& to, const VolumeState& state, QString* error) {
    const VkDeviceSize bytes = state.domain() * 4;
    used_ = to.frame;
    if (marks_.size < bytes) {
        gpu_.retire(marks_, used_);
        if (!gpu_.createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &marks_, error)) {
            return false;
        }
    }
    for (std::size_t program = Keep; program <= See; ++program) {
        if (!programs_.prepare(program, error)) {
            return false;
        }
    }
    vkCmdFillBuffer(to.command, marks_.buffer, 0, bytes, 0);
    ComputePrograms::barrier(to.command);
    return true;
}

bool VolumeBricks::keep(const ComputeRecording& to, const VolumeState& state, double seconds, QString* error) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!bind(to, state, &set, error)) {
        return false;
    }
    Push push = pushOf(state);
    push.cells = static_cast<float>(seconds) / state.grid.voxel;
    programs_.dispatchIndirect(to.command, Keep, set, &push, state.bricks.buffer, offsetof(Head, all));
    return true;
}

bool VolumeBricks::ask(const ComputeRecording& to, const VolumeState& state, const std::vector<Box>& boxes, QString* error) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (boxes.empty()) {
        return true;
    }
    if (!bind(to, state, &set, error)) {
        return false;
    }
    for (const Box& box : boxes) {
        Push push = pushOf(state);
        std::uint32_t groups[3];
        for (std::size_t axis = 0; axis < 3; ++axis) {
            push.low[axis] = std::max(box.low[axis], 0);
            groups[axis] = groupsOf(std::max(std::min(box.high[axis], push.across[axis] - 1) - push.low[axis] + 1, 0));
        }
        if (groups[0] * groups[1] * groups[2] > 0) {
            programs_.dispatch(to.command, Ask, set, &push, groups[0], groups[1], groups[2]);
        }
    }
    return true;
}

bool VolumeBricks::update(const ComputeRecording& to, const VolumeState& state, bool drops, QString* error) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!bind(to, state, &set, error)) {
        return false;
    }
    const Push push = pushOf(state);
    const std::uint32_t groups[3] = {groupsOf(push.across[0]), groupsOf(push.across[1]), groupsOf(push.across[2])};
    ComputePrograms::barrier(to.command);
    vkCmdFillBuffer(to.command, state.bricks.buffer, offsetof(Head, used), 4, 0);
    vkCmdFillBuffer(to.command, state.bricks.buffer, offsetof(Head, newOnes), 16, 0);
    vkCmdFillBuffer(to.command, state.bricks.buffer, offsetof(Head, low), 16, 1023);
    vkCmdFillBuffer(to.command, state.bricks.buffer, offsetof(Head, high), 16, 0);
    ComputePrograms::barrier(to.command);
    if (drops) {
        programs_.dispatch(to.command, Free, set, &push, groups[0], groups[1], groups[2]);
        ComputePrograms::barrier(to.command);
    }
    programs_.dispatch(to.command, Take, set, &push, groups[0], groups[1], groups[2]);
    ComputePrograms::barrier(to.command);
    programs_.dispatch(to.command, Count, set, &push, 1);
    ComputePrograms::barrier(to.command);
    programs_.dispatchIndirect(to.command, Clear, set, &push, state.bricks.buffer, offsetof(Head, newOnes));
    ComputePrograms::barrier(to.command);
    return true;
}

bool VolumeBricks::see(const ComputeRecording& to, const VolumeState& state, QString* error) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!bind(to, state, &set, error)) {
        return false;
    }
    const Push push = pushOf(state);
    programs_.dispatchIndirect(to.command, See, set, &push, state.bricks.buffer, offsetof(Head, all));
    ComputePrograms::barrier(to.command);
    return true;
}

// --- from and to the CPU --------------------------------------------------------------

bool VolumeBricks::load(const ComputeRecording& to, const VolumeFrame& frame, VolumeState* state, QString* error) {
    const std::vector<std::int32_t>& bricks = frame.bricks;
    const auto count = static_cast<std::int32_t>(bricks.size());
    const bool flows = !frame.velocity.empty();
    if (!(frame.grid == state->grid) || frame.isEmpty()) {
        *error = QObject::tr("The volume does not fit its grid.");
        return false;
    }
    if (count + 1 > state->room || (flows && !state->velocity)) {
        VolumeState larger;
        larger.grid = frame.grid;
        larger.room = (count + 1 + VolumeState::Layer - 1) / VolumeState::Layer * VolumeState::Layer;
        larger.spare = state->spare;
        if (!allocate(to, flows, &larger, error)) {
            return false;
        }
        retire(*state, to.frame);
        *state = larger;
    }
    const auto domain = static_cast<std::size_t>(state->domain());
    const VkDeviceSize field = bricks.size() * VolumeFrame::BrickBytes;
    const VkDeviceSize table = field * (flows ? 2 : 1);
    const VkDeviceSize lists = table + domain * 4;
    const VkDeviceSize rows = sizeof(Head) + bricks.size() * sizeof(Row);
    GpuBuffer staging;
    if (!gpu_.createBuffer(lists + rows, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SceneGpu::HostMemory, &staging, error)) {
        return false;
    }
    auto* bytes = static_cast<unsigned char*>(staging.mapped);
    std::memcpy(bytes, frame.scalars.data(), field);
    if (flows && count > 0) {
        std::memcpy(bytes + field, frame.velocity.data(), field);
    }
    const std::int32_t across = state->across(0);
    const std::int32_t up = state->across(1);
    auto* entries = reinterpret_cast<float*>(bytes + table);
    std::fill_n(entries, domain, 0.0F);
    Head head{};
    head.used = head.given = static_cast<std::uint32_t>(count);
    head.all[0] = static_cast<std::uint32_t>(std::min(count, Groups));
    head.all[1] = static_cast<std::uint32_t>((count + Groups - 1) / Groups);
    head.all[2] = 1;
    std::fill_n(head.low, 3, 1023);
    auto* list = reinterpret_cast<Row*>(bytes + lists + sizeof(Head));
    std::vector<VkBufferImageCopy> regions(bricks.size());
    for (std::int32_t i = 0; i < count; ++i) {
        const std::int32_t b = bricks[static_cast<std::size_t>(i)];
        const std::int32_t at[3] = {b % across, b / across % up, b / (across * up)};
        const std::int32_t slot = i + 1;
        entries[b] = static_cast<float>(slot);
        list[i] = {static_cast<std::uint32_t>(at[0] | (at[1] << 10) | (at[2] << 20)), static_cast<std::uint32_t>(slot), 0, 0};
        regions[static_cast<std::size_t>(i)] = regionOf(slot, static_cast<VkDeviceSize>(i) * VolumeFrame::BrickBytes);
    }
    std::memcpy(bytes + lists, &head, sizeof head);

    clear(to, *state);
    if (count > 0) {
        vkCmdCopyBufferToImage(to.command, staging.buffer, state->scalars.image, VK_IMAGE_LAYOUT_GENERAL, static_cast<std::uint32_t>(regions.size()), regions.data());
        if (flows) {
            for (VkBufferImageCopy& region : regions) {
                region.bufferOffset += field;
            }
            vkCmdCopyBufferToImage(to.command, staging.buffer, state->velocity.image, VK_IMAGE_LAYOUT_GENERAL, static_cast<std::uint32_t>(regions.size()), regions.data());
        }
        VkBufferImageCopy whole{};
        whole.bufferOffset = table;
        whole.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        whole.imageExtent = {static_cast<std::uint32_t>(across), static_cast<std::uint32_t>(up), static_cast<std::uint32_t>(state->across(2))};
        vkCmdCopyBufferToImage(to.command, staging.buffer, state->table.image, VK_IMAGE_LAYOUT_GENERAL, 1, &whole);
        const VkBufferCopy copy{lists, 0, rows};
        vkCmdCopyBuffer(to.command, staging.buffer, state->bricks.buffer, 1, &copy);
    }
    gpu_.retire(staging, to.frame);
    ComputePrograms::barrier(to.command);
    return begin(to, *state, error) && see(to, *state, error);
}

void VolumeBricks::report(const ComputeRecording& to, std::int32_t step, VolumeState* state) const {
    const std::size_t slot = static_cast<std::size_t>(step) % VolumeState::Reports;
    const VkBufferCopy head{0, slot * sizeof(Head), sizeof(Head)};
    ComputePrograms::barrier(to.command);
    vkCmdCopyBuffer(to.command, state->bricks.buffer, state->reports.buffer, 1, &head);
    VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
    state->sent[slot] = {to.frame, step};
}
