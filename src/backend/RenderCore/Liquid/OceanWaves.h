#pragma once

#include "backend/RenderCore/Compute/ComputePrograms.h"
#include "backend/Simulation/OceanSpectrum.h"

#include <cstdint>
#include <vector>

// A sea on the GPU at a time: its waves added up by FFTs (Shaders/ocean.comp), for the
// liquid within it, for the mesh round that, and the vertices of its own surface.
class OceanWaves final {
public:
    // The surface to the horizon: a field of cells, or only a frame round one, and rings
    // that become larger with the distance.
    struct Sheet {
        float middle[2] = {};
        float cell = 0.0F;      // metres
        std::int32_t cells[2] = {};
        std::int32_t rings = 0;
        float larger = 1.0F;    // the next ring
        bool frame = false;     // a liquid lies within it:
        float low = 0.0F;       // the lowest point of the lattice of its mesh
        float apart = 1.0F;     // and how far they are apart, metres
        std::uint32_t vertices() const;
        std::vector<std::uint32_t> triangles() const; // seen from above
    };
    static constexpr int VertexFloats = 11; // place, normal, velocity, foam, metres to the next

    explicit OceanWaves(SceneGpu& gpu);
    ~OceanWaves(); // the device is idle

    // `values`: OceanValues, null: there is none; `blend`: metres (SeaBlend).
    bool record(const ComputeRecording& to, const std::vector<float>* values, double seconds, float blend, QString* error);
    // What record() left; `into`: host memory, or the device's.
    bool sheet(const ComputeRecording& to, const Sheet& sheet, const GpuBuffer& into, QString* error);
    // For who needs a sea or none (Shaders/Simulation/ocean.glsl), after record().
    ComputeBinding binding() const { return ComputeBinding::of(sea_); }
    void dropScratch(std::uint64_t frame);

    // Metres at the sides of a liquid that belong to both.
    static float blendOf(const std::vector<float>& ocean, const std::vector<float>& solver, float voxel);
    // Round the liquid of a solver with `cell` metres between the points of its mesh, or alone.
    static Sheet sheetOf(const std::vector<float>& ocean);
    static Sheet sheetRound(const std::vector<float>& ocean, const float (&low)[3], const std::int32_t (&cells)[2], float cell);

private:
    struct Push;
    enum Program : std::size_t { Waves, Turn, Maps, Rougher, Points, Programs };
    bool bind(const ComputeRecording& to, const GpuBuffer& vertices, VkDescriptorSet* set, QString* error);

    SceneGpu& gpu_;
    ComputePrograms programs_;
    std::vector<float> made_; // values the spectrum is of
    OceanSpectrum spectrum_;
    GpuBuffer waves_; // mapped
    GpuBuffer work_;
    GpuBuffer sea_;
    std::uint64_t frame_ = 0;
};
