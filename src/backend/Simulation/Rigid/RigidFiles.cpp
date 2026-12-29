#include "RigidFiles.h"

#include "backend/Simulation/PackedArrays.h"

#include <algorithm>
#include <cstring>
#include <type_traits>

namespace {

constexpr std::uint32_t FrameMagic = 0x44425246; // "FRBD"
constexpr std::uint32_t SolidMagic = 0x4C4F5346; // "FSOL"
constexpr std::uint32_t Version = 2; // 2: letters are bodies of their own, every material of a mesh
constexpr std::uint32_t MostRows = 1U << 28U;

struct Header {
    std::uint32_t magic = 0;
    std::uint32_t version = Version;
    std::uint32_t rows[6] = {};
    std::uint64_t key = 0; // of a solid; the step of a frame
    std::uint64_t check = 0;
    std::uint32_t pieces = 0;
    std::uint32_t unused = 0;
};
static_assert(sizeof(Header) == 56, "the file does not depend on the compiler");
static_assert(sizeof(RigidSolid::Range) == 12 && sizeof(RigidLayout::Body) == 16 && sizeof(Vec3) == 12, "written as they are");

struct PieceRecord { // without what the compiler puts between
    Vec3 centre;
    Vec3 low;
    Vec3 high;
    float volume;
    std::int32_t numbers[6];
};
static_assert(sizeof(PieceRecord) == 64, "written as it is");

QByteArray fileOf(Header header, const std::vector<PackedArray>& arrays) {
    const PackedArrays packed = packArrays(arrays);
    header.check = packed.check;
    header.pieces = packed.pieces;
    return QByteArray(reinterpret_cast<const char*>(&header), sizeof header) + packed.sizes + packed.data;
}
bool readHeader(const QByteArray& file, std::uint32_t magic, Header* header) {
    if (static_cast<std::size_t>(file.size()) < sizeof(Header)) {
        return false;
    }
    std::memcpy(header, file.constData(), sizeof(Header));
    return header->magic == magic && header->version == Version && std::all_of(header->rows, header->rows + 6, [](std::uint32_t n) { return n <= MostRows; });
}
bool within(std::int64_t first, std::int64_t count, std::size_t size) {
    return first >= 0 && count >= 0 && first + count <= static_cast<std::int64_t>(size);
}

} // namespace

QByteArray RigidFiles::packSolid(const RigidSolid& solid) {
    std::vector<PieceRecord> pieces;
    pieces.reserve(solid.pieces.size());
    for (const RigidSolid::Piece& p : solid.pieces) {
        pieces.push_back({p.centre, p.low, p.high, p.volume, {p.firstRange, p.ranges, p.firstPoint, p.points, p.closed ? 1 : 0, p.cluster}});
    }
    Header header;
    header.magic = SolidMagic;
    header.key = solid.key;
    header.rows[0] = static_cast<std::uint32_t>(solid.mesh->vertexCount());
    header.rows[1] = static_cast<std::uint32_t>(solid.mesh->indices.size());
    header.rows[2] = static_cast<std::uint32_t>(solid.ranges.size());
    header.rows[3] = static_cast<std::uint32_t>(pieces.size());
    header.rows[4] = static_cast<std::uint32_t>(solid.points.size());
    return fileOf(header, {packedArray(solid.mesh->positions, 4), packedArray(solid.mesh->normals, 4), packedArray(solid.mesh->uvs, 4),
                           packedArray(solid.mesh->indices, 4), packedArray(solid.ranges, 4), packedArray(pieces, 4), packedArray(solid.points, 4)});
}

RigidSolidHandle RigidFiles::unpackSolid(const QByteArray& file) {
    Header header;
    if (!readHeader(file, SolidMagic, &header)) {
        return nullptr;
    }
    auto mesh = std::make_shared<MeshData>();
    auto solid = std::make_shared<RigidSolid>();
    std::vector<PieceRecord> pieces(header.rows[3]);
    mesh->positions.resize(std::size_t(header.rows[0]) * 3);
    mesh->normals.resize(std::size_t(header.rows[0]) * 3);
    mesh->uvs.resize(std::size_t(header.rows[0]) * 2);
    mesh->indices.resize(header.rows[1]);
    solid->ranges.resize(header.rows[2]);
    solid->points.resize(header.rows[4]);
    if (!unpackArrays(file, sizeof header, header.pieces, header.check,
                      {packedArray(mesh->positions, 4), packedArray(mesh->normals, 4), packedArray(mesh->uvs, 4), packedArray(mesh->indices, 4),
                       packedArray(solid->ranges, 4), packedArray(pieces, 4), packedArray(solid->points, 4)})) {
        return nullptr;
    }
    const bool sound = std::all_of(mesh->indices.begin(), mesh->indices.end(), [&](std::uint32_t i) { return i < header.rows[0]; }) &&
                       std::all_of(solid->ranges.begin(), solid->ranges.end(), [&](const RigidSolid::Range& r) { return within(r.first, r.count, mesh->indices.size()); }) &&
                       std::all_of(pieces.begin(), pieces.end(), [&](const PieceRecord& p) { return within(p.numbers[0], p.numbers[1], solid->ranges.size()); });
    if (!sound) {
        return nullptr;
    }
    solid->pieces.reserve(pieces.size());
    for (const PieceRecord& p : pieces) {
        solid->pieces.push_back({p.centre, p.low, p.high, p.volume, p.numbers[0], p.numbers[1], p.numbers[2], p.numbers[3], p.numbers[4] != 0, p.numbers[5]});
    }
    mesh->finalize();
    solid->key = header.key;
    solid->mesh = std::move(mesh);
    return solid;
}

QByteArray RigidFiles::packFrame(const RigidFrame& frame) {
    std::vector<std::uint64_t> keys;
    for (const RigidSolidHandle& solid : frame.layout->solids) {
        keys.push_back(solid->key);
    }
    Header header;
    header.magic = FrameMagic;
    header.key = static_cast<std::uint64_t>(frame.step);
    header.rows[0] = static_cast<std::uint32_t>(keys.size());
    header.rows[1] = static_cast<std::uint32_t>(frame.layout->bodies.size());
    header.rows[2] = static_cast<std::uint32_t>(frame.layout->pieces.size());
    header.rows[3] = static_cast<std::uint32_t>(frame.events.size());
    return fileOf(header, {packedArray(keys, 8), packedArray(frame.layout->bodies, 4), packedArray(frame.layout->pieces, 4), packedArray(frame.motions, 4),
                           packedArray(frame.events, 4)});
}

bool RigidFiles::unpackFrame(const QByteArray& file, const std::function<RigidSolidHandle(std::uint64_t)>& solidOf, RigidFrame* frame) {
    Header header;
    *frame = {};
    if (!readHeader(file, FrameMagic, &header)) {
        return false;
    }
    auto layout = std::make_shared<RigidLayout>();
    std::vector<std::uint64_t> keys(header.rows[0]);
    layout->bodies.resize(header.rows[1]);
    layout->pieces.resize(header.rows[2]);
    frame->motions.resize(header.rows[1]);
    frame->events.resize(header.rows[3]);
    if (!unpackArrays(file, sizeof header, header.pieces, header.check,
                      {packedArray(keys, 8), packedArray(layout->bodies, 4), packedArray(layout->pieces, 4), packedArray(frame->motions, 4), packedArray(frame->events, 4)})) {
        return false;
    }
    for (const std::uint64_t key : keys) {
        layout->solids.push_back(solidOf(key));
        if (!layout->solids.back()) {
            return false;
        }
    }
    for (const RigidLayout::Body& body : layout->bodies) {
        if (!within(body.solid, 1, layout->solids.size()) || !within(body.first, body.count, layout->pieces.size())) {
            return false;
        }
        const std::size_t pieces = layout->solids[static_cast<std::size_t>(body.solid)]->pieces.size();
        for (std::int32_t i = 0; i < body.count; ++i) {
            if (!within(layout->pieces[static_cast<std::size_t>(body.first + i)], 1, pieces)) {
                return false;
            }
        }
    }
    frame->step = static_cast<std::int32_t>(header.key);
    frame->layout = std::move(layout);
    return true;
}
