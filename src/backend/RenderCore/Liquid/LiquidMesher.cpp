#include "LiquidMesher.h"

#include "LiquidSolver.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/RenderCore/Simulation/SimulationTables.h"
#include "backend/Simulation/SimulationStep.h"

#include <QObject>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace {

constexpr std::size_t LiquidBindings = SimulationTables::Count + 11;
constexpr VkBufferUsageFlags Storage =
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
constexpr VkDeviceSize BlockArguments = 4 * 4; // of Mesh, bytes
constexpr VkDeviceSize PartArguments = 8 * 4;
constexpr std::size_t VertexFloats = OceanWaves::VertexFloats;
constexpr VkDeviceSize VertexBytes = VertexFloats * 4;

float at(const std::vector<float>& values, int index) { return values[static_cast<std::size_t>(index)]; }

std::array<std::int32_t, 3> latticeOf(const std::array<std::int32_t, 3>& inner, int detail) {
    std::array<std::int32_t, 3> size{};
    std::transform(inner.begin(), inner.end(), size.begin(), [detail](std::int32_t n) { return (n * detail + 2 + 7) / 8 * 8; });
    return size;
}
VkDeviceSize pointsOf(const std::array<std::int32_t, 3>& size) {
    return static_cast<VkDeviceSize>(size[0]) * static_cast<VkDeviceSize>(size[1]) * static_cast<VkDeviceSize>(size[2]);
}

} // namespace

struct LiquidMesher::Push { // that of LiquidSolver
    float origin[4];
    std::int32_t size[4];
    std::int32_t inner[4];
    std::int32_t range[4];
    float dt, time, begun, ended, frame, band;
    std::int32_t walls, number;
    float a[8];
};

LiquidMesher::LiquidMesher(SceneGpu& gpu, OceanWaves& sea)
    : gpu_(gpu), sea_(sea), programs_(gpu, {{std::vector<VkDescriptorType>(LiquidBindings + Buffers, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), sizeof(Push)}},
                           {{"liquid_surface.comp.mark", 0}, {"liquid_surface.comp.wet", 0}, {"liquid_surface.comp.active", 0}, {"liquid_surface.comp.list", 0}, {"liquid_surface.comp.moments", 0},
                            {"liquid_surface.comp.splat", 0}, {"liquid_surface.comp.field", 0}, {"liquid_surface.comp.smooth", 0}, {"liquid_surface.comp.shore", 0}, {"liquid_surface.comp.border", 0},
                            {"liquid_surface.comp.count", 0}, {"liquid_surface.comp.scan", 0}, {"liquid_surface.comp.vertices", 0}, {"liquid_surface.comp.triangles", 0}}) {}
LiquidMesher::~LiquidMesher() { dropScratch(UINT64_MAX); }

void LiquidMesher::dropScratch(std::uint64_t frame) {
    if (frame_ <= frame) {
        for (GpuBuffer& buffer : buffers_) {
            gpu_.retire(buffer, frame_);
        }
        gpu_.retire(counted_, frame_);
        gpu_.retire(host_, frame_);
        gpu_.retire(sheetPoints_, frame_);
    }
}
bool LiquidMesher::ensure(Buffer buffer, VkDeviceSize bytes, bool host, QString* error) {
    if (buffers_[buffer].size >= bytes) {
        return true;
    }
    gpu_.retire(buffers_[buffer], frame_);
    return gpu_.createBuffer(bytes, Storage, host ? SceneGpu::HostMemory : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &buffers_[buffer], error);
}

std::vector<std::uint32_t> LiquidMesher::cubes() {
    std::vector<std::uint32_t> table(256 * 8, 0);
    const auto cornerOf = [](int axis, int side, int u, int v) { return side << axis | u << ((axis + 1) % 3) | v << ((axis + 2) % 3); };
    const auto edgeOf = [](int a, int b) { // between two corners
        const int low = a & b;
        const int axis = (a ^ b) >> 1; // 1 2 4 -> 0 1 2
        return axis * 4 + (low >> ((axis + 1) % 3) & 1) + 2 * (low >> ((axis + 2) % 3) & 1);
    };
    for (int inside = 0; inside < 256; ++inside) {
        const auto isIn = [inside](int corner) { return (inside >> corner & 1) != 0; };
        std::array<int, 12> next{};
        next.fill(-1);
        // On every side the surface goes round each run of corners inside.
        for (int face = 0; face < 6; ++face) {
            const int side = face & 1;
            constexpr int U[4] = {0, 1, 1, 0};
            constexpr int V[4] = {0, 0, 1, 1};
            int corners[4];
            for (int i = 0; i < 4; ++i) { // counterclockwise from outside
                const int k = side == 1 ? i : 3 - i;
                corners[i] = cornerOf(face >> 1, side, U[k], V[k]);
            }
            for (int i = 0; i < 4; ++i) {
                if (!isIn(corners[i]) || isIn(corners[(i + 3) % 4])) {
                    continue; // no run begins here
                }
                int end = i;
                while (isIn(corners[(end + 1) % 4])) {
                    ++end;
                }
                next[static_cast<std::size_t>(edgeOf(corners[end % 4], corners[(end + 1) % 4]))] = edgeOf(corners[i], corners[(i + 3) % 4]);
            }
        }
        std::vector<int> edges;
        std::array<bool, 12> seen{};
        for (int first = 0; first < 12; ++first) {
            if (next[static_cast<std::size_t>(first)] < 0 || seen[static_cast<std::size_t>(first)]) {
                continue;
            }
            std::vector<int> loop;
            for (int e = first; !seen[static_cast<std::size_t>(e)]; e = next[static_cast<std::size_t>(e)]) {
                seen[static_cast<std::size_t>(e)] = true;
                loop.push_back(e);
            }
            for (std::size_t i = 2; i < loop.size(); ++i) {
                edges.insert(edges.end(), {loop[0], loop[i], loop[i - 1]});
            }
        }
        std::uint32_t* row = &table[static_cast<std::size_t>(inside) * 8];
        row[0] = static_cast<std::uint32_t>(edges.size() / 3);
        for (std::size_t i = 0; i < edges.size(); ++i) {
            row[1 + i / 8] |= static_cast<std::uint32_t>(edges[i]) << (i % 8 * 4);
        }
    }
    return table;
}

LiquidMesher::Push LiquidMesher::pushOf(const Request& request) const {
    const SimulationGrid& grid = request.liquid->grid;
    Push push{};
    push.origin[0] = grid.origin.x;
    push.origin[1] = grid.origin.y;
    push.origin[2] = grid.origin.z;
    push.origin[3] = grid.voxel;
    std::copy(grid.size, grid.size + 3, push.size);
    push.size[3] = request.liquid->room;
    const std::array<std::int32_t, 3> inner = liquidCellsOf(*request.solver, grid.voxel);
    std::copy(inner.begin(), inner.end(), push.inner);
    const std::array<std::int32_t, 3> lattice = latticeOf(inner, detail_);
    std::copy(lattice.begin(), lattice.end(), push.range);
    push.range[3] = detail_;
    push.band = LiquidSolver::bandOf(*request.solver);
    push.walls = LiquidSolver::wallsOf((*request.solver)[LiquidSolverValues::Walls], request.ocean != nullptr);
    push.a[0] = std::clamp(at(request.surface, LiquidSurfaceValues::Radius), 0.75F, 2.0F);
    push.a[1] = std::clamp(at(request.surface, LiquidSurfaceValues::Stretch), 0.0F, 1.0F);
    push.a[2] = LiquidSolver::shareOf(*request.solver);
    return push;
}
bool LiquidMesher::bind(const ComputeRecording& to, const LiquidState& liquid, VkDescriptorSet* set, QString* error) {
    std::vector<ComputeBinding> bindings(LiquidBindings, ComputeBinding::of(liquid.head)); // most of them the mesh does not need
    bindings[SimulationTables::Count] = ComputeBinding::of(liquid.particles);
    bindings[SimulationTables::Count + 2] = ComputeBinding::of(liquid.flow);
    bindings[SimulationTables::Count + 3] = ComputeBinding::of(liquid.level);
    bindings[SimulationTables::Count + 10] = sea_.binding();
    for (const GpuBuffer& buffer : buffers_) {
        bindings.push_back(ComputeBinding::of(buffer.buffer ? buffer : buffers_[TableBuffer]));
    }
    return programs_.bind(to, 0, bindings, set, error);
}

bool LiquidMesher::record(const ComputeRecording& to, const Request& request, QString* error) {
    vertices_ = triangles_ = 0;
    hasLiquid_ = request.liquid != nullptr;
    frame_ = to.frame;
    const float blend = request.ocean && request.liquid ? OceanWaves::blendOf(*request.ocean, *request.solver, request.liquid->grid.voxel) : 0.0F;
    return sea_.record(to, request.ocean, request.seconds, blend, error) && (!request.liquid || recordLiquid(to, request, error)) && recordSea(to, request, error);
}

bool LiquidMesher::recordSea(const ComputeRecording& to, const Request& request, QString* error) {
    OceanWaves::Sheet sheet;
    if (request.ocean && !request.liquid) {
        sheet = OceanWaves::sheetOf(*request.ocean);
    } else if (request.ocean) { // from the outermost points of the lattice on
        const std::array<std::int32_t, 3> inner = liquidCellsOf(*request.solver, request.liquid->grid.voxel);
        const float apart = request.liquid->grid.voxel / static_cast<float>(detail_);
        const Vec3 low = request.liquid->grid.origin - Vec3{0.5F, 0.5F, 0.5F} * apart;
        sheet = OceanWaves::sheetRound(*request.ocean, {low.x, low.y, low.z}, {inner[0] * detail_ + 1, inner[2] * detail_ + 1}, apart);
    }
    const std::uint32_t before = sheet_.vertices();
    const bool same = sheet.frame == sheet_.frame && sheet.rings == sheet_.rings && std::equal(std::begin(sheet.cells), std::end(sheet.cells), sheet_.cells);
    sheet_ = sheet;
    if (!same) {
        sheetFaces_ = request.ocean ? sheet.triangles() : std::vector<std::uint32_t>();
    }
    if (!request.ocean) {
        return true;
    }
    if (!sheetPoints_.buffer || before != sheet.vertices()) {
        gpu_.retire(sheetPoints_, frame_);
        if (!gpu_.createBuffer(sheet.vertices() * VertexBytes, Storage, SceneGpu::HostMemory, &sheetPoints_, error, VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) {
            return false;
        }
    }
    if (!sea_.sheet(to, sheet, sheetPoints_, error)) {
        return false;
    }
    VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    toHost.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
    return true;
}

bool LiquidMesher::recordLiquid(const ComputeRecording& to, const Request& request, QString* error) {
    for (std::size_t p = 0; p < Programs; ++p) {
        if (!programs_.prepare(p, error)) {
            return false;
        }
    }
    const std::array<std::int32_t, 3> inner = liquidCellsOf(*request.solver, request.liquid->grid.voxel);
    const VkDeviceSize moments = request.liquid->grid.voxels() * 40;
    detail_ = at(request.surface, LiquidSurfaceValues::Detail) >= 0.5F ? 2 : 1;
    const auto bytesOf = [&](int detail) { return pointsOf(latticeOf(inner, detail)) * 4; };
    while (request.mayCoarsen && detail_ > 1 && (bytesOf(detail_) > gpu_.context().limits().maxStorageBufferRange ||
                           (bytesOf(detail_) > buffers_[FieldBuffer].size && bytesOf(detail_) * 2 + moments > gpu_.context().availableDeviceMemory() / 10 * 9))) {
        --detail_;
    }
    if (bytesOf(detail_) > gpu_.context().limits().maxStorageBufferRange) {
        *error = QObject::tr("The surface of the liquid is finer than the GPU can address: choose a coarser Detail or a larger Particle Separation.");
        return false;
    }
    const VkDeviceSize blocks = bytesOf(detail_) / 4 / 512;
    const VkDeviceSize meshWords = 16 + blocks * 19 + blocks / 256 + 1 + (blocks * 8 / 256 + 2) * 2;
    const bool fresh = !buffers_[TableBuffer].buffer;
    if (!ensure(FieldBuffer, bytesOf(detail_), false, error) || !ensure(OtherBuffer, bytesOf(detail_), false, error) || !ensure(MomentBuffer, moments, false, error) ||
        !ensure(MeshBuffer, meshWords * 4, false, error) || !ensure(TableBuffer, 256 * 8 * 4, true, error) || !ensure(VertexBuffer, vertexRoom_ * VertexBytes, false, error) ||
        !ensure(IndexBuffer, triangleRoom_ * VkDeviceSize(12), false, error) ||
        (!counted_.buffer && !gpu_.createBuffer(16, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &counted_, error))) {
        return false;
    }
    if (fresh) {
        const std::vector<std::uint32_t> table = cubes();
        std::memcpy(buffers_[TableBuffer].mapped, table.data(), table.size() * 4);
    }
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!bind(to, *request.liquid, &set, error)) {
        return false;
    }
    const Push base = pushOf(request);
    const auto with = [&base](int number, float a = 0.0F) {
        Push push = base;
        push.number = number;
        push.a[0] = a;
        return push;
    };
    const auto over = [&](Program program, const Push& push, std::uint32_t x) {
        programs_.dispatch(to.command, program, set, &push, x);
        ComputePrograms::barrier(to.command);
    };
    const auto indirect = [&](Program program, const Push& push, VkBuffer arguments, VkDeviceSize offset) {
        programs_.dispatchIndirect(to.command, program, set, &push, arguments, offset);
        ComputePrograms::barrier(to.command);
    };
    const auto particles = [&](Program program, const Push& push) { indirect(program, push, request.liquid->head.buffer, LiquidSolver::ParticleArguments * 4); };
    const auto points = [&](Program program, const Push& push) { indirect(program, push, buffers_[MeshBuffer].buffer, BlockArguments); };

    ComputePrograms::barrier(to.command);
    for (const Buffer buffer : {FieldBuffer, MomentBuffer, MeshBuffer}) {
        vkCmdFillBuffer(to.command, buffers_[buffer].buffer, 0, VK_WHOLE_SIZE, 0);
    }
    ComputePrograms::barrier(to.command);
    const auto groups = static_cast<std::uint32_t>((blocks + 255) / 256);
    particles(Mark, base);
    if (base.band > 0.0F) {
        over(Wet, base, groups);
    }
    over(Active, base, groups);
    over(List, with(0), 1);
    over(List, with(1), groups);
    particles(Moments, base);
    particles(Splat, base);
    points(Field, base);
    const int rounds = std::clamp(static_cast<int>(std::lround(at(request.surface, LiquidSurfaceValues::Smoothing))), 0, 32) * detail_;
    for (int i = 0; i < rounds; ++i) { // each undoes most of its shrinking (Taubin)
        points(Smooth, with(0, 0.6F));
        points(Smooth, with(1, -0.62F));
    }
    if (request.ocean) {
        points(Shore, base);
    }
    points(Border, base);
    points(Count, base);
    indirect(Scan, with(0), buffers_[MeshBuffer].buffer, PartArguments);
    over(Scan, with(1), 1);
    indirect(Scan, with(2), buffers_[MeshBuffer].buffer, PartArguments);
    points(Vertices, base);
    points(Triangles, base);
    // As much as there is room for; how much of it counts is known at the end.
    const VkDeviceSize vertices = buffers_[VertexBuffer].size / VertexBytes * VertexBytes;
    const VkDeviceSize indices = buffers_[IndexBuffer].size;
    if (host_.size != vertices + indices) {
        gpu_.retire(host_, frame_);
        if (!gpu_.createBuffer(vertices + indices, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &host_, error, VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) {
            return false;
        }
    }
    const VkBufferCopy head{0, 0, 16};
    vkCmdCopyBuffer(to.command, buffers_[MeshBuffer].buffer, counted_.buffer, 1, &head);
    const VkBufferCopy first{0, 0, vertices};
    const VkBufferCopy second{0, vertices, indices};
    vkCmdCopyBuffer(to.command, buffers_[VertexBuffer].buffer, host_.buffer, 1, &first);
    vkCmdCopyBuffer(to.command, buffers_[IndexBuffer].buffer, host_.buffer, 1, &second);
    VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
    return true;
}

bool LiquidMesher::hadRoom() {
    if (!hasLiquid_) { // the sea alone
        return true;
    }
    const auto* found = static_cast<const std::uint32_t*>(counted_.mapped);
    vertices_ = found[1];
    triangles_ = found[2];
    const bool enough = vertices_ * VertexBytes <= buffers_[VertexBuffer].size && triangles_ * VkDeviceSize(12) <= buffers_[IndexBuffer].size;
    if (!enough) { // a little more than it takes: it grows while the liquid moves
        vertexRoom_ = std::max(vertexRoom_, vertices_ + vertices_ / 4);
        triangleRoom_ = std::max(triangleRoom_, triangles_ + triangles_ / 4);
    }
    return enough;
}

MovingMesh LiquidMesher::read(std::uint64_t content, double frameSeconds) const {
    MovingMesh out;
    const std::size_t liquid = triangles_ == 0 ? 0 : vertices_;
    const std::size_t count = liquid + (sheetFaces_.empty() ? 0 : sheet_.vertices());
    if (count == 0) {
        return out;
    }
    auto mesh = std::make_shared<MeshData>();
    auto next = std::make_shared<MeshData>();
    mesh->positions.resize(count * 3);
    mesh->normals.resize(count * 3);
    next->positions.resize(count * 3);
    mesh->uvs.assign(count * 2, 0.0F);
    out.velocities.resize(count * 3);
    const auto* from = static_cast<const float*>(host_.mapped);
    const auto* sea = static_cast<const float*>(sheetPoints_.mapped);
    const auto seconds = static_cast<float>(frameSeconds);
    constexpr int Chunk = 65536;
    const int chunks = static_cast<int>((count + Chunk - 1) / Chunk);
    std::vector<std::array<Vec3, 2>> bounds(static_cast<std::size_t>(chunks), {Vec3{1e30F, 1e30F, 1e30F}, Vec3{-1e30F, -1e30F, -1e30F}});
    parallelFor(chunks, [&](int begin, int end) {
        for (int c = begin; c < end; ++c) {
            Vec3& low = bounds[static_cast<std::size_t>(c)][0];
            Vec3& high = bounds[static_cast<std::size_t>(c)][1];
            const std::size_t last = std::min(count, (static_cast<std::size_t>(c) + 1) * Chunk);
            for (std::size_t i = static_cast<std::size_t>(c) * Chunk; i < last; ++i) {
                const float* v = i < liquid ? from + i * VertexFloats : sea + (i - liquid) * VertexFloats;
                for (std::size_t k = 0; k < 3; ++k) {
                    mesh->positions[i * 3 + k] = v[k];
                    mesh->normals[i * 3 + k] = v[3 + k];
                    out.velocities[i * 3 + k] = v[6 + k];
                    next->positions[i * 3 + k] = v[k] + v[6 + k] * seconds;
                }
                mesh->uvs[i * 2] = v[9];
                mesh->uvs[i * 2 + 1] = v[10];
                low = {std::min(low.x, v[0]), std::min(low.y, v[1]), std::min(low.z, v[2])};
                high = {std::max(high.x, v[0]), std::max(high.y, v[1]), std::max(high.z, v[2])};
            }
        }
    }, 1);
    mesh->boundsMin = bounds.front()[0];
    mesh->boundsMax = bounds.front()[1];
    for (const auto& [low, high] : bounds) {
        mesh->boundsMin = {std::min(mesh->boundsMin.x, low.x), std::min(mesh->boundsMin.y, low.y), std::min(mesh->boundsMin.z, low.z)};
        mesh->boundsMax = {std::max(mesh->boundsMax.x, high.x), std::max(mesh->boundsMax.y, high.y), std::max(mesh->boundsMax.z, high.z)};
    }
    if (liquid > 0) {
        const auto* indices = reinterpret_cast<const std::uint32_t*>(static_cast<const unsigned char*>(host_.mapped) + buffers_[VertexBuffer].size / VertexBytes * VertexBytes);
        mesh->indices.assign(indices, indices + static_cast<std::size_t>(triangles_) * 3);
    }
    const std::size_t faces = mesh->indices.size();
    mesh->indices.resize(faces + sheetFaces_.size());
    std::transform(sheetFaces_.begin(), sheetFaces_.end(), mesh->indices.begin() + static_cast<std::ptrdiff_t>(faces), [liquid](std::uint32_t i) { return i + static_cast<std::uint32_t>(liquid); });
    mesh->contentHash = content;
    next->normals = mesh->normals;
    next->indices = mesh->indices;
    next->boundsMin = mesh->boundsMin;
    next->boundsMax = mesh->boundsMax;
    next->contentHash = content ^ 0x9E3779B97F4A7C15ULL;
    out.mesh = std::move(mesh);
    out.next = std::move(next);
    return out;
}
