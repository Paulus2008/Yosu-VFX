#include "SurfaceSequence.h"

#include <QFile>
#include <QFileInfo>
#include <QObject>

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <list>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef FX_WITH_ALEMBIC
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Alembic/AbcCoreOgawa/All.h>
#include <Alembic/AbcGeom/All.h>

namespace {
namespace Abc = Alembic::Abc;
namespace Geom = Alembic::AbcGeom;
std::filesystem::path pathOf(const QString& path) { return std::filesystem::path(path.toStdU16String()); }
// Of no values it needs an address all the same: null means as before.
template <typename Sample, typename Number>
Sample sampleOf(const std::vector<Number>& values, std::size_t each = 1) {
    static const std::array<float, 4> nothing{};
    return Sample(reinterpret_cast<const typename Sample::value_type*>(values.empty() ? static_cast<const void*>(nothing.data()) : values.data()), values.size() / each);
}
QString failure(const QString& path, const char* what) { return QObject::tr("Alembic: %1: %2").arg(QFileInfo(path).fileName(), QString::fromUtf8(what)); }
} // namespace

struct SurfaceSequence::File {
    static constexpr const char* Liquid = "liquid";

    File(const QString& target, double framesPerSecond, int first) : path(target), stream(pathOf(target + QStringLiteral(".part")), std::ios::binary | std::ios::trunc) {
        if (!stream) {
            throw std::runtime_error("cannot be written");
        }
        // Not by its name: the library knows those of the system's code page only.
        Abc::MetaData about;
        about.set(Abc::kApplicationNameKey, "Yosu VFX");
        archive = Abc::OArchive(Alembic::AbcCoreOgawa::WriteArchive()(&stream, about), Abc::kWrapExisting);
        const double frame = 1.0 / std::max(framesPerSecond, 1.0);
        times = archive.addTimeSampling(Abc::TimeSampling(frame, first * frame));
    }

    struct Mesh {
        std::string name;
        Geom::OPolyMesh mesh;
        Geom::OV3fGeomParam v; // go before it: each writes its end into the next
        Geom::OFloatGeomParam foam;
        ~Mesh() {
            foam.reset();
            v.reset();
            mesh.reset();
        }
    };
    // That of `name` with the moving mesh of this frame; it may appear in the middle.
    void add(const std::string& name, const MovingMesh& moving) {
        const auto known = std::find_if(meshes.begin(), meshes.end(), [&name](const Mesh& m) { return m.name == name; });
        if (known != meshes.end()) {
            put(*known, moving);
        } else if (moving.mesh) {
            Mesh& made = meshes.emplace_back();
            made.name = name;
            made.mesh = Geom::OPolyMesh(archive.getTop(), name, times);
            made.v = Geom::OV3fGeomParam(made.mesh.getSchema().getArbGeomParams(), "v", false, Geom::kVertexScope, 1, times);
            if (name == Liquid) {
                made.foam = Geom::OFloatGeomParam(made.mesh.getSchema().getArbGeomParams(), "foam", false, Geom::kVertexScope, 1, times);
            }
            for (int i = 0; i < frames; ++i) {
                put(made, {});
            }
            put(made, moving);
        }
    }
    void put(Mesh& to, const MovingMesh& moving) {
        static const MeshData none;
        const MeshData& mesh = moving.mesh ? *moving.mesh : none;
        const std::size_t points = mesh.positions.size() / 3;
        const std::size_t faces = mesh.indices.size() / 3;
        counts.resize(faces, 3);
        corners.resize(faces * 3);
        for (std::size_t i = 0; i < faces * 3; ++i) { // its outside is where the corners go clockwise
            corners[i] = static_cast<std::int32_t>(mesh.indices[i / 3 * 3 + 2 - i % 3]);
        }
        const auto velocities = sampleOf<Abc::V3fArraySample>(moving.velocities, 3);
        Geom::OPolyMeshSchema::Sample all(sampleOf<Abc::P3fArraySample>(mesh.positions, 3), sampleOf<Abc::Int32ArraySample>(corners),
                                          sampleOf<Abc::Int32ArraySample>(counts), Geom::OV2fGeomParam::Sample(),
                                          Geom::ON3fGeomParam::Sample(sampleOf<Abc::N3fArraySample>(mesh.normals, 3), Geom::kVertexScope));
        all.setVelocities(velocities);
        to.mesh.getSchema().set(all);
        to.v.set(Geom::OV3fGeomParam::Sample(velocities, Geom::kVertexScope)); // the same numbers are in the file once
        if (to.foam) {
            foams.resize(points);
            for (std::size_t i = 0; i < points; ++i) {
                foams[i] = mesh.uvs[i * 2];
            }
            to.foam.set(Geom::OFloatGeomParam::Sample(sampleOf<Abc::FloatArraySample>(foams), Geom::kVertexScope));
        }
    }

    QString path;
    std::ofstream stream; // outlives what writes into it
    Abc::OArchive archive;
    std::uint32_t times = 0;
    std::list<Mesh> meshes;
    int frames = 0;
    std::vector<std::int32_t> corners;
    std::vector<std::int32_t> counts;
    std::vector<float> foams;
};

SurfaceSequence::SurfaceSequence() = default;
SurfaceSequence::~SurfaceSequence() {
    if (file_) {
        const QString part = file_->path + QStringLiteral(".part");
        file_.reset();
        QFile::remove(part);
    }
}

bool SurfaceSequence::begin(const QString& path, double framesPerSecond, int first, QString* error) {
    try {
        file_ = std::make_unique<File>(path, framesPerSecond, first);
        return true;
    } catch (const std::exception& problem) {
        *error = failure(path, problem.what());
        QFile::remove(path + QStringLiteral(".part"));
        return false;
    }
}

bool SurfaceSequence::add(const SimulationMeshes& meshes, QString* error) {
    File& file = *file_;
    try {
        file.add(File::Liquid, meshes.liquid);
        for (std::size_t i = 0; i < meshes.deformables.size(); ++i) {
            file.add("deformable" + std::to_string(i + 1), meshes.deformables[i]);
        }
        ++file.frames;
        if (!file.stream) {
            throw std::runtime_error("cannot be written, the drive may be full");
        }
        return true;
    } catch (const std::exception& problem) {
        *error = failure(file.path, problem.what());
        return false;
    }
}

bool SurfaceSequence::finish(QString* error) {
    const QString path = file_->path;
    const QString part = path + QStringLiteral(".part");
    try {
        file_->meshes.clear(); // in this order: each writes its end into the next
        file_->archive.reset();
        file_->stream.close();
        const bool good = static_cast<bool>(file_->stream);
        file_.reset();
        if (!good) {
            throw std::runtime_error("cannot be written, the drive may be full");
        }
        std::filesystem::rename(pathOf(part), pathOf(path));
        return true;
    } catch (const std::exception& problem) {
        *error = failure(path, problem.what());
    }
    file_.reset();
    QFile::remove(part);
    return false;
}
#else
struct SurfaceSequence::File {};
SurfaceSequence::SurfaceSequence() = default;
SurfaceSequence::~SurfaceSequence() = default;
bool SurfaceSequence::begin(const QString&, double, int, QString* error) {
    *error = QObject::tr("This build has no Alembic.");
    return false;
}
bool SurfaceSequence::add(const SimulationMeshes&, QString*) { return false; }
bool SurfaceSequence::finish(QString*) { return false; }
#endif
