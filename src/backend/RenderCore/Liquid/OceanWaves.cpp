#include "OceanWaves.h"

#include "backend/Simulation/SimulationParameters.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr VkBufferUsageFlags Storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr VkDeviceSize HeadFloats = 32; // SeaMaps
constexpr double MostVertices = 4.0e6;

float at(const std::vector<float>& values, int index) { return values[static_cast<std::size_t>(index)]; }
int roundOf(const OceanWaves::Sheet& sheet) { return 2 * (sheet.cells[0] + sheet.cells[1]); }

void reachTo(float extent, OceanWaves::Sheet* sheet) {
    const double shorter = std::min(sheet->cells[0], sheet->cells[1]);
    const double times = std::max(static_cast<double>(extent) / (0.5 * shorter * static_cast<double>(sheet->cell)), 1.01);
    // As far apart as the points along a ring, unless that are too many.
    const double most = MostVertices / roundOf(*sheet);
    const double larger = std::max(1.0 + 2.0 / shorter, std::pow(times, 1.0 / most));
    sheet->rings = std::max(static_cast<std::int32_t>(std::ceil(std::log(times) / std::log(larger))), 1);
    sheet->larger = static_cast<float>(larger);
}

} // namespace

struct OceanWaves::Push {
    float place[4];
    std::int32_t count[4];
    float turns, choppy;
    std::int32_t level;
    float blend, low, apart;
};

OceanWaves::OceanWaves(SceneGpu& gpu)
    : gpu_(gpu), programs_(gpu, {{std::vector<VkDescriptorType>(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), sizeof(Push)}},
                           {{"ocean.comp.waves", 0}, {"ocean.comp.turn", 0}, {"ocean.comp.maps", 0}, {"ocean.comp.rougher", 0}, {"ocean.comp.sheet", 0}}) {}
OceanWaves::~OceanWaves() { dropScratch(UINT64_MAX); }

void OceanWaves::dropScratch(std::uint64_t frame) {
    if (frame_ <= frame) {
        for (GpuBuffer* buffer : {&waves_, &work_, &sea_}) {
            gpu_.retire(*buffer, frame_);
        }
        made_.clear();
    }
}

bool OceanWaves::bind(const ComputeRecording& to, const GpuBuffer& vertices, VkDescriptorSet* set, QString* error) {
    return programs_.bind(to, 0, {ComputeBinding::of(waves_), ComputeBinding::of(work_), ComputeBinding::of(sea_), ComputeBinding::of(vertices)}, set, error);
}

bool OceanWaves::record(const ComputeRecording& to, const std::vector<float>* values, double seconds, float blend, QString* error) {
    frame_ = to.frame;
    float head[HeadFloats] = {};
    if (!values) {
        if (!sea_.buffer && !gpu_.createBuffer(sizeof(head), Storage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &sea_, error)) {
            return false;
        }
        vkCmdUpdateBuffer(to.command, sea_.buffer, 0, sizeof(head), head);
        ComputePrograms::barrier(to.command);
        return true;
    }
    if (made_ != *values) {
        spectrum_ = OceanSpectrum::of(*values);
        const auto places = static_cast<VkDeviceSize>(spectrum_.size) * static_cast<VkDeviceSize>(spectrum_.size) * OceanSpectrum::Squares;
        const VkDeviceSize maps = (HeadFloats + (places * 4 - OceanSpectrum::Squares) / 3 * 6) * 4;
        gpu_.retire(waves_, frame_); // frames before may still read it
        if (!gpu_.createBuffer(spectrum_.waves.size() * 4, Storage, SceneGpu::HostMemory, &waves_, error)) {
            return false;
        }
        std::memcpy(waves_.mapped, spectrum_.waves.data(), spectrum_.waves.size() * 4);
        for (const auto& [buffer, bytes] : {std::pair(&work_, places * 24), std::pair(&sea_, maps)}) {
            if (buffer->size < bytes) {
                gpu_.retire(*buffer, frame_);
                if (!gpu_.createBuffer(bytes, Storage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, buffer, error)) {
                    return false;
                }
            }
        }
        made_ = *values;
    }
    for (std::size_t p = 0; p < Programs; ++p) {
        if (!programs_.prepare(p, error)) {
            return false;
        }
    }
    head[0] = static_cast<float>(spectrum_.size);
    head[1] = at(*values, OceanValues::Centre + 1);
    head[2] = at(*values, OceanValues::FoamCusp);
    head[3] = blend;
    for (std::size_t s = 0; s < spectrum_.squares.size(); ++s) {
        head[4 + s] = spectrum_.squares[s].length;
        head[4 + spectrum_.squares.size() + s] = spectrum_.squares[s].wave;
    }
    head[4 + 2 * spectrum_.squares.size()] = std::clamp(at(*values, OceanValues::Variation), 0.0F, 1.0F);
    ComputePrograms::barrier(to.command);
    vkCmdUpdateBuffer(to.command, sea_.buffer, 0, sizeof(head), head);
    ComputePrograms::barrier(to.command);
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!bind(to, work_, &set, error)) {
        return false;
    }
    Push push{};
    push.turns = static_cast<float>(std::fmod(seconds + static_cast<double>(at(*values, OceanValues::Time)) + OceanSpectrum::Period, OceanSpectrum::Period) / OceanSpectrum::Period);
    push.choppy = std::max(at(*values, OceanValues::Choppiness), 0.0F);
    const auto size = static_cast<std::uint32_t>(spectrum_.size);
    constexpr auto Squares = static_cast<std::uint32_t>(OceanSpectrum::Squares);
    const auto run = [&](Program program, std::uint32_t x, std::uint32_t y, std::uint32_t z) {
        programs_.dispatch(to.command, program, set, &push, x, y, z);
        ComputePrograms::barrier(to.command);
    };
    run(Waves, size / 8, size / 8, Squares);
    for (push.level = 0; push.level < 2; ++push.level) {
        run(Turn, size, Squares * 3, 1);
    }
    run(Maps, size / 8, size / 8, Squares);
    for (push.level = 1; size >> push.level > 0; ++push.level) {
        const std::uint32_t groups = ((size >> push.level) + 7) / 8;
        run(Rougher, groups, groups, Squares);
    }
    return true;
}

bool OceanWaves::sheet(const ComputeRecording& to, const Sheet& sheet, const GpuBuffer& into, QString* error) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!bind(to, into, &set, error)) {
        return false;
    }
    Push push{};
    push.place[0] = sheet.middle[0];
    push.place[1] = sheet.middle[1];
    push.place[2] = sheet.cell;
    push.place[3] = sheet.larger;
    std::copy(std::begin(sheet.cells), std::end(sheet.cells), push.count);
    push.count[2] = sheet.rings;
    push.count[3] = sheet.frame ? 1 : 0;
    push.blend = std::max(at(made_, OceanValues::Blend), sheet.cell);
    push.low = sheet.low;
    push.apart = sheet.apart;
    const std::uint32_t groups = (sheet.vertices() + 63) / 64;
    programs_.dispatch(to.command, Points, set, &push, std::min(groups, 65535U), (groups + 65534) / 65535);
    ComputePrograms::barrier(to.command);
    return true;
}

float OceanWaves::blendOf(const std::vector<float>& ocean, const std::vector<float>& solver, float voxel) {
    const float shorter = std::min(at(solver, LiquidSolverValues::Size), at(solver, LiquidSolverValues::Size + 2));
    return std::clamp(at(ocean, OceanValues::Blend), std::min(6.0F * voxel, 0.25F * shorter), 0.25F * shorter);
}

OceanWaves::Sheet OceanWaves::sheetOf(const std::vector<float>& ocean) {
    Sheet out;
    out.middle[0] = at(ocean, OceanValues::Centre);
    out.middle[1] = at(ocean, OceanValues::Centre + 2);
    out.cell = std::max(at(ocean, OceanValues::Cell), 1e-3F);
    out.cells[0] = out.cells[1] = OceanCellCounts[std::clamp(static_cast<int>(std::lround(at(ocean, OceanValues::Cells))), 0, static_cast<int>(std::size(OceanCellCounts)) - 1)];
    reachTo(at(ocean, OceanValues::Extent) * 1000.0F, &out);
    return out;
}
OceanWaves::Sheet OceanWaves::sheetRound(const std::vector<float>& ocean, const float (&low)[3], const std::int32_t (&cells)[2], float cell) {
    Sheet out;
    out.frame = true;
    out.cell = out.apart = cell;
    out.low = low[1];
    std::copy(std::begin(cells), std::end(cells), out.cells);
    out.middle[0] = low[0] + 0.5F * static_cast<float>(cells[0]) * cell;
    out.middle[1] = low[2] + 0.5F * static_cast<float>(cells[1]) * cell;
    reachTo(at(ocean, OceanValues::Extent) * 1000.0F, &out);
    return out;
}

std::uint32_t OceanWaves::Sheet::vertices() const {
    const int within = frame ? 0 : (cells[0] + 1) * (cells[1] + 1);
    return static_cast<std::uint32_t>(within + (rings + (frame ? 1 : 0)) * roundOf(*this));
}
std::vector<std::uint32_t> OceanWaves::Sheet::triangles() const {
    const int across = cells[0] + 1;
    const int within = frame ? 0 : across * (cells[1] + 1);
    const int round = roundOf(*this);
    std::vector<std::uint32_t> out;
    out.reserve((static_cast<std::size_t>(frame ? 0 : cells[0] * cells[1]) + static_cast<std::size_t>(rings) * static_cast<std::size_t>(round)) * 6);
    const auto add = [&out](int a, int b, int c, int d) { // a b along x, d c behind them
        for (const int i : {a, d, c, a, c, b}) {
            out.push_back(static_cast<std::uint32_t>(i));
        }
    };
    for (int z = 0; !frame && z < cells[1]; ++z) {
        for (int x = 0; x < cells[0]; ++x) {
            const int i = z * across + x;
            add(i, i + 1, i + 1 + across, i + across);
        }
    }
    const auto on = [&](int ring, int i) { // as onRing()
        i %= round;
        if (frame || ring > 0) {
            return within + (ring - (frame ? 0 : 1)) * round + i;
        }
        const int x = cells[0];
        const int z = cells[1];
        return i < x ? i : i < x + z ? (i - x) * across + x : i < 2 * x + z ? z * across + 2 * x + z - i : (2 * (x + z) - i) * across;
    };
    for (int ring = 0; ring < rings; ++ring) {
        for (int i = 0; i < round; ++i) { // outside of it lies the next one
            add(on(ring + 1, i), on(ring + 1, i + 1), on(ring, i + 1), on(ring, i));
        }
    }
    return out;
}
