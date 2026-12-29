#include "SimulationFile.h"

#include "PackedArrays.h"

#include "backend/Scene3D/Model/Hash64.h"

#include <QBuffer>
#include <QFile>
#include <QObject>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>

namespace {

constexpr std::uint32_t Magic = 0x4D495359; // "YSIM"
constexpr std::int32_t MostCells = 4096;
constexpr std::int32_t MostSystems = 4096;
constexpr std::int32_t MostVolumes = 64;

struct Header {
    std::uint32_t magic = Magic;
    std::uint32_t version = SimulationFile::Version;
    std::int32_t step = 0;
    std::int32_t systems = 0;
    std::int32_t volumes = 0;
    float share = 1.0F;
    std::int32_t parts = 0;
    std::int32_t liquidGrid[3] = {0, 0, 0};
    float liquidVoxel = 0.0F;
    float liquidOrigin[3] = {0.0F, 0.0F, 0.0F};
    std::int32_t liquidParticles = 0;
    std::uint32_t liquidCounts[20] = {};
    std::int32_t liquidBricks = 0;
    std::int32_t deformerFloats = 0;
    std::int32_t unused = 0; // no gaps: they would be in the sum
    std::uint64_t check = 0; // of the header without this, the systems, the volumes and the table
};
static_assert(sizeof(Header) == 160, "the file does not depend on the compiler");

struct Volume {
    std::int32_t grid[3] = {0, 0, 0};
    float voxel = 0.0F;
    float origin[3] = {0.0F, 0.0F, 0.0F};
    std::int32_t bricks = 0;
    std::int32_t flows = 0; // it has velocities
};
static_assert(sizeof(Volume) == 36, "the file does not depend on the compiler");
struct Part {
    std::uint64_t offset = 0;
    std::uint64_t bytes = 0;
    std::uint64_t check = 0; // of its numbers
    std::uint32_t pieces = 0;
    std::int32_t count = 0; // of particles; the volume and the liquid: 0
};
static_assert(sizeof(Part) == 32, "the file does not depend on the compiler");

QString damaged() { return QObject::tr("The baked simulation is damaged."); }

std::vector<PackedArray> volumeOf(const VolumeFrame& f) { return {packedArray(f.bricks, 4), packedArray(f.scalars, 2), packedArray(f.velocity, 2)}; }
std::vector<PackedArray> liquidOf(const SimulationFrame& f) { return {packedArray(f.liquid.bricks, 4), packedArray(f.liquid.words, 4), packedArray(f.liquid.cells, 4), packedArray(f.deformer, 4)}; }
// The parts: the liquid with what bends, the volumes, the particles.
constexpr std::uint64_t CellsABrick = std::uint64_t(VolumeFrame::Brick) * VolumeFrame::Brick * VolumeFrame::Brick;
bool isGrid(const std::int32_t size[3]) {
    return std::all_of(size, size + 3, [](std::int32_t n) { return n >= 0 && n <= MostCells && n % VolumeFrame::Brick == 0; });
}
bool areBricks(const std::vector<std::int32_t>& bricks, std::uint64_t most) {
    return std::all_of(bricks.begin(), bricks.end(), [most](std::int32_t b) { return b >= 0 && static_cast<std::uint64_t>(b) < most; });
}

std::uint64_t checkOf(const Header& header, const std::vector<SimulationFrame::System>& systems, const std::vector<Volume>& volumes, const std::vector<Part>& parts) {
    Hasher64 hasher;
    hasher.addBytes(&header, offsetof(Header, check));
    hasher.addArray(systems);
    hasher.addArray(volumes);
    hasher.addArray(parts);
    return hasher.value();
}

template <typename T>
bool put(QIODevice& file, const T* data, std::size_t count) {
    const auto bytes = static_cast<qint64>(count * sizeof(T));
    return bytes == 0 || file.write(reinterpret_cast<const char*>(data), bytes) == bytes;
}
template <typename T>
bool take(QIODevice& file, T* data, std::size_t count) {
    const auto bytes = static_cast<qint64>(count * sizeof(T));
    return bytes == 0 || file.read(reinterpret_cast<char*>(data), bytes) == bytes;
}

// What the file says it holds, checked.
struct Contents {
    Header header;
    std::vector<SimulationFrame::System> systems;
    std::vector<Volume> volumes;
    std::vector<Part> parts;
};
bool readContents(QIODevice& file, Contents* out) {
    Header& h = out->header;
    if (!take(file, &h, 1) || h.magic != Magic || h.version != SimulationFile::Version || h.systems < 0 || h.systems > MostSystems || h.volumes < 0 || h.volumes > MostVolumes ||
        !isGrid(h.liquidGrid) || h.liquidParticles < 0 || h.liquidBricks < 0 || h.deformerFloats < 0 || h.parts < 1 + h.volumes ||
        static_cast<std::uint64_t>(h.parts) * sizeof(Part) > static_cast<std::uint64_t>(file.size())) {
        return false;
    }
    out->systems.resize(static_cast<std::size_t>(h.systems));
    out->volumes.resize(static_cast<std::size_t>(h.volumes));
    out->parts.resize(static_cast<std::size_t>(h.parts));
    if (!take(file, out->systems.data(), out->systems.size()) || !take(file, out->volumes.data(), out->volumes.size()) || !take(file, out->parts.data(), out->parts.size()) ||
        checkOf(h, out->systems, out->volumes, out->parts) != h.check ||
        std::any_of(out->volumes.begin(), out->volumes.end(), [](const Volume& v) { return v.bricks < 0 || !isGrid(v.grid); })) {
        return false;
    }
    const auto size = static_cast<std::uint64_t>(file.size());
    return std::all_of(out->parts.begin(), out->parts.end(), [size](const Part& p) { return p.offset <= size && p.bytes <= size - p.offset; });
}

bool readPart(QIODevice& file, const Part& part, const std::vector<PackedArray>& arrays) {
    QByteArray packed;
    if (part.bytes > static_cast<std::uint64_t>(std::numeric_limits<qsizetype>::max()) || !file.seek(static_cast<qint64>(part.offset))) {
        return false;
    }
    packed = file.read(static_cast<qint64>(part.bytes));
    return static_cast<std::uint64_t>(packed.size()) == part.bytes && unpackArrays(packed, 0, part.pieces, part.check, arrays);
}

ParticleBlock readParticles(QIODevice& file, const Part& part, QString* error) {
    std::shared_ptr<std::uint32_t> words(new std::uint32_t[static_cast<std::size_t>(part.count) * ParticleChunk::Streams], std::default_delete<std::uint32_t[]>());
    if (!readPart(file, part, {{words.get(), static_cast<std::size_t>(part.count) * ParticleChunk::ParticleBytes, 4}})) {
        *error = damaged();
        return {};
    }
    return {part.count, part.count, std::move(words)};
}

class FilePages final : public ParticlePages {
public:
    FilePages(QString path, std::vector<Part> parts) : path_(std::move(path)), parts_(std::move(parts)) {}
    ParticleBlock read(std::size_t block, QString* error) const override {
        QFile file(path_); // each its own: any thread
        if (!file.open(QIODevice::ReadOnly)) {
            *error = QObject::tr("A frame of the baked simulation is missing: %1").arg(path_);
            return {};
        }
        return readParticles(file, parts_[block], error);
    }

private:
    QString path_;
    std::vector<Part> parts_;
};

// `path` empty: everything into memory.
bool readFrame(QIODevice& file, const QString& path, SimulationFrame* frame, QString* error) {
    *frame = {};
    const auto fail = [&] {
        *frame = {};
        *error = damaged();
        return false;
    };
    Contents contents;
    if (!readContents(file, &contents)) {
        return fail();
    }
    const Header& h = contents.header;
    frame->step = h.step;
    frame->share = h.share;
    frame->systems = contents.systems;
    LiquidFrame& liquid = frame->liquid;
    std::copy(h.liquidGrid, h.liquidGrid + 3, liquid.grid.size);
    liquid.grid.voxel = h.liquidVoxel;
    liquid.grid.origin = {h.liquidOrigin[0], h.liquidOrigin[1], h.liquidOrigin[2]};
    liquid.particles = h.liquidParticles;
    std::copy(std::begin(h.liquidCounts), std::end(h.liquidCounts), liquid.counts.begin());
    const std::uint64_t mostLiquid = liquid.grid.voxels() / CellsABrick;
    if (static_cast<std::uint64_t>(h.liquidBricks) > mostLiquid ||
        static_cast<std::uint64_t>(h.liquidParticles) > liquid.grid.voxels() * 64 ||
        std::any_of(frame->systems.begin(), frame->systems.end(), [](const SimulationFrame::System& s) { return s.used < 0 || s.used > s.capacity; })) {
        return fail();
    }
    const std::vector<Part> particles(contents.parts.begin() + 1 + h.volumes, contents.parts.end());
    const std::vector<std::int32_t> counts = frame->blockCounts();
    if (!std::equal(counts.begin(), counts.end(), particles.begin(), particles.end(), [](std::int32_t count, const Part& part) { return part.count == count; })) {
        return fail();
    }
    for (std::size_t i = 0; i < contents.volumes.size(); ++i) {
        const Volume& head = contents.volumes[i];
        VolumeFrame& volume = frame->volumes.emplace_back();
        std::copy(head.grid, head.grid + 3, volume.grid.size);
        volume.grid.voxel = head.voxel;
        volume.grid.origin = {head.origin[0], head.origin[1], head.origin[2]};
        const std::uint64_t most = volume.grid.voxels() / CellsABrick;
        const auto bricks = static_cast<std::size_t>(head.bricks);
        if (bricks > most) {
            return fail();
        }
        volume.bricks.resize(bricks);
        volume.scalars.resize(bricks * VolumeFrame::BrickBytes / 2);
        volume.velocity.resize(head.flows != 0 ? bricks * VolumeFrame::BrickBytes / 2 : 0);
        if (!readPart(file, contents.parts[i + 1], volumeOf(volume)) || !areBricks(volume.bricks, most)) {
            return fail();
        }
    }
    liquid.bricks.resize(static_cast<std::size_t>(h.liquidBricks));
    liquid.words.resize(static_cast<std::size_t>(h.liquidParticles) * LiquidParticles::Words);
    liquid.cells.resize(static_cast<std::size_t>(h.liquidBricks) * CellsABrick * 4);
    frame->deformer.resize(static_cast<std::size_t>(h.deformerFloats));
    if (!readPart(file, contents.parts[0], liquidOf(*frame)) || !areBricks(liquid.bricks, mostLiquid)) {
        return fail();
    }
    if (!path.isEmpty() && frame->particles() > SimulationFile::MostInMemory) {
        frame->pages = std::make_shared<FilePages>(path, particles);
        return true;
    }
    for (const Part& part : particles) {
        frame->blocks.push_back(readParticles(file, part, error));
        if (!frame->blocks.back().words) {
            return fail();
        }
    }
    return true;
}

} // namespace

bool SimulationFile::write(QIODevice& file, const SimulationFrame& frame, QString* error) {
    const auto fail = [&] {
        *error = error->isEmpty() ? QObject::tr("Cannot write the simulation: %1").arg(file.errorString()) : *error;
        return false;
    };
    const std::vector<std::int32_t> counts = frame.blockCounts();
    Header header;
    header.step = frame.step;
    header.systems = static_cast<std::int32_t>(frame.systems.size());
    std::vector<Volume> volumes;
    for (const VolumeFrame& volume : frame.volumes) {
        Volume& head = volumes.emplace_back();
        std::copy(volume.grid.size, volume.grid.size + 3, head.grid);
        head.voxel = volume.grid.voxel;
        head.origin[0] = volume.grid.origin.x;
        head.origin[1] = volume.grid.origin.y;
        head.origin[2] = volume.grid.origin.z;
        head.bricks = static_cast<std::int32_t>(volume.bricks.size());
        head.flows = volume.velocity.empty() ? 0 : 1;
    }
    header.volumes = static_cast<std::int32_t>(volumes.size());
    header.share = frame.share;
    const LiquidFrame& liquid = frame.liquid;
    std::copy(liquid.grid.size, liquid.grid.size + 3, header.liquidGrid);
    header.liquidVoxel = liquid.grid.voxel;
    header.liquidOrigin[0] = liquid.grid.origin.x;
    header.liquidOrigin[1] = liquid.grid.origin.y;
    header.liquidOrigin[2] = liquid.grid.origin.z;
    header.liquidParticles = liquid.particles;
    std::copy(liquid.counts.begin(), liquid.counts.end(), header.liquidCounts);
    header.liquidBricks = static_cast<std::int32_t>(liquid.bricks.size());
    header.deformerFloats = static_cast<std::int32_t>(frame.deformer.size());
    const std::size_t firstParticles = 1 + volumes.size();
    std::vector<Part> parts(counts.size() + firstParticles);
    header.parts = static_cast<std::int32_t>(parts.size());
    error->clear();
    // The table is known at the end.
    if (!put(file, &header, 1) || !put(file, frame.systems.data(), frame.systems.size()) || !put(file, volumes.data(), volumes.size()) || !put(file, parts.data(), parts.size())) {
        return fail();
    }
    auto at = static_cast<std::uint64_t>(sizeof header + frame.systems.size() * sizeof(SimulationFrame::System) + volumes.size() * sizeof(Volume) + parts.size() * sizeof(Part));
    const auto append = [&](const std::vector<PackedArray>& arrays, std::int32_t count, Part* part) {
        const PackedArrays packed = packArrays(arrays);
        *part = {at, static_cast<std::uint64_t>(packed.sizes.size() + packed.data.size()), packed.check, packed.pieces, count};
        at += part->bytes;
        return file.write(packed.sizes) == packed.sizes.size() && file.write(packed.data) == packed.data.size();
    };
    if (!append(liquidOf(frame), 0, &parts[0])) {
        return fail();
    }
    for (std::size_t i = 0; i < volumes.size(); ++i) {
        if (!append(volumeOf(frame.volumes[i]), 0, &parts[i + 1])) {
            return fail();
        }
    }
    for (std::size_t i = 0; i < counts.size(); ++i) {
        if (frame.pages && i + 1 < counts.size()) {
            frame.pages->prefetch(i + 1);
        }
        const ParticleBlock block = frame.block(i, error);
        if (!block.words) {
            return fail();
        }
        // One array: its pieces do not end where the streams do.
        std::vector<std::uint32_t> tight;
        const std::uint32_t* words = block.words.get();
        if (block.span != block.count) {
            tight.resize(static_cast<std::size_t>(block.count) * ParticleChunk::Streams);
            for (int s = 0; s < ParticleChunk::Streams; ++s) {
                std::copy_n(block.stream(s), block.count, tight.begin() + static_cast<std::ptrdiff_t>(s) * block.count);
            }
            words = tight.data();
        }
        if (!append({{const_cast<std::uint32_t*>(words), static_cast<std::size_t>(block.count) * ParticleChunk::ParticleBytes, 4}}, block.count, &parts[i + firstParticles])) {
            return fail();
        }
    }
    header.check = checkOf(header, frame.systems, volumes, parts);
    return (file.seek(0) && put(file, &header, 1) && put(file, frame.systems.data(), frame.systems.size()) && put(file, volumes.data(), volumes.size()) && put(file, parts.data(), parts.size())) || fail();
}

std::shared_ptr<SimulationFrame> SimulationFile::read(const QString& path, bool whole, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = QObject::tr("A frame of the baked simulation is missing: %1").arg(path);
        return nullptr;
    }
    auto frame = std::make_shared<SimulationFrame>();
    return readFrame(file, whole ? QString() : path, frame.get(), error) ? frame : nullptr;
}

QByteArray SimulationFile::pack(const SimulationFrame& frame) {
    QBuffer buffer;
    buffer.open(QIODevice::ReadWrite);
    QString error;
    return write(buffer, frame, &error) ? buffer.data() : QByteArray();
}
bool SimulationFile::unpack(const QByteArray& file, SimulationFrame* frame, QString* error) {
    QBuffer buffer;
    buffer.setData(file);
    buffer.open(QIODevice::ReadOnly);
    return readFrame(buffer, {}, frame, error);
}

std::shared_ptr<const SimulationFrame> SimulationFile::thinned(const std::shared_ptr<const SimulationFrame>& frame, std::int64_t most, QString* error) {
    const std::int64_t all = frame->particles();
    if (all <= most) {
        return frame;
    }
    auto made = std::make_shared<SimulationFrame>(*frame);
    made->pages.reset();
    made->blocks.clear();
    made->systems.clear();
    const double kept = static_cast<double>(most) / static_cast<double>(all);
    made->share = frame->share * static_cast<float>(1.0 / kept);
    const auto limit = static_cast<std::uint64_t>(kept * 4294967296.0);
    std::size_t block = 0;
    std::uint32_t number = 0;
    for (const SimulationFrame::System& system : frame->systems) {
        std::vector<ParticleRecord> records;
        records.reserve(static_cast<std::size_t>(static_cast<double>(system.used) * kept * 1.01) + 64);
        for (std::int32_t from = 0; from < system.used; from += ParticleChunk::Particles, ++block) {
            const ParticleBlock data = frame->block(block, error);
            if (!data.words) {
                return nullptr;
            }
            for (std::int32_t i = 0; i < data.count; ++i, ++number) {
                std::uint32_t draw = number * 747796405U + 2891336453U;
                draw = ((draw >> ((draw >> 28U) + 4U)) ^ draw) * 277803737U;
                if (((draw >> 22U) ^ draw) < limit) {
                    records.push_back(data.at(i));
                }
            }
        }
        made->add(records, std::max(static_cast<std::int32_t>(records.size()), 1));
    }
    return made;
}
