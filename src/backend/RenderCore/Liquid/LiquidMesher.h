#pragma once

#include "LiquidState.h"
#include "OceanWaves.h"

#include "backend/RenderCore/Compute/ComputePrograms.h"
#include "backend/Simulation/SimulationMeshes.h"

#include <cstdint>
#include <vector>

// Makes a closed mesh of the particles of a liquid (Shaders/liquid_surface.comp). It has the
// room the last ones needed: one that needs more is made again. It keeps its buffers while
// it is used.
class LiquidMesher final {
public:
    // What to make: the rows of the moment (LiquidSolverValues, LiquidSurfaceValues,
    // OceanValues). Without a liquid the sea alone, or without a sea the liquid.
    struct Request {
        const LiquidState* liquid = nullptr;
        const std::vector<float>* solver = nullptr;
        const std::vector<float>& surface;
        bool mayCoarsen = false; // SimulationRecipe
        const std::vector<float>* ocean = nullptr;
        double seconds = 0.0; // since the start
    };
    LiquidMesher(SceneGpu& gpu, OceanWaves& sea);
    ~LiquidMesher(); // the device is idle

    bool record(const ComputeRecording& to, const Request& request, QString* error);
    // Once that is done. False: there was too little room, record() it again.
    bool hadRoom();
    // `content`: its name for who keeps meshes; `frameSeconds`: until `next`.
    MovingMesh read(std::uint64_t content, double frameSeconds) const;
    // Buffers unused since `frame`.
    void dropScratch(std::uint64_t frame);

    // Of the marching cubes, by which corners lie inside (x 1, y 2, z 4): how many
    // triangles, then their edges, 4 bits each: axis * 4 + where it begins across. Two
    // cells always agree on the side they share, so the surface is closed.
    static std::vector<std::uint32_t> cubes();

private:
    struct Push;
    enum Program : std::size_t { Mark, Wet, Active, List, Moments, Splat, Field, Smooth, Shore, Border, Count, Scan, Vertices, Triangles, Programs };
    enum Buffer : std::size_t { FieldBuffer, OtherBuffer, MomentBuffer, MeshBuffer, VertexBuffer, IndexBuffer, TableBuffer, Buffers };
    bool ensure(Buffer buffer, VkDeviceSize bytes, bool host, QString* error);
    bool bind(const ComputeRecording& to, const LiquidState& liquid, VkDescriptorSet* set, QString* error);
    Push pushOf(const Request& request) const;
    bool recordLiquid(const ComputeRecording& to, const Request& request, QString* error);
    bool recordSea(const ComputeRecording& to, const Request& request, QString* error);

    SceneGpu& gpu_;
    OceanWaves& sea_;
    ComputePrograms programs_;
    GpuBuffer buffers_[Buffers];
    GpuBuffer counted_; // mapped: what the GPU found
    GpuBuffer host_;    // and what it made
    OceanWaves::Sheet sheet_;              // of the last one: no cells, no sea
    std::vector<std::uint32_t> sheetFaces_; // of it
    GpuBuffer sheetPoints_;                // mapped
    std::uint64_t frame_ = 0;
    int detail_ = 1;
    bool hasLiquid_ = false;     // the last one
    std::uint32_t vertices_ = 0; // of the last one
    std::uint32_t triangles_ = 0;
    std::uint32_t vertexRoom_ = 1U << 16;
    std::uint32_t triangleRoom_ = 1U << 17;
};
