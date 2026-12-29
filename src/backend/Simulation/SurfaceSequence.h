#pragma once

#include "SimulationMeshes.h"

#include <QString>

#include <memory>

// The meshes of a simulation over time as one Alembic file (.abc, Ogawa): "liquid" and
// "deformable1", ..., polygon meshes whose points and faces may change from frame to frame,
// with normals, velocities (m / s; the standard property and as the attribute "v") and that
// of a liquid with "foam", all a value a point. It is written step by step; an existing file
// is replaced once the new one is whole.
class SurfaceSequence final {
public:
    SurfaceSequence();
    ~SurfaceSequence(); // without finish(): nothing is left of it
    SurfaceSequence(const SurfaceSequence&) = delete;
    SurfaceSequence& operator=(const SurfaceSequence&) = delete;

    // The first meshes are those of frame `first`.
    bool begin(const QString& path, double framesPerSecond, int first, QString* error);
    bool add(const SimulationMeshes& meshes, QString* error);
    bool finish(QString* error);

private:
    struct File;
    std::unique_ptr<File> file_;
};
