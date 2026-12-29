#pragma once

#include "App/Export/VideoExportRequest.h"
#include "App/Project/TimelineComposer.h"
#include "backend/Simulation/SimulationMeshes.h"
#include "backend/Simulation/SimulationStore.h"

#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

// Bakes the containers of a project into a SimulationStore. A Simulation Subnet: each step
// at full count and resolution, exactly as the export would simulate it, with the pictures
// the export would read. A VFX Subnet: the pictures and samples it puts out for every
// frame of its clip, rendered by the pipeline of the export. Blocking and free of widgets; SimulationController runs it
// on a thread of its own.
namespace SimulationBaker {

struct Target {
    int clipId = -1;
    int nodeId = 0;
    bool operator==(const Target& o) const { return clipId == o.clipId && nodeId == o.nodeId; }
};

struct State {
    std::uint64_t identity = 0; // of what the graph simulates now; 0: no such container
    std::int32_t last = 0;      // steps 0..last
    std::int64_t first = 0;     // of a VFX container: the frame of the source at step 0
    bool pictures = false;      // it is a VFX container
    bool frozen = false;        // to a bake, whatever the graph says
    bool rebakes = false;       // Auto-Rebake on Change
    SimulationStore::Bake bake; // what it shows: of exactly this simulation, or the frozen one
};
// What `target` simulates now and whether that is baked.
State stateOf(const TimelineClip& clip, int nodeId, const TimelineComposer::Format& format, const SimulationStore& store);

// The containers that reach Media Out in clips that are shown and that are not baked;
// `automatic`: those that ask to be baked before an export.
struct Unbaked {
    std::vector<Target> all;
    std::vector<Target> automatic;
};
Unbaked unbaked(const VideoExportRequest& request, const SimulationStore& store);

// The error, or nothing: baked, or cancelled (then nothing is left of it). `owner`:
// SimulationStore::Bake::owner.
// What changed on the drive meanwhile makes it fail: half of it would be of either.
using Progress = std::function<void(int done, int total)>;
QString bake(const VideoExportRequest& request, const Target& target, const QString& owner, SimulationStore& store,
             const std::atomic<bool>& cancel, const Progress& progress);

// The surface of the liquid of `target` at a step as it is shown, in the order of the steps.
// Null with an error. It has decoders and a renderer of its own, made with the first one.
using Surfaces = std::function<SimulationMeshesHandle(std::int32_t step, QString* error)>;
Surfaces surfacesOf(const VideoExportRequest& request, const Target& target, SimulationStore& store);

// A bake for other programs, by the name of the file. Writes over what is there; cancelled,
// the files of the frames before stay. The error, or nothing.
//   .vdb  its volume and the distance to its liquid, a file a frame: "smoke.vdb" ->
//         smoke.0001.vdb ... (fileOf)
//   .abc  the mesh round its liquid, all in one file
struct Numbering {
    int first = 0; // of step 0
    double framesPerSecond = 25.0;
};
bool isSequence(const QString& path); // a file a frame
QString fileOf(const QString& path, int number);
QString exportBake(const SimulationStore& store, const SimulationStore::Bake& bake, const Surfaces& surfaces, const QString& path, const Numbering& numbering,
                   const std::atomic<bool>& cancel, const Progress& progress);

} // namespace SimulationBaker
