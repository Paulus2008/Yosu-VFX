#pragma once

#include "SimulationMeshes.h"
#include "SimulationFrame.h"
#include "SimulationRecipe.h"

#include <QString>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

// Volumes in OpenVDB files (.vdb), as other programs write and read them:
//
//   density, temperature, flames, fuel   float
//   vel                                  vec3s, m / s; on the lower faces (staggered)
//
// a second volume of the same simulation: density_2 ...
//
// of a liquid:
//
//   surface                              float: the distance to it, a level set
//   vel (surface_vel beside a volume)    vec3s, m / s; near the surface
//
// The volumes are read also under other common names (heat, flame, fire, velocity, vel.x ...), as doubles
// and in the middle of the cells.

// One moment into a file, sparse as it is, half floats: its volumes and `surface`, that of
// its liquid (null: without), with the cells of the liquid. Any thread. An existing file is
// replaced once the new one is whole.
bool writeVolumeFile(const QString& path, const SimulationFrame& frame, const MovingMesh* surface, QString* error);

// The files behind an OpenVDB Import node (VolumeFileValues) as steps of a simulation:
// all on one grid, which holds the volumes of all of them. Of a file with a cell size
// that fits, every cell keeps its number. Not thread-safe.
class VolumeFiles final {
public:
    // `voxelShare`: SimulationRecipe. Empty with an error if nothing can be read.
    SimulationGrid grid(const SimulationRow& row, int voxelShare, QString* error);
    // The volume at `step`: a sequence starts with its first number and holds what is
    // missing. Null with an error.
    std::shared_ptr<const VolumeFrame> frame(const SimulationRow& row, int voxelShare, std::int32_t step, QString* error);
    // Which one that is, without reading it. Never 0.
    std::uint64_t identity(const SimulationRow& row, int voxelShare, std::int32_t step);

private:
    // A scene asks for all its volumes at every step, so what counts is their size: those
    // asked for last stay.
    static constexpr std::uint64_t HeldBytes = std::uint64_t(2) << 30;
    static constexpr std::size_t KeptFrames = 3; // at least, however large
    static constexpr std::size_t KeptSequences = 256;
    struct Sequence {
        std::uint64_t key = 0;
        std::map<std::int32_t, QString> files; // by number
        SimulationGrid grid;
        QString error;
    };
    struct Read {
        std::uint64_t key = 0;
        std::shared_ptr<const VolumeFrame> frame;
    };
    static std::uint64_t identityOf(const Sequence& sequence, const SimulationRow& row, std::int32_t step, const QString** file);
    const Sequence& sequence(const SimulationRow& row, int voxelShare);

    std::vector<Sequence> sequences_; // back = asked for last
    std::vector<Read> frames_;
};
