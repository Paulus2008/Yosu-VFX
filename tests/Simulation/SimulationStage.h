#pragma once

// Known particles and volumes before the 3D renderer: laid down number by number, not
// simulated, so what comes out can be worked out by hand.

#include "Support/TestCheck.h"

#include "backend/Deep/DeepRecipe.h"
#include "backend/RenderCore/Scene3D/HalfFloat.h"
#include "backend/RenderCore/Scene3D/VulkanSceneRenderer.h"
#include "backend/Scene3D/Model/MeshData.h"
#include "backend/Scene3D/Render/SceneFrameData.h"
#include "backend/Simulation/SimulationStore.h"

#include <cmath>
#include <cstring>

namespace simstage {

using namespace fxtest;

inline constexpr int Width = 256;
inline constexpr int Height = 144;

struct Pixel {
    float r = 0, g = 0, b = 0, a = 0;
    QString text() const { return QStringLiteral("(%1, %2, %3, %4)").arg(r).arg(g).arg(b).arg(a); }
};
inline Pixel pixelAt(const QImage& image, int x, int y) {
    const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
    return {row[x * 4], row[x * 4 + 1], row[x * 4 + 2], row[x * 4 + 3]};
}
inline Pixel middleOf(const QImage& image) { return pixelAt(image, image.width() / 2, image.height() / 2); }
inline bool near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; }
inline bool sameBits(const QImage& a, const QImage& b) {
    return a.sizeInBytes() == b.sizeInBytes() && std::memcmp(a.constBits(), b.constBits(), static_cast<std::size_t>(a.sizeInBytes())) == 0;
}

inline SimulationRow rowOf(SimulationOp op, int count) {
    SimulationRow row;
    row.op = op;
    row.values.assign(static_cast<std::size_t>(count), 0.0F);
    row.placement = Mat4::identity();
    return row;
}
inline SimulationRow emitter(ParticleLookKind look, float size, float opacity, Vec3 color) {
    using namespace EmitterValues;
    SimulationRow row = rowOf(SimulationOp::Emitter, Count);
    row.values[Rate] = 240.0F;
    row.values[Most] = 4096.0F;
    row.values[Life] = 100.0F;
    row.values[Speed] = 1.0F;
    row.values[Direction + 1] = 1.0F;
    row.values[Spread] = 40.0F;
    row.values[Look + ParticleLook::Kind] = static_cast<float>(look);
    row.values[Look + ParticleLook::SizeBirth] = row.values[Look + ParticleLook::SizeDeath] = size;
    row.values[Look + ParticleLook::Opacity] = opacity;
    for (const int at : {Look + ParticleLook::ColorBirth, Look + ParticleLook::ColorDeath}) {
        row.values[static_cast<std::size_t>(at)] = color.x;
        row.values[static_cast<std::size_t>(at) + 1] = color.y;
        row.values[static_cast<std::size_t>(at) + 2] = color.z;
    }
    return row;
}
inline SimulationRow solver(int resolution, float size, float thickness) {
    using namespace SolverValues;
    SimulationRow row = rowOf(SimulationOp::VolumeSolver, Count);
    for (int axis = 0; axis < 3; ++axis) {
        row.values[static_cast<std::size_t>(SolverValues::Size + axis)] = size;
    }
    row.values[Resolution] = static_cast<float>(resolution); // of SimulationResolutions
    row.values[Substeps] = 1.0F;
    row.values[Buoyancy] = 4.0F;
    row.values[TurbulenceFrequency] = 1.0F;
    row.values[Iterations] = 40.0F;
    row.values[SolverValues::Look + VolumeLook::Thickness] = thickness;
    return row;
}
inline SimulationRow source(float size, float density, float temperature) {
    SimulationRow row = rowOf(SimulationOp::VolumeSource, SourceValues::Track + 4);
    row.values[SourceValues::Shape] = 1.0F;
    row.values[SourceValues::Position + 1] = -0.5F;
    for (int axis = 0; axis < 3; ++axis) {
        row.values[static_cast<std::size_t>(SourceValues::Size + axis)] = size;
    }
    row.values[SourceValues::Density] = density;
    row.values[SourceValues::Temperature] = temperature;
    return row;
}

class Constant final : public SimulationTimeline {
public:
    explicit Constant(SimulationMoment moment) : moment_(std::move(moment)) {}
    SimulationMoment at(std::int64_t) const override { return moment_; }

private:
    SimulationMoment moment_;
};

inline std::shared_ptr<SimulationRecipe> recipeOf(SimulationMoment moment, std::int32_t step, std::uint64_t identity) {
    auto recipe = std::make_shared<SimulationRecipe>();
    recipe->timeline = std::make_shared<Constant>(moment);
    recipe->now = std::make_shared<const SimulationMoment>(std::move(moment));
    recipe->identity = recipe->bake = identity;
    recipe->last = 100;
    recipe->step = step;
    return recipe;
}

// Simulates, unless a frame is laid down here or in the store.
class Source final : public SimulationSource {
public:
    SimulationStep step(const SimulationRecipe& recipe, std::int32_t step) override {
        const SimulationMoment now = recipe.timeline->at(step);
        return stepper_.step(recipe, now, step == 0 ? nullptr : &now, 1.0F, nullptr);
    }
    SimulationSolver::Grids grids(const SimulationRecipe& recipe) override { return {volumeGridsOf(*recipe.now, recipe.voxelShare), liquidGridOf(*recipe.now, recipe.voxelShare)}; }
    bool bodies(const SimulationRecipe&, const std::vector<ScenePicture>&, bool, RigidFrameHandle*) override { return true; }
    BodyExchange* exchange(const SimulationRecipe&) override { return nullptr; }
    bool meshes(const SimulationRecipe&, const std::vector<ScenePicture>&, bool, SimulationMeshesHandle*) override { return true; }
    std::shared_ptr<const SimulationFrame> baked(const SimulationRecipe& recipe) override {
        QString error;
        return laid ? laid : store && store->find(recipe.identity) ? store->load(recipe.identity, recipe.step, &error) : nullptr;
    }
    std::shared_ptr<const SimulationFrame> laid;
    SimulationStore* store = nullptr;

private:
    SceneAssetCache assets_;
    SimulationStepper stepper_{assets_, {}};
};

// Particles that stand where they are put; age 1 of 100 seconds.
inline std::shared_ptr<SimulationFrame> standing(const std::vector<Vec3>& places) {
    auto frame = std::make_shared<SimulationFrame>();
    frame->step = 1;
    std::vector<ParticleRecord> records;
    records.reserve(places.size());
    for (const Vec3& p : places) {
        records.push_back({p.x, p.y, p.z, 0.0F, 0.0F, 0.0F, 1.0F, 100.0F});
    }
    frame->add(records, static_cast<std::int32_t>(places.size()) + 3);
    return frame;
}
// 2 m of even smoke around the origin.
inline std::shared_ptr<SimulationFrame> evenSmoke() {
    auto frame = std::make_shared<SimulationFrame>();
    frame->step = 1;
    VolumeFrame& volume = frame->volumes.emplace_back();
    std::fill(volume.grid.size, volume.grid.size + 3, 64);
    volume.grid.voxel = 2.0F / 64.0F;
    volume.grid.origin = {-1.0F, -1.0F, -1.0F};
    for (std::int32_t brick = 0; brick < 512; ++brick) {
        volume.bricks.push_back(brick);
    }
    const std::uint16_t cell[4] = {0x3C00, 0, 0, 0}; // half float 1
    for (std::size_t i = 0; i < std::size_t(512) * 512; ++i) {
        volume.scalars.insert(volume.scalars.end(), cell, cell + 4);
    }
    volume.velocity.resize(volume.scalars.size(), 0);
    return frame;
}

inline SurfaceMaterial unlit(float r, float g, float b, float alpha = 1.0F) {
    SurfaceMaterial material;
    material.baseColor[0] = r;
    material.baseColor[1] = g;
    material.baseColor[2] = b;
    material.opacity = alpha;
    material.shading = SurfaceShading::Unlit;
    material.alpha = alpha < 1.0F ? SurfaceAlpha::Blend : SurfaceAlpha::Opaque;
    material.culling = CullingMode::DoubleSided;
    return material;
}
inline Mat4 facing(float z, float size = 4.0F) { // the XZ plane upright
    return translation({0.0F, 0.0F, z}) * axisRotation(0, 90.0F) * scaling({size, size, size});
}

struct Stage {
    std::shared_ptr<VulkanContext> context;
    std::unique_ptr<VulkanSceneRenderer> renderer;
    Source source;
    Render3DOptions options;

    SceneFrameData dataOf(const Scene3D& scene, int width = Width, int height = Height) const {
        SceneFrameData data;
        buildFrameData(scene, evaluateWorld(scene), options, CameraOptics{}, width, height, &data);
        return data;
    }
    QImage shoot(const Scene3D& scene, SceneLayer layer = SceneLayer::Picture) {
        const SceneFrameData data = dataOf(scene);
        SceneRenderJob job{data};
        job.precision = Render3DOptions::Precision::Float;
        job.simulations = &source;
        job.layers = sceneLayerBit(layer);
        QImage image;
        QString error;
        require(renderer->render(job, layer, &image, &error), error);
        check(renderer->simulationError().isEmpty(), renderer->simulationError());
        return image;
    }
    DeepImage deep(const Scene3D& scene) {
        const SceneFrameData data = dataOf(scene);
        SceneRenderJob shot{data};
        shot.simulations = &source;
        DeepRecipe recipe;
        recipe.nodes.emplace_back().op = DeepOp::Scene;
        recipe.finalize();
        SceneDeepJob job{recipe};
        job.sources.resize(1);
        job.sources[0].scene = &shot;
        job.conversions.resize(1);
        job.samples = true;
        SceneDeepResult result;
        QString error;
        require(renderer->composeDeep(job, &result, &error), error);
        return std::move(result.samples);
    }
};

inline SimulationMoment particlesOf(SimulationRow row) {
    SimulationMoment moment;
    moment.rows.push_back(std::move(row));
    moment.systems.push_back({0, {}, {}});
    return moment;
}
inline SimulationMoment volumeOf(int resolution, float size, float thickness) {
    SimulationMoment moment;
    moment.rows.push_back(solver(resolution, size, thickness));
    moment.rows.push_back(source(0.5F, 4.0F, 1.0F));
    moment.volumes.push_back({0, {1}, {}, {}, {}, -1, false, true});
    return moment;
}

} // namespace simstage
