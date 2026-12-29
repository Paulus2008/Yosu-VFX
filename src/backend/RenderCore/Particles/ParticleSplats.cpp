#include "ParticleSplats.h"

#include <algorithm>

namespace {

constexpr VkDeviceSize Counters = 32; // words: spheres, discs, sorted discs, unused; arguments of the draws and dispatches
constexpr VkDeviceSize FirstDraw = 4;
constexpr VkDeviceSize DiscGroups = 16;
constexpr VkDeviceSize SortedGroups = 20;
constexpr std::uint32_t Group = 256;
constexpr std::uint32_t MostGroups = 4096; // of a dispatch: a million places
constexpr int Tile = 8;
constexpr int Bits = 28; // of the distance
constexpr std::uint64_t LeastSplats = 1 << 16;

struct CullPush { // Shaders/particle_cull.comp
    std::uint32_t base, span, first;
    std::int32_t count, look, discs, views;
    std::uint32_t capacity;
    float keep, spare;
};
struct SortPush { // Shaders/particle_sort.comp
    float clip[16];
    std::int32_t size[2];
    std::int32_t tiles[2];
    std::uint32_t capacity;
    std::int32_t shift;
};

std::vector<ComputePrograms::Layout> layouts() {
    constexpr VkDescriptorType Buffer = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    return {{std::vector<VkDescriptorType>(7, Buffer), sizeof(CullPush)},
            {{Buffer, Buffer, Buffer, Buffer, Buffer, Buffer, Buffer, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER}, sizeof(SortPush)}};
}

} // namespace

ParticleSplats::ParticleSplats(SceneGpu& gpu, DeepBufferPool& pool)
    : gpu_(gpu), pool_(pool), programs_(gpu, layouts(),
                                        {{"particle_cull.comp.mark", CullLayout}, {"particle_cull.comp.sum", CullLayout}, {"particle_cull.comp.write", CullLayout},
                                         {"particle_cull.comp.arguments", CullLayout}, {"particle_sort.comp.tiles", SortLayout}, {"particle_sort.comp.tiles_ms", SortLayout},
                                         {"particle_sort.comp.keys", SortLayout}, {"particle_sort.comp.count", SortLayout}, {"particle_sort.comp.sum", SortLayout},
                                         {"particle_sort.comp.scatter", SortLayout}}) {}

std::int64_t ParticleSplats::room() const {
    // A splat takes 48 bytes, and to sort it twice 8: a third of the free memory for all.
    const std::uint64_t free = std::min(gpu_.context().availableDeviceMemory(), gpu_.mostForSplats());
    const std::uint64_t most = std::min<std::uint64_t>(free / 3 / 64, (gpu_.context().limits().maxStorageBufferRange - 256) / 48);
    return std::min(static_cast<std::int64_t>(std::max(most, LeastSplats)), MostSplats);
}

bool ParticleSplats::open(const ComputeRecording& to, List* list, QString* error) {
    const VkDeviceSize alignment = 256;
    if (!(list->splats = pool_.acquire((list->splatBytes() + alignment - 1) / alignment * alignment, error)) ||
        !(list->counters = pool_.acquire(Counters * sizeof(std::uint32_t), error)) || !(list->groups = pool_.acquire(MostGroups * sizeof(std::uint32_t), error))) {
        return false;
    }
    vkCmdFillBuffer(to.command, list->counters->buffer, 0, Counters * sizeof(std::uint32_t), 0);
    ComputePrograms::barrier(to.command);
    return true;
}

bool ParticleSplats::beginCount(const ComputeRecording& to, List* out, QString* error) {
    *out = {};
    out->capacity = INT32_MAX;
    out->counts = true;
    return open(to, out, error);
}

bool ParticleSplats::begin(const ComputeRecording& to, std::int64_t particles, List* out, QString* error) {
    *out = {};
    const std::int64_t capacity = std::max<std::int64_t>(std::min(particles, room()), 1);
    out->capacity = static_cast<std::uint32_t>(capacity);
    out->keep = particles > capacity ? 0.98F * static_cast<float>(static_cast<double>(capacity) / static_cast<double>(particles)) : 1.0F;
    return open(to, out, error);
}

bool ParticleSplats::cull(const ComputeRecording& to, const Scene& scene, const List& list, VkBuffer words, const std::vector<Stretch>& stretches, QString* error) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!programs_.prepare(Mark, error) || !programs_.prepare(Sum, error) || !programs_.prepare(Write, error) ||
        !programs_.bind(to, CullLayout, {ComputeBinding::of(words), scene.looks, scene.simulations, ComputeBinding::of(list.splats->buffer, 0, list.splatBytes()),
                                         ComputeBinding::of(*list.counters), ComputeBinding::of(*list.groups), scene.views}, &set, error)) {
        return false;
    }
    for (const Stretch& stretch : stretches) {
        CullPush push{};
        push.base = stretch.window.base;
        push.span = static_cast<std::uint32_t>(ParticleChunk::spanOf(stretch.capacity));
        push.look = stretch.look;
        push.discs = stretch.discs ? 1 : 0;
        push.views = stretch.discs ? scene.cameraCount : scene.viewCount;
        push.capacity = list.capacity;
        push.keep = list.keep;
        push.spare = scene.spare;
        for (std::uint32_t done = 0; done < stretch.count; done += MostGroups * Group) {
            push.first = stretch.first + done;
            push.count = static_cast<std::int32_t>(std::min(stretch.count - done, MostGroups * Group));
            const std::uint32_t groups = (static_cast<std::uint32_t>(push.count) + Group - 1) / Group;
            programs_.dispatch(to.command, Mark, set, &push, groups);
            ComputePrograms::barrier(to.command);
            programs_.dispatch(to.command, Sum, set, &push, 1);
            ComputePrograms::barrier(to.command);
            if (!list.counts) {
                programs_.dispatch(to.command, Write, set, &push, groups);
                ComputePrograms::barrier(to.command);
            }
        }
    }
    return true;
}

bool ParticleSplats::finish(const ComputeRecording& to, const Scene& scene, const List& list, QString* error) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    const ComputeBinding splats = ComputeBinding::of(list.splats->buffer, 0, list.splatBytes());
    if (!programs_.prepare(Arguments, error) ||
        !programs_.bind(to, CullLayout, {splats, scene.looks, scene.simulations, splats, ComputeBinding::of(*list.counters), ComputeBinding::of(*list.groups), scene.views}, &set,
                        error)) {
        return false;
    }
    const CullPush push{};
    programs_.dispatch(to.command, Arguments, set, &push, 1);
    ComputePrograms::barrier(to.command);
    return true;
}

bool ParticleSplats::sort(const ComputeRecording& to, const Scene& scene, const Behind& behind, List* list, QString* error) {
    const Program tilesOf = behind.samples > 1 ? TilesMs : Tiles;
    for (const Program program : {tilesOf, Keys, Count, SumDigits, Scatter}) {
        if (!programs_.prepare(program, error)) {
            return false;
        }
    }
    SortPush push{};
    std::copy(behind.clip.begin(), behind.clip.end(), push.clip);
    push.size[0] = behind.width;
    push.size[1] = behind.height;
    push.tiles[0] = (behind.width + Tile - 1) / Tile;
    push.tiles[1] = (behind.height + Tile - 1) / Tile;
    push.capacity = list->capacity;
    push.shift = behind.samples;
    const VkDeviceSize pairs = static_cast<VkDeviceSize>(list->capacity) * 8;
    const DeepBufferPool::Buffer first = pool_.acquire(pairs, error);
    const DeepBufferPool::Buffer second = first ? pool_.acquire(pairs, error) : nullptr;
    const DeepBufferPool::Buffer table = second ? pool_.acquire(static_cast<VkDeviceSize>((list->capacity + Group - 1) / Group) * 16 * 4, error) : nullptr;
    const DeepBufferPool::Buffer tiles =
        table ? pool_.acquire(std::max<VkDeviceSize>(static_cast<VkDeviceSize>(push.tiles[0]) * static_cast<VkDeviceSize>(push.tiles[1]) * 4, 16), error) : nullptr;
    if (!tiles) {
        return false;
    }
    std::array<VkDescriptorSet, 3> sets{}; // with the tiles; from the first to the second and back
    const auto bind = [&](const DeepBufferPool::Buffer& a, const DeepBufferPool::Buffer& b, const DeepBufferPool::Buffer& c, VkDescriptorSet* out) {
        return programs_.bind(to, SortLayout, {scene.looks, scene.simulations, ComputeBinding::of(list->splats->buffer, 0, list->splatBytes()), ComputeBinding::of(*list->counters),
                                               ComputeBinding::of(*a), ComputeBinding::of(*b), ComputeBinding::of(*c), behind.depth}, out, error);
    };
    if (!bind(first, second, tiles, &sets[0]) || !bind(first, second, table, &sets[1]) || !bind(second, first, table, &sets[2])) {
        return false;
    }
    const VkCommandBuffer command = to.command;
    const VkBuffer counters = list->counters->buffer;
    vkCmdFillBuffer(command, counters, 2 * 4, 4, 0);
    ComputePrograms::barrier(command);
    programs_.dispatch(command, tilesOf, sets[0], &push, static_cast<std::uint32_t>(push.tiles[0]), static_cast<std::uint32_t>(push.tiles[1]));
    ComputePrograms::barrier(command);
    programs_.dispatchIndirect(command, Keys, sets[0], &push, counters, DiscGroups * 4);
    ComputePrograms::barrier(command);
    for (int shift = 0; shift < Bits; shift += 4) {
        push.shift = shift;
        const VkDescriptorSet set = sets[static_cast<std::size_t>(1 + shift / 4 % 2)];
        const VkDeviceSize groups = (shift == 0 ? DiscGroups : SortedGroups) * 4;
        programs_.dispatchIndirect(command, Count, set, &push, counters, groups);
        ComputePrograms::barrier(command);
        programs_.dispatch(command, SumDigits, set, &push, 1);
        ComputePrograms::barrier(command);
        programs_.dispatchIndirect(command, Scatter, set, &push, counters, groups);
        ComputePrograms::barrier(command);
    }
    static_assert(Bits / 4 % 2 == 1, "the last pass writes the second");
    list->order = second;
    return true;
}

void ParticleSplats::draw(VkCommandBuffer command, const List& list, Draw what) {
    vkCmdDrawIndirect(command, list.counters->buffer, (FirstDraw + static_cast<VkDeviceSize>(what) * 4) * 4, 1, 16);
}
