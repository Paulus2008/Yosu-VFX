#include "VolumeFile.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/Files/FileStamps.h"
#include "backend/Scene3D/Model/Hash64.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>

#ifdef FX_WITH_OPENVDB
#ifndef NOMINMAX
#define NOMINMAX
#endif
#undef foreach // Qt's; also names of OpenVDB and TBB
#undef emit
#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif
#include <openvdb/io/Stream.h>
#include <openvdb/openvdb.h>
#include <openvdb/tools/Interpolation.h>
#include <openvdb/tools/MeshToVolume.h>
#include <openvdb/tree/LeafManager.h>
#include <openvdb/tools/Statistics.h>
#endif

namespace {

constexpr int B = VolumeFrame::Brick;
constexpr std::int32_t LargestGrid = SimulationResolutions[std::size(SimulationResolutions) - 1]; // cells along an edge

std::filesystem::path pathOf(const QString& path) { return std::filesystem::path(path.toStdU16String()); }

// The files `path` stands for, by number; one without a number is number 0.
std::map<std::int32_t, QString> filesOf(const QString& path) {
    std::map<std::int32_t, QString> files;
    const QString pattern = FileStamps::sequenceOf(path);
    static const QRegularExpression number(QStringLiteral("%0?\\d*d"));
    const QFileInfo info(pattern);
    const QRegularExpressionMatch at = number.match(info.fileName());
    if (!at.hasMatch()) {
        if (QFileInfo::exists(path)) {
            files.emplace(0, path);
        }
        return files;
    }
    const QString before = info.fileName().left(at.capturedStart());
    const QString after = info.fileName().mid(at.capturedEnd());
    const QStringList names = info.dir().entryList({before + QLatin1Char('*') + after}, QDir::Files);
    for (const QString& name : names) {
        bool good = false;
        const int value = name.mid(before.size(), name.size() - before.size() - after.size()).toInt(&good);
        if (good && value >= 0) {
            files.emplace(value, info.dir().filePath(name));
        }
    }
    return files;
}

#ifdef FX_WITH_OPENVDB

using openvdb::math::half;

void initialize() {
    static const bool once = [] {
        openvdb::initialize();
        return true;
    }();
    (void)once;
}

QString failure(const QString& path, const char* what) {
    return QObject::tr("OpenVDB: %1: %2").arg(QFileInfo(path).fileName(), QString::fromUtf8(what));
}

// The grids of a file. openvdb::io::File opens paths of the system's code page only;
// this reads through a stream, and only as much as asked for.
class Archive final : public openvdb::io::Archive {
public:
    Q_DISABLE_COPY_MOVE(Archive)
    explicit Archive(const QString& path) : stream_(pathOf(path), std::ios::binary) {
        if (!stream_) {
            throw std::runtime_error("cannot be opened");
        }
        readHeader(stream_);
        metadata_->setSeekable(true);
        openvdb::io::setStreamMetadataPtr(stream_, metadata_, false);
        setFormatVersion(stream_);
        setLibraryVersion(stream_);
        openvdb::MetaMap file;
        file.readMeta(stream_);
        if (!inputHasGridOffsets()) { // written front to back: all or nothing
            stream_.clear();
            stream_.seekg(0);
            openvdb::io::Stream whole(stream_);
            const openvdb::GridPtrVecPtr grids = whole.getGrids();
            for (const openvdb::GridBase::Ptr& grid : *grids) {
                entries_.push_back({grid->getName(), {}, grid});
            }
            return;
        }
        for (std::int32_t i = 0, count = readGridCount(stream_); i < count; ++i) {
            openvdb::io::GridDescriptor about_;
            about_.read(stream_);
            entries_.push_back({about_.gridName(), about_, nullptr});
            about_.seekToEnd(stream_);
        }
    }

    // The first grid of one of these names, compared without case; null: there is none.
    openvdb::GridBase::Ptr find(std::initializer_list<const char*> names, bool whole) {
        for (const char* name : names) {
            for (Entry& entry : entries_) {
                if (QString::fromStdString(entry.name).compare(QLatin1String(name), Qt::CaseInsensitive) == 0) {
                    return entry.grid ? entry.grid : read(entry.about, whole);
                }
            }
        }
        return nullptr;
    }

private:
    struct Entry {
        std::string name;
        openvdb::io::GridDescriptor about;
        openvdb::GridBase::Ptr grid; // read already
    };
    openvdb::GridBase::Ptr read(const openvdb::io::GridDescriptor& about, bool whole) {
        stream_.clear();
        if (about.isInstance()) { // shares the cells of another one
            for (const Entry& entry : entries_) {
                if (entry.about.uniqueName() == about.instanceParentName() && !entry.about.isInstance()) {
                    return read(entry.about, whole);
                }
            }
            return nullptr;
        }
        const openvdb::GridBase::Ptr grid = openvdb::GridBase::createGrid(about.gridType());
        about.seekToGrid(stream_);
        if (whole) {
            readGrid(grid, about, stream_);
        } else {
            readGridCompression(stream_);
            grid->readMeta(stream_);
            grid->readTransform(stream_);
        }
        return grid;
    }

    std::ifstream stream_;
    // The stream keeps the address of this very pointer: it lives as long, and in one place.
    openvdb::io::StreamMetadata::Ptr metadata_{new openvdb::io::StreamMetadata};
    std::vector<Entry> entries_;
};

const std::initializer_list<const char*> DensityNames{"density", "smoke"};
const std::initializer_list<const char*> TemperatureNames{"temperature", "temp", "heat"};
const std::initializer_list<const char*> FlameNames{"flames", "flame", "fire", "burn"};
const std::initializer_list<const char*> FuelNames{"fuel"};
const std::initializer_list<const char*> VelocityNames{"vel", "velocity", "v"};

// The world is where the file has it, times Scale, plus Position.
struct Placement {
    double scale = 1.0;
    openvdb::Vec3d position;
    explicit Placement(const SimulationRow& row) : scale(std::max(static_cast<double>(row.values[VolumeFileValues::Scale]), 1e-6)) {
        const Vec3 at{row.values[VolumeFileValues::Position], row.values[VolumeFileValues::Position + 1], row.values[VolumeFileValues::Position + 2]};
        position = {at.x, at.y, at.z};
    }
    openvdb::Vec3d toWorld(const openvdb::Vec3d& file) const { return file * scale + position; }
    openvdb::Vec3d toFile(const openvdb::Vec3d& world) const { return (world - position) / scale; }
};

struct Extent {
    openvdb::Vec3d low{std::numeric_limits<double>::max()};
    openvdb::Vec3d high{std::numeric_limits<double>::lowest()};
    double voxel = 0.0;           // of the finest grid with a volume
    openvdb::Vec3d lattice{0.0};  // the middle of one of its cells
    bool cube = true;
    bool isEmpty() const { return low.x() > high.x(); }
};

openvdb::CoordBBox cellsOf(Archive& file, const std::initializer_list<const char*>& names, const openvdb::GridBase::Ptr& about) {
    const auto low = about->getMetadata<openvdb::Vec3IMetadata>(openvdb::GridBase::META_FILE_BBOX_MIN);
    const auto high = about->getMetadata<openvdb::Vec3IMetadata>(openvdb::GridBase::META_FILE_BBOX_MAX);
    if (low && high) {
        return {openvdb::Coord(low->value()), openvdb::Coord(high->value())};
    }
    const openvdb::GridBase::Ptr grid = file.find(names, true);
    return grid ? grid->evalActiveVoxelBoundingBox() : openvdb::CoordBBox();
}

void widen(Archive& file, const std::initializer_list<const char*>& names, const Placement& placement, Extent* extent) {
    const openvdb::GridBase::Ptr about = file.find(names, false);
    const openvdb::CoordBBox cells = about ? cellsOf(file, names, about) : openvdb::CoordBBox();
    if (!about || cells.empty()) {
        return;
    }
    for (int corner = 0; corner < 8; ++corner) {
        openvdb::Vec3d at;
        for (int axis = 0; axis < 3; ++axis) {
            at[axis] = (corner >> axis & 1) != 0 ? cells.max()[axis] + 0.5 : cells.min()[axis] - 0.5;
        }
        const openvdb::Vec3d world = placement.toWorld(about->indexToWorld(at));
        extent->low = openvdb::math::minComponent(extent->low, world);
        extent->high = openvdb::math::maxComponent(extent->high, world);
    }
    const double voxel = std::abs(about->voxelSize()[0]) * placement.scale;
    if (extent->voxel == 0.0 || voxel < extent->voxel) {
        extent->voxel = voxel;
        extent->lattice = placement.toWorld(about->indexToWorld(openvdb::Vec3d(cells.min().asVec3d())));
        extent->cube = about->transform().isLinear() && about->hasUniformVoxels();
    }
}

SimulationGrid gridAround(const Extent& extent, int mostCells) {
    SimulationGrid grid;
    const openvdb::Vec3d size = extent.high - extent.low;
    const double longest = std::max({size[0], size[1], size[2]});
    if (extent.isEmpty() || !(longest > 0.0) || !std::isfinite(longest) || !(extent.voxel > 0.0)) {
        return grid;
    }
    const int most = std::clamp(mostCells, 16, LargestGrid);
    // Two cells of nothing round it: the solver of the rim and the filter need them.
    const double least = longest / (most - 4);
    const double voxel = least > extent.voxel * (1.0 + 1e-6) ? least : extent.voxel;
    openvdb::Vec3d origin = extent.low - openvdb::Vec3d(2.0 * voxel);
    if (voxel == extent.voxel && extent.cube) { // cell on cell
        for (int axis = 0; axis < 3; ++axis) {
            const double corner = extent.lattice[axis] - 0.5 * voxel;
            origin[axis] = corner + std::round((origin[axis] - corner) / voxel) * voxel;
        }
    }
    for (int axis = 0; axis < 3; ++axis) {
        const int cells = static_cast<int>(std::ceil((extent.high[axis] - origin[axis]) / voxel - 1e-6)) + 2;
        grid.size[axis] = std::min((cells + B - 1) / B * B, LargestGrid + B);
    }
    grid.voxel = static_cast<float>(voxel);
    grid.origin = {static_cast<float>(origin[0]), static_cast<float>(origin[1]), static_cast<float>(origin[2])};
    return grid;
}

// Bricks of `grid` a volume reaches into.
template <typename Grid>
void mark(const Grid& volume, const Placement& placement, const SimulationGrid& grid, std::vector<std::uint8_t>* bricks) {
    const std::int32_t count[3] = {grid.size[0] / B, grid.size[1] / B, grid.size[2] / B};
    const auto touch = [&](const openvdb::CoordBBox& cells) {
        openvdb::Vec3d low(std::numeric_limits<double>::max());
        openvdb::Vec3d high(std::numeric_limits<double>::lowest());
        for (int corner = 0; corner < 8; ++corner) {
            openvdb::Vec3d at;
            for (int axis = 0; axis < 3; ++axis) {
                at[axis] = (corner >> axis & 1) != 0 ? cells.max()[axis] + 1.0 : cells.min()[axis] - 1.0;
            }
            const openvdb::Vec3d world = placement.toWorld(volume.indexToWorld(at));
            low = openvdb::math::minComponent(low, world);
            high = openvdb::math::maxComponent(high, world);
        }
        const double origin[3] = {grid.origin.x, grid.origin.y, grid.origin.z};
        std::int32_t from[3];
        std::int32_t to[3];
        for (int axis = 0; axis < 3; ++axis) {
            const double brick = static_cast<double>(grid.voxel) * B;
            from[axis] = static_cast<std::int32_t>(std::clamp(std::floor((low[axis] - origin[axis]) / brick), 0.0, static_cast<double>(count[axis])));
            to[axis] = static_cast<std::int32_t>(std::clamp(std::floor((high[axis] - origin[axis]) / brick), -1.0, static_cast<double>(count[axis] - 1)));
        }
        for (std::int32_t z = from[2]; z <= to[2]; ++z) {
            for (std::int32_t y = from[1]; y <= to[1]; ++y) {
                for (std::int32_t x = from[0]; x <= to[0]; ++x) {
                    (*bricks)[static_cast<std::size_t>(x + count[0] * (y + count[1] * z))] = 1;
                }
            }
        }
    };
    for (auto leaf = volume.tree().cbeginLeaf(); leaf; ++leaf) {
        if (!leaf->isEmpty()) {
            touch(leaf->getNodeBoundingBox());
        }
    }
    auto tile = volume.tree().cbeginValueOn();
    tile.setMaxDepth(Grid::TreeType::ValueOnCIter::LEAF_DEPTH - 1);
    for (; tile; ++tile) {
        openvdb::CoordBBox cells;
        tile.getBoundingBox(cells);
        touch(cells);
    }
}

// Whole numbers where they are meant: a cell on a cell keeps its value.
openvdb::Vec3d snapped(openvdb::Vec3d at) {
    for (int axis = 0; axis < 3; ++axis) {
        const double whole = std::round(at[axis]);
        at[axis] = std::abs(at[axis] - whole) < 2e-3 ? whole : at[axis];
    }
    return at;
}

std::uint16_t halfOf(double value) {
    const half h(static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -65504.0, 65504.0)));
    std::uint16_t bits = 0;
    static_assert(sizeof h == sizeof bits, "16 bit");
    std::memcpy(&bits, &h, sizeof bits);
    return bits;
}
float floatOf(std::uint16_t bits) {
    half h;
    std::memcpy(&h, &bits, sizeof bits);
    return static_cast<float>(h);
}

// Fills one of the four numbers of every cell of `frame`. `shift`: the place in the
// cell (its middle is 0), `among`: the same in cells of the file.
template <typename Grid, typename Part>
void sample(const Grid& volume, const Placement& placement, const openvdb::Vec3d& shift, const openvdb::Vec3d& among, double factor, int channel, Part part,
            std::vector<std::uint16_t>* numbers, const VolumeFrame& frame) {
    const SimulationGrid& grid = frame.grid;
    const std::int32_t across = grid.size[0] / B;
    const std::int32_t up = grid.size[1] / B;
    const double coarser = grid.voxel / (volume.voxelSize()[0] * placement.scale);
    const int taps = std::clamp(static_cast<int>(std::ceil(coarser - 0.05)), 1, 4); // of a smaller grid the mean
    parallelFor(static_cast<int>(frame.bricks.size()), [&](int first, int last) {
        auto accessor = volume.getConstAccessor();
        for (int b = first; b < last; ++b) {
            const std::int32_t brick = frame.bricks[static_cast<std::size_t>(b)];
            const std::int32_t at[3] = {brick % across * B, brick / across % up * B, brick / (across * up) * B};
            std::uint16_t* out = numbers->data() + static_cast<std::size_t>(b) * B * B * B * 4 + channel;
            for (int cell = 0; cell < B * B * B; ++cell, out += 4) {
                const openvdb::Vec3d place(at[0] + cell % B, at[1] + cell / B % B, at[2] + cell / (B * B));
                double sum = 0.0;
                for (int tap = 0; tap < taps * taps * taps; ++tap) {
                    const openvdb::Vec3d off((tap % taps + 0.5) / taps, (tap / taps % taps + 0.5) / taps, (tap / (taps * taps) + 0.5) / taps);
                    const openvdb::Vec3d world = openvdb::Vec3d(grid.origin.x, grid.origin.y, grid.origin.z) + (place + off + shift) * static_cast<double>(grid.voxel);
                    const openvdb::Vec3d index = snapped(volume.worldToIndex(placement.toFile(world)) + among);
                    typename Grid::ValueType value;
                    openvdb::tools::BoxSampler::sample(accessor, index, value);
                    sum += static_cast<double>(part(value));
                }
                *out = halfOf(sum / (taps * taps * taps) * factor);
            }
        }
    }, 8);
}

// Calls `use` with the grid as what it is; false: numbers this does not know.
template <typename... Kinds, typename Use>
bool with(const openvdb::GridBase::Ptr& grid, Use use) {
    return ((grid && grid->isType<Kinds>() ? (use(*openvdb::gridPtrCast<Kinds>(grid)), true) : false) || ...);
}

std::shared_ptr<VolumeFrame> readFrame(const QString& path, const SimulationRow& row, const SimulationGrid& grid) {
    const std::vector<float>& v = row.values;
    const Placement placement(row);
    Archive file(path);
    const openvdb::GridBase::Ptr scalars[4] = {file.find(DensityNames, true), file.find(TemperatureNames, true), file.find(FuelNames, true),
                                               file.find(FlameNames, true)};
    const double factors[4] = {v[VolumeFileValues::Density], v[VolumeFileValues::Temperature], v[VolumeFileValues::Flames], v[VolumeFileValues::Flames]};
    const openvdb::GridBase::Ptr vector = file.find(VelocityNames, true);
    openvdb::GridBase::Ptr parts[3];
    if (!vector) {
        parts[0] = file.find({"vel.x", "velx", "vel_x"}, true);
        parts[1] = file.find({"vel.y", "vely", "vel_y"}, true);
        parts[2] = file.find({"vel.z", "velz", "vel_z"}, true);
    }

    auto frame = std::make_shared<VolumeFrame>();
    frame->grid = grid;
    std::vector<std::uint8_t> holds(static_cast<std::size_t>(grid.voxels() / (B * B * B)), 0);
    const auto touch = [&](const auto& volume) { mark(volume, placement, grid, &holds); };
    for (const openvdb::GridBase::Ptr& scalar : scalars) {
        with<openvdb::FloatGrid, openvdb::DoubleGrid>(scalar, touch);
    }
    with<openvdb::Vec3SGrid, openvdb::Vec3DGrid>(vector, touch);
    for (const openvdb::GridBase::Ptr& part : parts) {
        with<openvdb::FloatGrid, openvdb::DoubleGrid>(part, touch);
    }
    for (std::size_t brick = 0; brick < holds.size(); ++brick) {
        if (holds[brick]) {
            frame->bricks.push_back(static_cast<std::int32_t>(brick));
        }
    }
    const std::size_t numbers = frame->bricks.size() * B * B * B * 4;
    frame->scalars.assign(numbers, 0);
    frame->velocity.assign(numbers, 0);
    const openvdb::Vec3d nowhere(0.0);
    for (int channel = 0; channel < 4; ++channel) {
        with<openvdb::FloatGrid, openvdb::DoubleGrid>(scalars[channel], [&](const auto& volume) {
            sample(volume, placement, nowhere, nowhere, factors[channel], channel, [](auto value) { return std::max(static_cast<double>(value), 0.0); }, &frame->scalars, *frame);
        });
    }
    const double speed = v[VolumeFileValues::Velocity] * placement.scale;
    for (int axis = 0; axis < 3; ++axis) {
        openvdb::Vec3d face(0.0); // ours lie on the lower faces
        face[axis] = -0.5;
        openvdb::Vec3d among(0.0);
        with<openvdb::Vec3SGrid, openvdb::Vec3DGrid>(vector, [&](const auto& volume) {
            among[axis] = volume.getGridClass() == openvdb::GRID_STAGGERED ? 0.5 : 0.0;
            sample(volume, placement, face, among, speed, axis, [axis](const auto& value) { return value[axis]; }, &frame->velocity, *frame);
        });
        with<openvdb::FloatGrid, openvdb::DoubleGrid>(parts[axis], [&](const auto& volume) {
            sample(volume, placement, face, among, speed, axis, [](auto value) { return value; }, &frame->velocity, *frame);
        });
    }
    return frame;
}

// One channel of the bricks as a sparse grid; cells of nothing are not in it.
openvdb::GridBase::Ptr gridOf(const std::string& name, const VolumeFrame& frame, const std::vector<std::uint16_t>& numbers, int channel,
                              const openvdb::math::Transform::Ptr& transform) {
    using Leaf = openvdb::FloatTree::LeafNodeType;
    static_assert(Leaf::DIM == B, "a brick is a leaf");
    const std::int32_t across = frame.grid.size[0] / B;
    const std::int32_t up = frame.grid.size[1] / B;
    std::vector<std::unique_ptr<Leaf>> leaves(frame.bricks.size());
    parallelFor(static_cast<int>(leaves.size()), [&](int first, int last) {
        for (int b = first; b < last; ++b) {
            const std::int32_t brick = frame.bricks[static_cast<std::size_t>(b)];
            auto leaf = std::make_unique<Leaf>(openvdb::Coord(brick % across * B, brick / across % up * B, brick / (across * up) * B), 0.0F, false);
            const std::uint16_t* in = numbers.data() + static_cast<std::size_t>(b) * B * B * B * 4 + channel;
            for (int cell = 0; cell < B * B * B; ++cell, in += 4) {
                const float value = floatOf(*in);
                if (value != 0.0F) {
                    leaf->setValueOn(static_cast<openvdb::Index>((cell % B) * B * B + (cell / B % B) * B + cell / (B * B)), value);
                }
            }
            if (!leaf->isEmpty()) {
                leaves[static_cast<std::size_t>(b)] = std::move(leaf);
            }
        }
    }, 32);
    const openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.0F);
    for (std::unique_ptr<Leaf>& leaf : leaves) {
        if (leaf) {
            grid->tree().addLeaf(leaf.release());
        }
    }
    grid->setName(name);
    grid->setTransform(transform);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    grid->setSaveFloatAsHalf(true);
    return grid;
}
openvdb::GridBase::Ptr velocityOf(const std::string& name, const VolumeFrame& frame, const openvdb::math::Transform::Ptr& transform) {
    using Leaf = openvdb::Vec3STree::LeafNodeType;
    const std::int32_t across = frame.grid.size[0] / B;
    const std::int32_t up = frame.grid.size[1] / B;
    const openvdb::Vec3SGrid::Ptr grid = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.0F));
    std::vector<std::unique_ptr<Leaf>> leaves(frame.bricks.size());
    parallelFor(static_cast<int>(leaves.size()), [&](int first, int last) {
        for (int b = first; b < last; ++b) {
            const std::int32_t brick = frame.bricks[static_cast<std::size_t>(b)];
            auto leaf = std::make_unique<Leaf>(openvdb::Coord(brick % across * B, brick / across % up * B, brick / (across * up) * B), openvdb::Vec3s(0.0F), false);
            const std::uint16_t* in = frame.velocity.data() + static_cast<std::size_t>(b) * B * B * B * 4;
            for (int cell = 0; cell < B * B * B; ++cell, in += 4) {
                leaf->setValueOn(static_cast<openvdb::Index>((cell % B) * B * B + (cell / B % B) * B + cell / (B * B)),
                                 openvdb::Vec3s(floatOf(in[0]), floatOf(in[1]), floatOf(in[2])));
            }
            leaves[static_cast<std::size_t>(b)] = std::move(leaf);
        }
    }, 32);
    for (std::unique_ptr<Leaf>& leaf : leaves) {
        grid->tree().addLeaf(leaf.release());
    }
    grid->setName(name);
    grid->setTransform(transform);
    grid->setGridClass(openvdb::GRID_STAGGERED);
    grid->setVectorType(openvdb::VEC_CONTRAVARIANT_RELATIVE);
    grid->setSaveFloatAsHalf(true);
    return grid;
}

// The distance to a closed mesh and how fast it moves there.
struct Triangles {
    const MeshData& mesh;
    const openvdb::math::Transform& transform;
    std::size_t polygonCount() const { return mesh.indices.size() / 3; }
    std::size_t pointCount() const { return mesh.positions.size() / 3; }
    static std::size_t vertexCount(std::size_t) { return 3; }
    openvdb::Vec3d point(std::size_t triangle, std::size_t corner) const {
        const float* p = mesh.positions.data() + static_cast<std::size_t>(mesh.indices[triangle * 3 + corner]) * 3;
        return {p[0], p[1], p[2]};
    }
    void getIndexSpacePoint(std::size_t triangle, std::size_t corner, openvdb::Vec3d& out) const { out = transform.worldToIndex(point(triangle, corner)); }
};
void appendSurface(const MovingMesh& surface, const SimulationGrid& cells, const std::string& velocityName, openvdb::GridPtrVec* grids) {
    const openvdb::math::Transform::Ptr transform = openvdb::math::Transform::createLinearTransform(cells.voxel);
    transform->postTranslate(openvdb::Vec3d(cells.origin.x, cells.origin.y, cells.origin.z) + openvdb::Vec3d(0.5 * cells.voxel));
    static const MeshData none;
    const Triangles triangles{surface.mesh ? *surface.mesh : none, *transform};
    openvdb::Int32Grid nearest{static_cast<openvdb::Int32>(openvdb::util::INVALID_IDX)};
    const openvdb::FloatGrid::Ptr distance = openvdb::tools::meshToVolume<openvdb::FloatGrid>(triangles, *transform, 3.0F, 3.0F, 0, &nearest);
    distance->setName("surface");
    distance->setGridClass(openvdb::GRID_LEVEL_SET);
    distance->setSaveFloatAsHalf(true);
    grids->push_back(distance);

    const openvdb::Vec3SGrid::Ptr velocity = openvdb::Vec3SGrid::create(
        openvdb::Vec3STree::Ptr(new openvdb::Vec3STree(distance->tree(), openvdb::Vec3s(0.0F), openvdb::TopologyCopy())));
    openvdb::tree::LeafManager<openvdb::Vec3STree> leaves(velocity->tree());
    leaves.foreach([&](openvdb::Vec3STree::LeafNodeType& leaf, std::size_t) {
        const auto of = nearest.getConstAccessor();
        for (auto cell = leaf.beginValueOn(); cell; ++cell) {
            const openvdb::Int32 t = of.getValue(cell.getCoord());
            if (t < 0 || static_cast<std::size_t>(t) >= triangles.polygonCount()) {
                continue;
            }
            const auto triangle = static_cast<std::size_t>(t);
            openvdb::Vec3d at; // the nearest place in it, by its corners
            openvdb::math::closestPointOnTriangleToPoint(triangles.point(triangle, 0), triangles.point(triangle, 1), triangles.point(triangle, 2),
                                                         transform->indexToWorld(cell.getCoord()), at);
            openvdb::Vec3s sum(0.0F);
            for (std::size_t corner = 0; corner < 3; ++corner) {
                const float* v = surface.velocities.data() + static_cast<std::size_t>(triangles.mesh.indices[triangle * 3 + corner]) * 3;
                sum += openvdb::Vec3s(v[0], v[1], v[2]) * static_cast<float>(at[static_cast<int>(corner)]);
            }
            cell.setValue(sum);
        }
    });
    velocity->setName(velocityName);
    velocity->setTransform(transform);
    velocity->setVectorType(openvdb::VEC_CONTRAVARIANT_RELATIVE);
    velocity->setSaveFloatAsHalf(true);
    grids->push_back(velocity);
}

#endif

} // namespace

bool writeVolumeFile(const QString& path, const SimulationFrame& frame, const MovingMesh* surface, QString* error) {
#ifdef FX_WITH_OPENVDB
    const bool flows = surface && !frame.liquid.isEmpty();
    const bool holds = std::any_of(frame.volumes.begin(), frame.volumes.end(), [](const VolumeFrame& volume) { return !volume.isEmpty(); });
    if (!holds && !flows) {
        *error = QObject::tr("The simulation has neither a volume nor a liquid.");
        return false;
    }
    const QString part = path + QStringLiteral(".part");
    try {
        initialize();
        openvdb::GridPtrVec grids;
        for (std::size_t i = 0; i < frame.volumes.size(); ++i) {
            const VolumeFrame& volume = frame.volumes[i];
            if (volume.isEmpty()) {
                continue;
            }
            const double voxel = volume.grid.voxel;
            const openvdb::math::Transform::Ptr transform = openvdb::math::Transform::createLinearTransform(voxel);
            // Whole numbers are the middles of the cells.
            transform->postTranslate(openvdb::Vec3d(volume.grid.origin.x, volume.grid.origin.y, volume.grid.origin.z) + openvdb::Vec3d(0.5 * voxel));
            const std::string which = i == 0 ? std::string() : "_" + std::to_string(i + 1);
            static constexpr const char* Names[] = {"density", "temperature", "fuel", "flames"};
            for (int channel = 0; channel < 4; ++channel) {
                grids.push_back(gridOf(Names[channel] + which, volume, volume.scalars, channel, transform));
            }
            if (!volume.velocity.empty()) {
                grids.push_back(velocityOf("vel" + which, volume, transform));
            }
        }
        if (flows) {
            appendSurface(*surface, frame.liquid.grid, grids.empty() ? "vel" : "surface_vel", &grids);
        }
        struct Writer final : openvdb::io::Archive { // with offsets, so that a reader can pick a grid
            void to(std::ostream& stream, const openvdb::GridPtrVec& all) const { openvdb::io::Archive::write(stream, all, true); }
        };
        std::ofstream stream(pathOf(part), std::ios::binary | std::ios::trunc);
        if (!stream) {
            throw std::runtime_error("cannot be written");
        }
        Writer().to(stream, grids);
        stream.close();
        if (!stream) {
            throw std::runtime_error("cannot be written, the drive may be full");
        }
        std::filesystem::rename(pathOf(part), pathOf(path));
        return true;
    } catch (const std::exception& problem) {
        *error = failure(path, problem.what());
    }
    QFile::remove(part);
    return false;
#else
    (void)path;
    (void)frame;
    (void)surface;
    *error = QObject::tr("This build has no OpenVDB.");
    return false;
#endif
}

const VolumeFiles::Sequence& VolumeFiles::sequence(const SimulationRow& row, int voxelShare) {
    const QString path = QString::fromStdString(row.text);
    Hasher64 hasher;
    hasher.addString(row.text);
    hasher.add(FileStamps::shared().of(FileStamps::sequenceOf(path)));
    for (const int value : {VolumeFileValues::Scale, VolumeFileValues::Position, VolumeFileValues::Position + 1, VolumeFileValues::Position + 2, VolumeFileValues::Resolution}) {
        hasher.add(row.values[static_cast<std::size_t>(value)]);
    }
    hasher.add(voxelShare);
    const std::uint64_t key = hasher.value();
    const auto known = std::find_if(sequences_.begin(), sequences_.end(), [key](const Sequence& s) { return s.key == key; });
    if (known != sequences_.end()) {
        std::rotate(known, known + 1, sequences_.end());
        return sequences_.back();
    }
    Sequence made;
    made.key = key;
    made.files = filesOf(path);
    if (made.files.empty()) {
        made.error = path.isEmpty() ? QObject::tr("OpenVDB Import: no file is chosen.") : QObject::tr("OpenVDB Import: \"%1\" does not exist.").arg(path);
    }
#ifdef FX_WITH_OPENVDB
    if (!made.files.empty()) {
        initialize();
        const Placement placement(row);
        Extent extent;
        for (const auto& [number, file] : made.files) {
            try {
                Archive archive(file);
                for (const auto& names : {DensityNames, TemperatureNames, FlameNames, FuelNames, VelocityNames, {"vel.x", "velx", "vel_x"}}) {
                    widen(archive, names, placement, &extent);
                }
            } catch (const std::exception& problem) {
                made.error = failure(file, problem.what()); // the others may do
            }
        }
        const auto choice = std::clamp(static_cast<int>(std::lround(row.values[VolumeFileValues::Resolution])), 0, static_cast<int>(std::size(SimulationResolutions)) - 1);
        made.grid = gridAround(extent, SimulationResolutions[choice] / std::max(voxelShare, 1));
        if (made.grid.isEmpty() && made.error.isEmpty()) {
            made.error = QObject::tr("OpenVDB Import: \"%1\" holds no density, temperature, flames or vel.").arg(QFileInfo(path).fileName());
        }
    }
#else
    made.error = QObject::tr("This build has no OpenVDB.");
#endif
    if (sequences_.size() >= KeptSequences) {
        sequences_.erase(sequences_.begin());
    }
    sequences_.push_back(std::move(made));
    return sequences_.back();
}

SimulationGrid VolumeFiles::grid(const SimulationRow& row, int voxelShare, QString* error) {
    const Sequence& found = sequence(row, voxelShare);
    *error = found.error;
    return found.grid;
}

std::uint64_t VolumeFiles::identityOf(const Sequence& sequence, const SimulationRow& row, std::int32_t step, const QString** path) {
    Hasher64 hasher(sequence.key);
    if (!sequence.files.empty()) {
        const std::int64_t wanted = std::int64_t(sequence.files.begin()->first) + step + std::lround(row.values[VolumeFileValues::Offset]);
        auto file = sequence.files.begin();
        for (auto next = file; next != sequence.files.end() && next->first <= wanted; ++next) {
            file = next;
        }
        *path = &file->second;
        hasher.add(file->first);
    }
    hasher.addBytes(row.values.data() + VolumeFileValues::Density, 4 * sizeof(float)); // the factors
    return std::max<std::uint64_t>(hasher.value(), 1);
}

std::uint64_t VolumeFiles::identity(const SimulationRow& row, int voxelShare, std::int32_t step) {
    const QString* path = nullptr;
    return identityOf(sequence(row, voxelShare), row, step, &path);
}

std::shared_ptr<const VolumeFrame> VolumeFiles::frame(const SimulationRow& row, int voxelShare, std::int32_t step, QString* error) {
    const Sequence& found = sequence(row, voxelShare);
    if (found.grid.isEmpty()) {
        *error = found.error;
        return nullptr;
    }
    const QString* file = nullptr;
    const std::uint64_t key = identityOf(found, row, step, &file);
    const auto known = std::find_if(frames_.begin(), frames_.end(), [key](const Read& read) { return read.key == key; });
    if (known != frames_.end()) {
        std::rotate(known, known + 1, frames_.end());
        return frames_.back().frame;
    }
    std::shared_ptr<const VolumeFrame> frame;
#ifdef FX_WITH_OPENVDB
    try {
        frame = readFrame(*file, row, found.grid);
    } catch (const std::exception& problem) {
        *error = failure(*file, problem.what());
        return nullptr;
    }
#endif
    std::uint64_t held = frame ? frame->bytes() : 0;
    for (const Read& read : frames_) {
        held += read.frame ? read.frame->bytes() : 0;
    }
    while (frames_.size() >= KeptFrames && held > HeldBytes) {
        held -= frames_.front().frame ? frames_.front().frame->bytes() : 0;
        frames_.erase(frames_.begin());
    }
    frames_.push_back({key, frame});
    return frame;
}
