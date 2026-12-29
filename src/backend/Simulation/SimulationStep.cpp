#include "SimulationStep.h"

#include "OceanSpectrum.h"

#include "LifeCurves.h"

#include "Fields/SimulationField.h"

#include "backend/Scene3D/Graph/SceneEvaluator.h"
#include "backend/Scene3D/Model/Hash64.h"
#include "backend/Scene3D/Render/SceneFrameData.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr float Degrees = 3.14159265358979F / 180.0F;
constexpr int FieldSamples = 80;
constexpr std::size_t KeptSurfaces = 16;
constexpr int PieceSamples = 32;
constexpr std::size_t KeptPieces = 4096;
constexpr int MostMatterCells = 1024; // along an edge
constexpr int MostVolumeCells = 2048;

float at(const std::vector<float>& values, int index) {
    return static_cast<std::size_t>(index) < values.size() ? values[static_cast<std::size_t>(index)] : 0.0F;
}
Vec3 vectorAt(const std::vector<float>& values, int index) { return {at(values, index), at(values, index + 1), at(values, index + 2)}; }
int choiceAt(const std::vector<float>& values, int index, int count) {
    return std::clamp(static_cast<int>(std::lround(at(values, index))), 0, count - 1);
}

void put(const Mat4& matrix, float* out) { std::memcpy(out, matrix.m.data(), sizeof(float) * 16); }
void put(const Vec3& v, float w, float* out) {
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
    out[3] = w;
}
Vec3 unitOf(const Vec3& v, const Vec3& fallback) { return length(v) > 1e-6F ? normalized(v) : fallback; }

// A frame earlier a row may not have been there: it stands still then.
const SimulationRow* rowOf(const SimulationMoment* moment, std::size_t row, SimulationOp op) {
    return moment && row < moment->rows.size() && moment->rows[row].op == op ? &moment->rows[row] : nullptr;
}

Mat4 placeOf(const SimulationRow& row, int position, int rotation) {
    return row.placement * composeTrs(vectorAt(row.values, position), vectorAt(row.values, rotation), {1.0F, 1.0F, 1.0F}, RotationOrder::XYZ);
}

} // namespace

SimulationGrid gridOf(const SimulationRow& solver, int voxelShare) {
    const std::vector<float>& values = solver.values;
    const Vec3 size{std::max(at(values, SolverValues::Size), 0.01F), std::max(at(values, SolverValues::Size + 1), 0.01F),
                    std::max(at(values, SolverValues::Size + 2), 0.01F)};
    const int edge = SimulationResolutions[choiceAt(values, SolverValues::Resolution, static_cast<int>(std::size(SimulationResolutions)))] / std::max(voxelShare, 1);
    // As far as smoke may leave the size: what it does not reach costs next to nothing.
    const float wider = at(values, SolverValues::Expand) >= 0.5F ? 3.0F : 1.0F;
    SimulationGrid grid;
    grid.voxel = std::max({size.x, size.y, size.z}) / static_cast<float>(edge);
    const float sides[3] = {size.x, size.y, size.z};
    for (int axis = 0; axis < 3; ++axis) { // whole bricks
        const int cells = static_cast<int>(std::ceil(sides[axis] / grid.voxel - 1e-3F));
        const int own = std::clamp((cells + 7) / 8 * 8, 8, edge);
        grid.size[axis] = std::max(std::min(own * static_cast<int>(wider), MostVolumeCells), own);
    }
    const Vec3 whole = Vec3{static_cast<float>(grid.size[0]), static_cast<float>(grid.size[1]), static_cast<float>(grid.size[2])} * grid.voxel;
    const Vec3 centre = vectorAt(values, SolverValues::Centre);
    // The ground stays where the size says, however the grid is rounded. Without one
    // smoke may also sink.
    const bool sinks = wider > 1.0F && at(values, SolverValues::Floor) < 0.5F;
    grid.origin = {centre.x - whole.x * 0.5F, sinks ? centre.y - whole.y * 0.5F : centre.y - size.y * 0.5F, centre.z - whole.z * 0.5F};
    return grid;
}

std::vector<SimulationGrid> volumeGridsOf(const SimulationMoment& moment, int voxelShare) {
    std::vector<SimulationGrid> grids;
    for (const SimulationMoment::Volume& volume : moment.volumes) {
        const SimulationRow& row = moment.rows[static_cast<std::size_t>(volume.solver)];
        if (volume.guide >= 0) {
            SimulationGrid grid = grids[static_cast<std::size_t>(volume.guide)];
            int finer = UpresFactors[choiceAt(row.values, UpresValues::Finer, static_cast<int>(std::size(UpresFactors)))];
            while (finer > 1 && *std::max_element(grid.size, grid.size + 3) * finer > MostVolumeCells) {
                finer /= 2;
            }
            std::transform(grid.size, grid.size + 3, grid.size, [finer](std::int32_t cells) { return cells * finer; });
            grid.voxel /= static_cast<float>(finer);
            grids.push_back(grid);
        } else {
            grids.push_back(row.op == SimulationOp::VolumeSolver ? gridOf(row, voxelShare) : SimulationGrid());
        }
    }
    return grids;
}

std::array<std::int32_t, 3> liquidCellsOf(const std::vector<float>& solver, float voxel) {
    std::array<std::int32_t, 3> cells{};
    for (int axis = 0; axis < 3; ++axis) {
        cells[static_cast<std::size_t>(axis)] = std::max(static_cast<std::int32_t>(std::lround(std::max(at(solver, LiquidSolverValues::Size + axis), 0.01F) / voxel)), 4);
    }
    return cells;
}
SimulationGrid liquidGridOf(const SimulationMoment& moment, int voxelShare) {
    SimulationGrid grid;
    if (moment.liquid.solver < 0) {
        return grid;
    }
    using namespace LiquidSolverValues;
    const std::vector<float>& values = moment.rows[static_cast<std::size_t>(moment.liquid.solver)].values;
    const float sides[3] = {std::max(at(values, Size), 0.01F), std::max(at(values, Size + 1), 0.01F), std::max(at(values, Size + 2), 0.01F)};
    const float longest = std::max({sides[0], sides[1], sides[2]});
    grid.voxel = std::max(at(values, Separation) * std::clamp(at(values, Scale), 1.0F, 4.0F) * static_cast<float>(std::max(voxelShare, 1)),
                          longest / static_cast<float>(MostMatterCells));
    const std::array<std::int32_t, 3> cells = liquidCellsOf(values, grid.voxel);
    for (int axis = 0; axis < 3; ++axis) {
        grid.size[axis] = (cells[static_cast<std::size_t>(axis)] + 7) / 8 * 8;
    }
    const Vec3 centre = vectorAt(values, Centre);
    grid.origin = {centre.x - static_cast<float>(cells[0]) * grid.voxel * 0.5F, centre.y - sides[1] * 0.5F, centre.z - static_cast<float>(cells[2]) * grid.voxel * 0.5F};
    return grid;
}

bool cellsRound(const SimulationStep& step, std::size_t emitter, const SimulationGrid& grid, std::array<std::int32_t, 3>* first, std::array<std::int32_t, 3>* last) {
    const EmitterRecord& source = step.emitters[emitter];
    Vec3 low{-0.5F * source.shape[0], -0.5F * source.shape[1], -0.5F * source.shape[2]};
    Vec3 high = low * -1.0F;
    if (static_cast<LiquidShape>(static_cast<int>(source.shape[3])) == LiquidShape::Geometry) {
        const FieldRecord& field = step.fields[static_cast<std::size_t>(source.source[2])];
        low = {field.origin[0], field.origin[1], field.origin[2]};
        high = low + Vec3{static_cast<float>(field.size[0] - 1), static_cast<float>(field.size[1] - 1), static_cast<float>(field.size[2] - 1)} * field.origin[3];
    }
    Mat4 world;
    std::copy(std::begin(source.world), std::end(source.world), world.m.begin());
    std::array<float, 3> least{1e30F, 1e30F, 1e30F};
    std::array<float, 3> most{-1e30F, -1e30F, -1e30F};
    for (int corner = 0; corner < 8; ++corner) {
        const Vec3 p = (transformPoint(world, {corner & 1 ? high.x : low.x, corner & 2 ? high.y : low.y, corner & 4 ? high.z : low.z}) - grid.origin) * (1.0F / grid.voxel);
        const float place[3] = {p.x, p.y, p.z};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            least[axis] = std::min(least[axis], place[axis]);
            most[axis] = std::max(most[axis], place[axis]);
        }
    }
    bool any = true;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        (*first)[axis] = std::clamp(static_cast<int>(std::floor(least[axis])) - 1, 0, grid.size[axis]);
        (*last)[axis] = std::clamp(static_cast<int>(std::ceil(most[axis])) + 1, 0, grid.size[axis]);
        any = any && (*last)[axis] > (*first)[axis];
    }
    return any;
}

SimulationStepper::Geometry SimulationStepper::geometryOf(const std::shared_ptr<const SceneRecipe>& recipe) {
    Geometry geometry;
    if (!recipe) {
        return geometry;
    }
    const SceneEvaluation evaluation = evaluateRecipe(*recipe, assets_, import_);
    std::vector<ScenePart> parts = scenePartsOf(*evaluation.scene);
    if (parts.empty()) {
        return geometry;
    }
    geometry.world = parts.front().world;
    const Mat4 back = inverted(geometry.world);
    Hasher64 hasher;
    for (ScenePart& part : parts) { // from here on seen from the first one
        if (part.card) {
            geometry.cards.push_back({part.world * scaling({1.0F / part.card->aspect, 1.0F, 1.0F}), part.card->aspect * 0.5F});
        }
        part.world = back * part.world;
        hasher.add(part.mesh->contentHash);
        hasher.add(part.card != nullptr);
        for (const float value : part.world.m) { // the same up to rounding while all moves together
            hasher.add(static_cast<std::int32_t>(std::lround(value * 2048.0F)));
        }
    }
    const std::uint64_t key = hasher.value();
    const auto known = std::find_if(surfaces_.begin(), surfaces_.end(), [key](const SurfaceHandle& s) { return s->key == key; });
    if (known != surfaces_.end()) {
        geometry.surface = *known;
        std::rotate(known, known + 1, surfaces_.end());
        return geometry;
    }
    auto surface = std::make_shared<SimulationSurface>();
    surface->key = key;
    std::vector<SimulationTriangle> solid;
    float area = 0.0F;
    for (const ScenePart& part : parts) {
        const auto corner = [&](std::size_t index) {
            const std::size_t vertex = static_cast<std::size_t>(part.mesh->indices[index]) * 3;
            return transformPoint(part.world, {part.mesh->positions[vertex], part.mesh->positions[vertex + 1], part.mesh->positions[vertex + 2]});
        };
        for (std::size_t i = 0; i + 2 < part.mesh->indices.size(); i += 3) {
            const SimulationTriangle t{corner(i), corner(i + 1), corner(i + 2)};
            const float own = 0.5F * length(cross(t.b - t.a, t.c - t.a));
            if (!(own > 0.0F)) {
                continue;
            }
            area += own;
            surface->triangles.insert(surface->triangles.end(), {t.a.x, t.a.y, t.a.z, area, t.b.x, t.b.y, t.b.z, 0.0F, t.c.x, t.c.y, t.c.z, 0.0F});
            if (!part.card) { // those are flat: a collider of their own
                solid.push_back(t);
            }
        }
    }
    surface->distance = SignedDistance::of(solid, FieldSamples);
    if (surfaces_.size() >= KeptSurfaces) {
        surfaces_.erase(surfaces_.begin());
    }
    surfaces_.push_back(surface);
    geometry.surface = std::move(surface);
    return geometry;
}

namespace {
// A field behind the numbers of those before it; one row of each table.
std::int32_t append(FieldRecord record, const SurfaceHandle& numbers, SimulationStep* step) {
    for (const SurfaceHandle& before : step->surfaces) {
        record.size[3] += static_cast<std::int32_t>(before->distance.values.size());
    }
    step->fields.push_back(record);
    step->surfaces.push_back(numbers);
    return static_cast<std::int32_t>(step->surfaces.size() - 1);
}
} // namespace

std::int32_t SimulationStepper::field(const SurfaceHandle& surface, SimulationStep* step) const {
    if (const auto known = std::find(step->surfaces.begin(), step->surfaces.end(), surface); known != step->surfaces.end()) {
        return static_cast<std::int32_t>(known - step->surfaces.begin());
    }
    FieldRecord record{};
    put(surface->distance.origin, surface->distance.cell, record.origin);
    std::copy(surface->distance.size.begin(), surface->distance.size.end(), record.size);
    return append(record, surface, step);
}

std::int32_t SimulationStepper::fieldOf(const SimulationMoment& moment, std::int32_t row, SimulationStep* step) const {
    const std::optional<SimulationField> field = SimulationField::wiredTo(moment, row);
    return field ? append(field->record, field->numbers, step) : -1;
}

bool SimulationStepper::addForce(const SimulationMoment& moment, std::int32_t row, SimulationStep* step) const {
    ForceRecord made = forceRecordOf(moment.rows[static_cast<std::size_t>(row)]);
    if (made.kind[0] == ForceRecord::Field) {
        made.kind[2] = fieldOf(moment, row, step);
        made.kind[3] = -1;
        if (made.kind[2] < 0) {
            return false;
        }
    }
    step->forces.push_back(made);
    return true;
}

void SimulationStepper::addColliders(const SimulationRow& row, const SimulationRow* before, float aspect, SimulationStep* step) {
    ColliderRecord base{};
    const bool particles = row.op == SimulationOp::Collision;
    int source = 0;
    if (particles) {
        source = choiceAt(row.values, CollisionValues::Source, 3);
        base.surface[0] = at(row.values, CollisionValues::Bounce);
        base.surface[1] = at(row.values, CollisionValues::Friction);
        base.surface[2] = at(row.values, CollisionValues::Radius);
        base.surface[3] = at(row.values, CollisionValues::Thickness);
        base.kind[1] = choiceAt(row.values, CollisionValues::Behaviour, 3);
    } else {
        for (int i = 0; i < VolumeCollisionValues::Count; ++i) {
            base.surface[i] = at(row.values, i);
        }
    }
    base.kind[3] = -1;
    const auto add = [&](ColliderKind kind, const Mat4& world, const Mat4& earlier) {
        ColliderRecord record = base;
        put(world, record.world);
        put(inverted(world), record.inverse);
        put(earlier, record.before);
        record.kind[0] = static_cast<std::int32_t>(kind);
        step->colliders.push_back(record);
        return &step->colliders.back();
    };
    if (source == 1) {
        add(ColliderKind::Floor, Mat4::identity(), Mat4::identity())->shape[0] = at(row.values, CollisionValues::Floor);
        return;
    }
    if (source == 2) {
        if (row.picture < 0) {
            return;
        }
        SceneEvaluation evaluation;
        RenderView view;
        if (row.camera) {
            evaluation = evaluateRecipe(*row.camera, assets_, import_);
            view = renderViewOf(*evaluation.scene, evaluateWorld(*evaluation.scene), CameraOptics());
        } else {
            view = renderViewOf(Scene3D(), {}, CameraOptics());
        }
        constexpr int Height = 1080;
        const int width = std::max(1, static_cast<int>(std::lround(aspect * Height)));
        const FrustumSlope slope = frustumSlope(view.optics, width, Height);
        ColliderRecord* record = add(ColliderKind::Depth, view.cameraWorld, view.cameraWorld);
        put(projectionMatrix(view.optics, width, Height) * viewMatrix(view.cameraWorld), record->inverse);
        record->shape[0] = slope.right;
        record->shape[1] = slope.top;
        return;
    }
    const Geometry now = geometryOf(row.geometry);
    const Geometry then = before ? geometryOf(before->geometry) : Geometry();
    for (std::size_t i = 0; i < now.cards.size(); ++i) {
        const bool known = then.cards.size() == now.cards.size();
        ColliderRecord* record = add(ColliderKind::Card, now.cards[i].world, known ? then.cards[i].world : now.cards[i].world);
        record->shape[0] = now.cards[i].halfWidth;
        record->shape[1] = 0.5F;
    }
    if (now.surface && !now.surface->distance.isEmpty()) {
        // Another shape than a frame ago: how far its surface came says how fast it is.
        const bool bends = then.surface && then.surface != now.surface && !then.surface->distance.isEmpty();
        const std::int32_t shape = field(now.surface, step);
        const std::int32_t earlier = bends ? field(then.surface, step) : -1;
        ColliderRecord* record = add(ColliderKind::Field, now.world, then.surface ? then.world : now.world);
        record->kind[2] = shape;
        record->kind[3] = earlier;
    }
}

// Of an emitter; `system` says how many it makes.
EmitterRecord SimulationStepper::emitter(const SimulationRow& row, const SimulationRow* earlier, float aspect, SimulationStep::System* system,
                                         SimulationStep* step) {
    const std::vector<float>& v = row.values;
    EmitterRecord record{};
    Mat4 world = placeOf(row, EmitterValues::Position, EmitterValues::Rotation);
    Mat4 then = earlier ? placeOf(*earlier, EmitterValues::Position, EmitterValues::Rotation) : world;
    auto shape = static_cast<EmitterShape>(choiceAt(v, EmitterValues::Shape, 6));
    system->rate = std::max(at(v, EmitterValues::Rate), 0.0F);
    record.source[2] = -1;
    if (shape == EmitterShape::Surface || shape == EmitterShape::Inside) {
        const Geometry geometry = geometryOf(row.geometry);
        if (geometry.surface) {
            const Geometry old = earlier ? geometryOf(earlier->geometry) : Geometry();
            record.source[2] = field(geometry.surface, step);
            for (std::int32_t i = 0; i < record.source[2]; ++i) { // behind the triangles of those before it
                record.source[0] += static_cast<std::int32_t>(step->surfaces[static_cast<std::size_t>(i)]->triangles.size() / 12);
            }
            record.source[1] = static_cast<std::int32_t>(geometry.surface->triangles.size() / 12);
            then = then * (old.surface ? old.world : geometry.world);
            world = world * geometry.world;
            if (geometry.surface->distance.isEmpty()) {
                shape = EmitterShape::Surface;
            }
        } else {
            system->rate = 0.0F; // nothing to come from
        }
    }
    system->mask = shape == EmitterShape::Mask ? row.picture : -1;
    if (shape == EmitterShape::Mask && system->mask < 0) {
        system->rate = 0.0F;
    }
    put(world, record.world);
    put(then, record.before);
    put(vectorAt(v, EmitterValues::Size), static_cast<float>(shape), record.shape);
    put(unitOf(vectorAt(v, EmitterValues::Direction), {0.0F, 1.0F, 0.0F}), at(v, EmitterValues::Speed), record.direction);
    record.spread[0] = std::cos(std::clamp(at(v, EmitterValues::Spread), 0.0F, 180.0F) * Degrees);
    record.spread[1] = at(v, EmitterValues::SpeedVariation);
    record.spread[2] = at(v, EmitterValues::AlongNormal);
    record.spread[3] = at(v, EmitterValues::Inherit);
    record.life[0] = std::max(at(v, EmitterValues::Life), 1e-3F);
    record.life[1] = at(v, EmitterValues::LifeVariation);
    record.life[2] = aspect;
    record.source[3] = static_cast<std::int32_t>(std::lround(at(v, EmitterValues::Seed)));
    return record;
}

namespace {

EmitterRecord spawnOf(const SimulationRow& row) {
    const std::vector<float>& v = row.values;
    EmitterRecord record{};
    record.shape[0] = static_cast<float>(choiceAt(v, SpawnValues::Trigger, 4));
    record.shape[1] = std::clamp(std::round(at(v, SpawnValues::Amount)), 0.0F, 4096.0F);
    record.shape[2] = std::max(at(v, SpawnValues::Rate), 0.0F);
    record.shape[3] = std::max(at(v, SpawnValues::Impact), 0.0F);
    record.direction[3] = at(v, SpawnValues::Speed);
    record.spread[0] = std::cos(std::clamp(at(v, SpawnValues::Spread), 0.0F, 180.0F) * Degrees);
    record.spread[1] = at(v, SpawnValues::SpeedVariation);
    record.spread[3] = at(v, SpawnValues::Inherit);
    record.life[0] = std::max(at(v, SpawnValues::Life), 1e-3F);
    record.life[1] = at(v, SpawnValues::LifeVariation);
    record.source[3] = static_cast<std::int32_t>(std::lround(at(v, SpawnValues::Seed)));
    return record;
}
// Shaders/liquid_whitewater.comp: its numbers one after the other from `shape` on.
EmitterRecord whitewaterOf(const SimulationRow& row, float share) {
    EmitterRecord record{};
    for (int i = 0; i < WhitewaterValues::Look; ++i) {
        float* four = i < 4 ? record.shape : i < 8 ? record.direction : i < 12 ? record.spread : record.life;
        four[i % 4] = at(row.values, i);
    }
    record.shape[WhitewaterValues::Amount] *= share;
    record.source[3] = static_cast<std::int32_t>(std::lround(at(row.values, WhitewaterValues::Seed)));
    return record;
}

} // namespace

ForceRecord forceRecordOf(const SimulationRow& row) {
    const std::vector<float>& f = row.values;
    ForceRecord made{};
    if (row.op == SimulationOp::Advect) {
        const float weight = std::clamp(at(f, AdvectValues::Weight), 0.0F, 1.0F);
        made.shape[0] = weight > 0.9999F ? 1.0e4F : -std::log(1.0F - weight) * 24.0F;
        made.direction[3] = std::max(at(f, AdvectValues::Turbulence), 0.0F);
        made.shape[1] = at(f, AdvectValues::Frequency);
        made.shape[2] = 0.5F;
        made.kind[0] = ForceRecord::Flow;
        made.kind[1] = 3;
        return made;
    }
    put(vectorAt(f, ForceValues::Position), at(f, ForceValues::Radius), made.position);
    put(unitOf(vectorAt(f, ForceValues::Direction), {0.0F, 1.0F, 0.0F}), at(f, ForceValues::Strength), made.direction);
    made.shape[0] = at(f, ForceValues::Response);
    made.shape[1] = at(f, ForceValues::Frequency);
    made.shape[2] = at(f, ForceValues::Evolution); // the solver makes it the time of the noise
    const int field = fieldKindOf(row.op);
    const int kind = choiceAt(f, ForceValues::Kind, row.op == SimulationOp::Force ? ForceValues::Air + 1 : field + 1);
    if (row.op == SimulationOp::Force && kind == ForceValues::Air) { // of a ball: half the density of air x its drag x its cross section, by its mass
        constexpr float AirDensity = 1.2F; // kg / m^3
        constexpr float BallDrag = 0.47F;
        made.shape[0] = 0.75F * BallDrag * AirDensity / (std::max(at(f, ForceValues::BodySize), 1e-6F) * std::max(at(f, ForceValues::BodyDensity), 1e-3F));
        made.kind[0] = ForceRecord::Air;
        return made;
    }
    made.kind[0] = kind == field ? ForceRecord::Field
                   : row.op == SimulationOp::Force && kind == static_cast<int>(ForceKind::Neighbours) ? ForceRecord::Crowd
                                                                                                     : std::min(kind, static_cast<int>(ForceKind::Drag));
    if (made.kind[0] == ForceRecord::Crowd) {
        made.position[3] = std::max(made.position[3], 1e-4F); // how far neighbours are
    }
    made.kind[1] = std::clamp(static_cast<int>(std::lround(at(f, ForceValues::Octaves))), 1, 6);
    return made;
}

// Particles from where bodies broke or hit something within this step.
EmitterRecord SimulationStepper::debris(const SimulationRecipe& recipe, const SimulationMoment& moment, const SimulationRow& row, const RigidFrame* bodies,
                                        SimulationStep::System* system, SimulationStep* step) const {
    using namespace RigidDebrisValues;
    const std::vector<float>& v = row.values;
    const auto trigger = static_cast<DebrisTrigger>(choiceAt(v, Trigger, 3));
    const int group = static_cast<int>(std::lround(at(v, Group)));
    auto cracks = std::make_shared<SimulationSurface>();
    float area = 0.0F;
    int events = 0;
    for (const RigidEvent& event : bodies ? bodies->events : std::vector<RigidEvent>()) {
        const bool wanted = trigger == DebrisTrigger::Both || (event.kind == RigidEvent::Break) == (trigger == DebrisTrigger::Breaks);
        const auto object = static_cast<std::size_t>(std::max(event.object, 0));
        const bool ours = group == 0 || (object < moment.rigid.objects.size() &&
                                         std::lround(at(moment.rows[static_cast<std::size_t>(moment.rigid.objects[object].row)].values, RigidObjectValues::Group)) == group);
        if (!wanted || !ours || event.impulse < at(v, Impulse)) {
            continue;
        }
        const float own = std::max(event.area, 1e-8F);
        const Vec3 normal = unitOf(event.normal, {0.0F, 1.0F, 0.0F}) * std::sqrt(own);
        area += own;
        ++events;
        cracks->triangles.insert(cracks->triangles.end(), {event.point.x, event.point.y, event.point.z, area, normal.x, normal.y, normal.z, 0.0F, event.velocity.x, event.velocity.y,
                                                           event.velocity.z, 0.0F});
    }
    EmitterRecord record{};
    put(Mat4::identity(), record.world);
    put(Mat4::identity(), record.before);
    record.shape[3] = static_cast<float>(EmitterRecord::Cracks);
    record.source[2] = -1;
    if (events > 0) {
        Hasher64 hasher(recipe.identity);
        hasher.addArray(cracks->triangles);
        cracks->key = hasher.value();
        for (const SurfaceHandle& surface : step->surfaces) {
            record.source[0] += static_cast<std::int32_t>(surface->triangles.size() / 12);
        }
        record.source[1] = events;
        record.source[2] = field(cracks, step);
        system->rate = std::max(at(v, Amount), 0.0F) * static_cast<float>(events) * static_cast<float>(recipe.framesPerSecond); // all of them in this step
    }
    put({0.0F, 1.0F, 0.0F}, at(v, Speed), record.direction);
    record.spread[0] = std::cos(std::clamp(at(v, Spread), 0.0F, 180.0F) * Degrees);
    record.spread[1] = at(v, SpeedVariation);
    record.spread[2] = 1.0F;
    record.spread[3] = at(v, Inherit);
    record.life[0] = std::max(at(v, Life), 1e-3F);
    record.life[1] = at(v, LifeVariation);
    record.source[3] = static_cast<std::int32_t>(std::lround(at(v, Seed)));
    return record;
}

SurfaceHandle SimulationStepper::surfaceOf(const RigidSolid& solid, std::size_t piece) {
    Hasher64 hasher(solid.key);
    hasher.add(static_cast<std::uint64_t>(piece));
    const std::uint64_t key = hasher.value();
    const auto known = std::find_if(pieces_.begin(), pieces_.end(), [key](const SurfaceHandle& s) { return s->key == key; });
    if (known != pieces_.end()) {
        return *known;
    }
    std::vector<SimulationTriangle> triangles;
    const RigidSolid::Piece& own = solid.pieces[piece];
    for (std::int32_t r = 0; r < own.ranges; ++r) {
        const RigidSolid::Range& range = solid.ranges[static_cast<std::size_t>(own.firstRange + r)];
        const auto corner = [&](std::size_t index) {
            const std::size_t vertex = static_cast<std::size_t>(solid.mesh->indices[index]) * 3;
            return Vec3{solid.mesh->positions[vertex], solid.mesh->positions[vertex + 1], solid.mesh->positions[vertex + 2]};
        };
        for (std::size_t i = range.first; i + 2 < static_cast<std::size_t>(range.first) + range.count; i += 3) {
            triangles.push_back({corner(i), corner(i + 1), corner(i + 2)});
        }
    }
    auto surface = std::make_shared<SimulationSurface>();
    surface->key = key;
    surface->distance = SignedDistance::of(triangles, PieceSamples);
    if (pieces_.size() >= KeptPieces) {
        pieces_.erase(pieces_.begin(), pieces_.begin() + static_cast<std::ptrdiff_t>(KeptPieces / 4));
    }
    pieces_.push_back(surface);
    return surface;
}

// Every piece of every body where it is now; a step back is what its velocity says.
void SimulationStepper::addBodies(const RigidFrame& bodies, double frame, SimulationStep* step) {
    for (std::size_t b = 0; bodies.layout && b < bodies.motions.size(); ++b) {
        const RigidLayout::Body& body = bodies.layout->bodies[b];
        const RigidSolid& solid = *bodies.layout->solids[static_cast<std::size_t>(body.solid)];
        const RigidMotion& motion = bodies.motions[b];
        for (std::int32_t i = 0; i < body.count; ++i) {
            const SurfaceHandle surface = surfaceOf(solid, static_cast<std::size_t>(bodies.layout->pieces[static_cast<std::size_t>(body.first + i)]));
            if (surface->distance.isEmpty()) {
                continue;
            }
            ColliderRecord record{};
            const Mat4 world = motion.place();
            put(world, record.world);
            put(inverted(world), record.inverse);
            put(motion.placeAfter(static_cast<float>(-frame)), record.before);
            put(motion.centre, 0.0F, record.shape);
            record.surface[VolumeCollisionValues::Push] = 1.0F;
            record.kind[0] = static_cast<std::int32_t>(ColliderKind::Field);
            record.kind[1] = static_cast<std::int32_t>(b) + 1;
            record.kind[2] = field(surface, step);
            record.kind[3] = -1;
            step->colliders.push_back(record);
        }
    }
}

void SimulationStepper::addMatter(const SimulationMoment::Matter& from, const SimulationMoment& moment, const SimulationMoment* before, float aspect,
                                  const RigidFrame* bodies, double frame, const std::function<void()>& rim, SimulationStep::Matter* out, SimulationStep* step) {
    using namespace LiquidSourceValues;
    const auto rowAt = [&moment](std::int32_t row) -> const SimulationRow& { return moment.rows[static_cast<std::size_t>(row)]; };
    out->solver = rowAt(from.solver).values;
    out->firstSource = static_cast<std::int32_t>(step->emitters.size());
    for (const std::int32_t source : from.sources) {
        const SimulationRow& row = rowAt(source);
        const SimulationRow* earlier = rowOf(before, static_cast<std::size_t>(source), SimulationOp::LiquidSource);
        const std::vector<float>& v = row.values;
        EmitterRecord record{};
        Mat4 world = placeOf(row, Position, Rotation);
        Mat4 then = earlier ? placeOf(*earlier, Position, Rotation) : world;
        const Vec3 speed = vectorAt(v, Velocity);
        const Vec3 aim = transformVector(composeTrs({}, vectorAt(v, Rotation), {1.0F, 1.0F, 1.0F}, RotationOrder::XYZ), speed);
        const auto shape = static_cast<LiquidShape>(choiceAt(v, Shape, 4));
        const Vec3 size = vectorAt(v, Size);
        double volume = static_cast<double>(size.x) * size.y * size.z;
        double skin = 2.0 * (static_cast<double>(size.x) * size.y + static_cast<double>(size.y) * size.z + static_cast<double>(size.z) * size.x); // of a box: no other has more
        if (shape == LiquidShape::Geometry) {
            const Geometry geometry = geometryOf(row.geometry);
            if (!geometry.surface || geometry.surface->distance.isEmpty()) {
                continue; // it has no inside
            }
            const Geometry old = earlier ? geometryOf(earlier->geometry) : Geometry();
            then = then * (old.surface ? old.world : geometry.world);
            world = world * geometry.world;
            record.source[2] = field(geometry.surface, step);
            const SignedDistance& distance = geometry.surface->distance;
            volume = static_cast<double>(std::count_if(distance.values.begin(), distance.values.end(), [](float d) { return d < 0.0F; })) * std::pow(static_cast<double>(distance.cell), 3.0);
            skin = static_cast<double>(geometry.surface->area());
        }
        const Vec3 x{world.m[0], world.m[1], world.m[2]};
        const Vec3 y{world.m[4], world.m[5], world.m[6]};
        const Vec3 z{world.m[8], world.m[9], world.m[10]};
        volume *= std::abs(static_cast<double>(dot(cross(x, y), z)));
        const double larger = static_cast<double>(std::max({length(x), length(y), length(z)}));
        skin *= larger * larger;
        put(world, record.world);
        put(then, record.before);
        put(size, static_cast<float>(shape), record.shape);
        put(aim, 0.0F, record.direction);
        record.spread[3] = at(v, Inherit);
        const bool once = at(v, Mode) < 0.5F;
        if (!once && at(v, Active) < 0.5F) {
            continue;
        }
        out->room += volume;
        out->pour += once ? 0.0 : volume;
        out->skin += skin;
        out->once.push_back(once);
        step->emitters.push_back(record);
    }
    rim();
    out->firstForce = static_cast<std::int32_t>(step->forces.size());
    for (const std::int32_t force : from.forces) {
        addForce(moment, force, step);
    }
    out->forces = static_cast<std::int32_t>(step->forces.size()) - out->firstForce;
    out->firstCollider = static_cast<std::int32_t>(step->colliders.size());
    for (const std::int32_t collider : from.colliders) {
        addColliders(rowAt(collider), rowOf(before, static_cast<std::size_t>(collider), SimulationOp::LiquidCollision), aspect, step);
    }
    if (from.bodies && bodies) {
        addBodies(*bodies, frame, step);
    }
    out->colliders = static_cast<std::int32_t>(step->colliders.size()) - out->firstCollider;
}

// It fills the domain, then only keeps its sides full.
void SimulationStepper::addSea(const SimulationMoment& moment, SimulationStep* step) {
    SimulationStep::Liquid& out = step->liquid;
    out.ocean = moment.rows[static_cast<std::size_t>(moment.liquid.ocean)].values;
    const Vec3 centre = vectorAt(out.solver, LiquidSolverValues::Centre);
    const Vec3 whole = vectorAt(out.solver, LiquidSolverValues::Size);
    const OceanSpectrum sea = OceanSpectrum::of(out.ocean);
    const double deep = std::clamp(static_cast<double>(at(out.ocean, OceanValues::Centre + 1) - centre.y + 0.5F * whole.y + sea.height), 0.0, static_cast<double>(whole.y));
    for (const bool once : {true, false}) {
        EmitterRecord record{};
        put(composeTrs(centre, {}, {1.0F, 1.0F, 1.0F}, RotationOrder::XYZ), record.world);
        put(composeTrs(centre, {}, {1.0F, 1.0F, 1.0F}, RotationOrder::XYZ), record.before);
        put(whole, static_cast<float>(LiquidShape::Sea), record.shape);
        put({sea.fastest, 0.0F, 0.0F}, once ? 1.0F : 0.0F, record.direction);
        out.once.push_back(once);
        step->emitters.push_back(record);
    }
    const double area = static_cast<double>(whole.x) * whole.z;
    const double rim = 6.0 * static_cast<double>(at(out.solver, LiquidSolverValues::Separation) * at(out.solver, LiquidSolverValues::Scale)) * (static_cast<double>(whole.x) + whole.z);
    out.room += area * deep;
    out.pour += std::min(rim, area) * 0.25 * sea.height; // what a wave brings in a part of a frame, and more
    out.skin += area;
}

namespace {
// Shaders/Simulation/grains.glsl, Numbers.
EmitterRecord grainsOf(const SimulationRow& row) {
    using namespace GranularSolverValues;
    const std::vector<float>& v = row.values;
    const bool snow = choiceAt(v, Material, 2) == static_cast<int>(GrainMaterial::Snow);
    const float density = std::max(at(v, Density), 1.0F);
    const float young = std::max(at(v, Stiffness), 1.0F) / density;
    constexpr float Poisson[2] = {0.3F, 0.2F};
    const float shear = 0.5F * young / (1.0F + Poisson[snow]);
    const float bulk = young * Poisson[snow] / ((1.0F + Poisson[snow]) * (1.0F - 2.0F * Poisson[snow]));
    const float angle = std::clamp(at(v, Friction), 0.0F, 80.0F) * Degrees;
    EmitterRecord record{};
    record.shape[0] = shear;
    record.shape[1] = bulk;
    record.shape[2] = std::sqrt(2.0F / 3.0F) * 2.0F * std::sin(angle) / (3.0F - std::sin(angle));
    record.shape[3] = angle > 0.0F ? std::max(at(v, Cohesion), 0.0F) / density / std::tan(angle) / (3.0F * bulk + 2.0F * shear) : 0.0F;
    record.direction[0] = std::log(1.0F - std::clamp(at(v, Compression), 0.0F, 0.9F));
    record.direction[1] = std::log(1.0F + std::max(at(v, Stretch), 0.0F));
    record.direction[2] = std::max(at(v, Hardening), 0.0F);
    record.direction[3] = snow ? 1.0F : 0.0F;
    record.spread[0] = std::tan(angle);
    return record;
}
} // namespace

void SimulationStepper::addGrains(const SimulationRecipe& recipe, const SimulationMoment& moment, const SimulationMoment* before, float aspect, const RigidFrame* bodies,
                                  SimulationStep* step) {
    using namespace GranularSolverValues;
    SimulationStep::Grains& out = step->grains;
    const std::vector<float>& v = moment.rows[static_cast<std::size_t>(moment.grains.solver)].values;
    out.solver = v;
    // Whole blocks of 8^3 nodes round the domain.
    const Vec3 size = vectorAt(v, Size);
    const Vec3 centre = vectorAt(v, Centre);
    const float sides[3] = {std::max(size.x, 0.01F), std::max(size.y, 0.01F), std::max(size.z, 0.01F)};
    out.grid.voxel = std::max(2.0F * at(v, Separation) * static_cast<float>(std::max(recipe.voxelShare, 1)), std::max({sides[0], sides[1], sides[2]}) / static_cast<float>(MostMatterCells));
    constexpr std::int32_t Rim = 3; // nodes outside of the walls
    float low[3];
    for (int axis = 0; axis < 3; ++axis) {
        const std::int32_t inner = std::max(static_cast<std::int32_t>(std::lround(sides[axis] / out.grid.voxel)), 1);
        out.grid.size[axis] = (inner + 2 * Rim + 7) / 8 * 8;
        out.unused[axis] = out.grid.size[axis] - inner - 2 * Rim;
        low[axis] = (static_cast<float>(inner) * 0.5F + static_cast<float>(Rim)) * out.grid.voxel;
    }
    out.grid.origin = {centre.x - low[0], centre.y - 0.5F * sides[1] - static_cast<float>(Rim) * out.grid.voxel, centre.z - low[2]};
    addMatter(moment.grains, moment, before, aspect, bodies, 1.0 / std::max(recipe.framesPerSecond, 1.0), [] {}, &out, step);
    for (std::int32_t c = out.firstCollider; c < out.firstCollider + out.colliders; ++c) {
        ColliderRecord& collider = step->colliders[static_cast<std::size_t>(c)];
        if (collider.kind[1] > 0) { // a body
            collider.surface[VolumeCollisionValues::Friction] = 0.5F;
            out.bodies = std::max(out.bodies, collider.kind[1]);
        }
    }
    // As many as there is a place for, unless more is poured.
    const auto poured = [&](std::int32_t source) { return at(moment.rows[static_cast<std::size_t>(source)].values, LiquidSourceValues::Mode) >= 0.5F; };
    std::int32_t& capacity = step->systems[static_cast<std::size_t>(out.system)].capacity;
    if (std::none_of(moment.grains.sources.begin(), moment.grains.sources.end(), poured)) {
        const double each = std::pow(static_cast<double>(out.grid.voxel) * 0.5, 3.0);
        capacity = static_cast<std::int32_t>(std::min(static_cast<double>(capacity), out.room / each * 1.1 + 4096.0));
    }
}

// --- cloth, ropes and soft bodies --------------------------------------------------------

namespace {
Mat4 pinned(const std::vector<float>& v) { // what the pin itself does to what it holds
    using namespace DeformablePinValues;
    return translation(vectorAt(v, Move)) * composeTrs({}, vectorAt(v, Turn), {1.0F, 1.0F, 1.0F}, RotationOrder::XYZ, vectorAt(v, Position));
}
void putTurn(const Mat4& m, float* q) { // its rotation as a quaternion
    const float s = std::cbrt(std::max(std::abs(determinant3(m)), 1e-18F));
    const auto r = [&](int row, int column) { return m.at(row, column) / s; };
    const float trace = r(0, 0) + r(1, 1) + r(2, 2);
    if (trace > 0.0F) {
        const float w = 0.5F * std::sqrt(1.0F + trace);
        put({(r(2, 1) - r(1, 2)) / (4.0F * w), (r(0, 2) - r(2, 0)) / (4.0F * w), (r(1, 0) - r(0, 1)) / (4.0F * w)}, w, q);
        return;
    }
    const int a = r(0, 0) > r(1, 1) && r(0, 0) > r(2, 2) ? 0 : r(1, 1) > r(2, 2) ? 1 : 2;
    const int b = (a + 1) % 3;
    const int c = (a + 2) % 3;
    const float large = 0.5F * std::sqrt(std::max(1.0F + r(a, a) - r(b, b) - r(c, c), 1e-12F));
    q[a] = large;
    q[b] = (r(a, b) + r(b, a)) / (4.0F * large);
    q[c] = (r(a, c) + r(c, a)) / (4.0F * large);
    q[3] = (r(c, b) - r(b, c)) / (4.0F * large);
}
BodyRecord bodyOf(const RigidFrame& frame, std::size_t which, float seconds, float push) {
    const RigidLayout::Body& body = frame.layout->bodies[which];
    const RigidMotion& motion = frame.motions[which];
    const RigidYield yield = which < frame.yields.size() ? frame.yields[which] : RigidYield{};
    BodyRecord out{};
    put(motion.centre, yield.mass, out.centre);
    put(motion.velocity * seconds, push, out.travel);
    put(motion.spin * seconds, 0.0F, out.spin);
    putTurn(motion.placeAfter(-seconds), out.turnBefore);
    std::copy_n(motion.rotation, 4, out.turnNow);
    for (int i = 0; i < 3; ++i) std::copy_n(yield.inertia[i], 3, out.inertia[i]);
    out.key[0] = 1 + body.object;
    out.key[1] = frame.layout->pieces[static_cast<std::size_t>(body.first)];
    out.key[2] = body.count;
    return out;
}
// Where the first part of a geometry is.
bool placeOf(const std::shared_ptr<const SceneRecipe>& recipe, SceneAssetCache& assets, const SceneImportOptions& import, Mat4* out) {
    if (!recipe) {
        return false;
    }
    const SceneEvaluation evaluation = evaluateRecipe(*recipe, assets, import);
    const std::vector<ScenePart> parts = scenePartsOf(*evaluation.scene);
    *out = parts.empty() ? Mat4::identity() : parts.front().world;
    return !parts.empty();
}
} // namespace

// Made of the moment it starts at, whichever step is asked for first.
DeformableModelHandle SimulationStepper::modelOf(const SimulationRecipe& recipe, const RigidFrame* bodies) {
    const std::uint64_t key = recipe.stateKey();
    const auto known = std::find_if(models_.begin(), models_.end(), [key](const auto& m) { return m.first == key; });
    if (known != models_.end()) {
        std::rotate(known, known + 1, models_.end());
        return models_.back().second;
    }
    const SimulationMoment first = recipe.timeline->at(recipe.start);
    const auto rowAt = [&first](std::int32_t row) -> const SimulationRow& { return first.rows[static_cast<std::size_t>(row)]; };
    DeformableBuilder builder;
    for (const SimulationMoment::Deformer::Object& object : first.deformer.objects) {
        const SimulationRow& row = rowAt(object.row);
        const DeformableBuilder::Material material(row.values);
        Mat4 rest;
        const bool placed = placeOf(row.geometry, assets_, import_, &rest);
        std::vector<DeformableBuilder::Hold> holds;
        for (const std::int32_t by : object.pins) {
            using namespace DeformablePinValues;
            const std::vector<float>& v = rowAt(by).values;
            DeformableBuilder::Hold hold;
            hold.row = by;
            hold.place = static_cast<DeformablePinPlace>(choiceAt(v, Place, 4));
            const Vec3 size = vectorAt(v, Size);
            hold.back = inverted(translation(vectorAt(v, Position)) * scaling({std::max(size.x, 1e-6F), std::max(size.y, 1e-6F), std::max(size.z, 1e-6F)}));
            hold.clamps = at(v, Clamp) > 0.5F;
            hold.rest = placed ? inverted(rest) : Mat4::identity();
            hold.onBody = choiceAt(v, To, 3) == static_cast<int>(DeformablePinTo::Body);
            holds.push_back(hold);
        }
        const RigidLayout* layout = bodies ? bodies->layout.get() : nullptr;
        if (material.kind == DeformableKind::Rope) {
            const std::optional<SimulationField> strength = SimulationField::wiredTo(first, object.row);
            builder.addRope(material, vectorAt(row.values, DeformableValues::From), vectorAt(row.values, DeformableValues::To), at(row.values, DeformableValues::Length), holds, layout, strength ? &*strength : nullptr);
            continue;
        }
        std::vector<RigidPart> parts;
        if (row.geometry) {
            const SceneEvaluation evaluation = evaluateRecipe(*row.geometry, assets_, import_);
            std::int32_t materials = 0;
            for (const ScenePart& part : scenePartsOf(*evaluation.scene)) { // as SceneEvaluator lines up what they wear
                parts.push_back({part.mesh, part.world, materials, static_cast<std::int32_t>(part.materialCount)});
                materials += static_cast<std::int32_t>(part.materialCount);
            }
        }
        builder.add(material, parts, holds, layout);
    }
    constexpr std::size_t KeptModels = 3;
    if (models_.size() >= KeptModels) {
        models_.erase(models_.begin());
    }
    models_.emplace_back(key, builder.finish());
    return models_.back().second;
}

void SimulationStepper::addDeformer(const SimulationRecipe& recipe, const SimulationMoment& moment, const SimulationMoment* before, const RigidFrame* bodies, SimulationStep* step) {
    using namespace DeformerSolverValues;
    SimulationStep::Deformer& out = step->deformer;
    const auto rowAt = [&moment](std::int32_t row) -> const SimulationRow& { return moment.rows[static_cast<std::size_t>(row)]; };
    out.model = modelOf(recipe, bodies);
    out.solver = rowAt(moment.deformer.solver).values;
    out.winds = moment.deformer.winds;
    out.wind = fieldOf(moment, moment.deformer.solver, step);
    const double frame = 1.0 / std::max(recipe.framesPerSecond, 1.0);
    out.firstCollider = static_cast<std::int32_t>(step->colliders.size());
    for (std::size_t b = 0; bodies && b < bodies->motions.size(); ++b) {
        out.bodies.push_back(bodyOf(*bodies, b, static_cast<float>(frame), std::max(at(out.solver, Push), 0.0F)));
    }
    if (moment.deformer.bodies && bodies) {
        addBodies(*bodies, frame, step);
    }
    for (auto c = static_cast<std::size_t>(out.firstCollider); c < step->colliders.size(); ++c) {
        step->colliders[c].surface[VolumeCollisionValues::Friction] = 1.0F; // x what they have themselves
    }
    if (at(out.solver, Ground) > 0.5F) {
        ColliderRecord ground{};
        put(Mat4::identity(), ground.world);
        put(Mat4::identity(), ground.inverse);
        put(Mat4::identity(), ground.before);
        ground.shape[0] = at(out.solver, Height);
        ground.surface[VolumeCollisionValues::Friction] = std::max(at(out.solver, Friction), 0.0F);
        ground.surface[VolumeCollisionValues::Push] = 1.0F;
        ground.kind[0] = static_cast<std::int32_t>(ColliderKind::Floor);
        ground.kind[3] = -1;
        step->colliders.push_back(ground);
    }
    out.colliders = static_cast<std::int32_t>(step->colliders.size()) - out.firstCollider;

    for (const DeformableModel::Pin& pin : out.model->pins) {
        PinRecord record{};
        put(Mat4::identity(), record.before);
        put(Mat4::identity(), record.now);
        const auto row = static_cast<std::size_t>(pin.row);
        const auto object = static_cast<std::size_t>(pin.object);
        if (row >= moment.rows.size() || moment.rows[row].op != SimulationOp::DeformablePin || object >= moment.deformer.objects.size()) {
            out.pins.push_back(record);
            continue;
        }
        const std::vector<float>& v = moment.rows[row].values;
        const SimulationRow* earlier = rowOf(before, row, SimulationOp::DeformablePin);
        Mat4 now = pinned(v);
        Mat4 then = earlier ? pinned(earlier->values) : now;
        record.kind[0] = PinRecord::Fixed;
        const auto to = static_cast<DeformablePinTo>(choiceAt(v, DeformablePinValues::To, 3));
        const RigidLayout* layout = to == DeformablePinTo::Body && pin.solid >= 0 && bodies ? bodies->layout.get() : nullptr;
        for (std::size_t b = 0; layout && b < layout->bodies.size(); ++b) {
            const RigidLayout::Body& body = layout->bodies[b];
            const auto from = layout->pieces.begin() + body.first;
            if (body.solid == pin.solid && std::find(from, from + body.count, pin.piece) != from + body.count) {
                now = bodies->motions[b].place();
                then = bodies->motions[b].placeAfter(static_cast<float>(-frame));
                record.kind[0] = PinRecord::Body;
                record.kind[1] = static_cast<std::int32_t>(b) + 1;
                record.kind[2] = std::max(pin.points, 1);
            }
        }
        if (to == DeformablePinTo::Geometry) {
            const std::int32_t of = moment.deformer.objects[object].row;
            const SimulationRow* old = rowOf(before, static_cast<std::size_t>(of), SimulationOp::Deformable);
            Mat4 place;
            if (placeOf(rowAt(of).geometry, assets_, import_, &place)) {
                Mat4 last = place;
                if (old) placeOf(old->geometry, assets_, import_, &last);
                now = now * place * pin.rest;
                then = then * last * pin.rest;
            }
        }
        if (at(v, DeformablePinValues::Holds) < 0.5F) {
            record.kind[0] = PinRecord::Off;
        }
        put(now, record.now);
        put(then, record.before);
        putTurn(now, record.turnNow);
        putTurn(then, record.turnBefore);
        out.pins.push_back(record);
    }
}

SimulationStep SimulationStepper::step(const SimulationRecipe& recipe, const SimulationMoment& moment, const SimulationMoment* before, float aspect,
                                       const RigidFrame* bodies) {
    SimulationStep step;
    const auto rowAt = [&moment](std::int32_t row) -> const SimulationRow& { return moment.rows[static_cast<std::size_t>(row)]; };
    const float share = 1.0F / static_cast<float>(std::max(recipe.particleShare, 1));
    std::vector<std::int32_t> crowds; // rows of the forces between particles
    for (const SimulationMoment::System& system : moment.systems) {
        const SimulationRow& row = rowAt(system.emitter);
        SimulationStep::System out;
        const bool spawned = row.op == SimulationOp::Spawn;
        const bool cracks = row.op == SimulationOp::RigidDebris;
        const bool whitewater = row.op == SimulationOp::Whitewater;
        const bool grains = row.op == SimulationOp::Granular;
        if (whitewater) {
            step.liquid.whitewater = static_cast<std::int32_t>(step.systems.size());
        }
        if (grains) {
            step.grains.system = static_cast<std::int32_t>(step.systems.size());
        }
        EmitterRecord record = whitewater ? whitewaterOf(row, share)
                               : grains   ? grainsOf(row)
                               : spawned  ? spawnOf(row)
                               : cracks ? debris(recipe, moment, row, bodies, &out, &step)
                                        : emitter(row, rowOf(before, static_cast<std::size_t>(system.emitter), SimulationOp::Emitter), aspect, &out, &step);
        out.rate *= share;
        out.parent = system.parent;
        if (out.parent >= 0) {
            step.systems[static_cast<std::size_t>(out.parent)].traced = true;
        }
        std::fill(std::begin(record.drag), std::end(record.drag), 1.0F);
        if (system.age >= 0 && !whitewater && !grains) {
            const LifeCurves curves = LifeCurves::parse(rowAt(system.age).text);
            for (int i = 0; i < EmitterRecord::DragSamples; ++i) {
                record.drag[i] = curves.valueAt(LifeCurves::Drag, static_cast<float>(i) / (EmitterRecord::DragSamples - 1));
            }
            record.life[3] = std::max(at(rowAt(system.age).values, AgeValues::Drag), 0.0F);
        }
        const float most = at(row.values, particleMostOf(row.op));
        out.capacity = static_cast<std::int32_t>(std::clamp(std::round(static_cast<double>(most) * (grains ? 1.0F : share)), 1.0, static_cast<double>(MostParticles)));

        out.firstForce = static_cast<std::int32_t>(step.forces.size());
        for (std::size_t f = 0; f < system.forces.size(); ++f) {
            const std::int32_t force = system.forces[f];
            if (!addForce(moment, force, &step)) {
                continue;
            }
            ForceRecord& made = step.forces.back();
            const std::int32_t volume = f < system.flows.size() ? system.flows[f] : -1;
            if (made.kind[0] == ForceRecord::Flow) {
                made.kind[2] = volume;
                out.flows = true;
            } else if (made.kind[0] == ForceRecord::Field) {
                made.kind[3] = volume;
                out.flows = out.flows || volume >= 0;
            }
            if (made.kind[0] == ForceRecord::Crowd) { // systems one force acts on see each other
                const auto known = std::find(crowds.begin(), crowds.end(), force);
                made.kind[2] = static_cast<std::int32_t>(known - crowds.begin());
                if (known == crowds.end()) {
                    crowds.push_back(force);
                }
                out.crowded = true;
            }
        }
        out.forces = static_cast<std::int32_t>(step.forces.size()) - out.firstForce;
        out.firstCollider = static_cast<std::int32_t>(step.colliders.size());
        for (const std::int32_t collider : system.colliders) {
            const auto c = static_cast<std::size_t>(collider);
            const std::size_t had = step.colliders.size();
            addColliders(moment.rows[c], rowOf(before, c, SimulationOp::Collision), aspect, &step);
            for (std::size_t i = had; i < step.colliders.size(); ++i) {
                if (step.colliders[i].kind[0] == static_cast<std::int32_t>(ColliderKind::Depth)) {
                    out.depth = moment.rows[c].picture;
                }
            }
        }
        if (whitewater) { // what the liquid flows round, as walls for particles
            const std::size_t had = step.colliders.size();
            for (const std::int32_t collider : moment.liquid.colliders) {
                addColliders(rowAt(collider), rowOf(before, static_cast<std::size_t>(collider), SimulationOp::LiquidCollision), aspect, &step);
            }
            if (moment.liquid.bodies && bodies) {
                addBodies(*bodies, 1.0 / std::max(recipe.framesPerSecond, 1.0), &step);
            }
            for (std::size_t i = had; i < step.colliders.size(); ++i) {
                constexpr float Wall[4] = {0.1F, 0.2F, 0.002F, 0.05F}; // bounce, friction, radius, thickness
                std::copy(std::begin(Wall), std::end(Wall), step.colliders[i].surface);
                step.colliders[i].kind[1] = 0;
            }
        }
        out.colliders = static_cast<std::int32_t>(step.colliders.size()) - out.firstCollider;
        step.emitters.push_back(record);
        step.systems.push_back(out);
    }

    step.crowds = static_cast<std::int32_t>(crowds.size());
    for (const SimulationMoment::Volume& volume : moment.volumes) {
        if (volume.guide >= 0) { // fed by the same
            SimulationStep::Volume finer = step.volumes[static_cast<std::size_t>(volume.guide)];
            finer.solver = rowAt(volume.solver).values;
            finer.guide = volume.guide;
            finer.injections.clear(); // the coarse one hands them on
            step.volumes.push_back(std::move(finer));
            continue;
        }
        SimulationStep::Volume& out = step.volumes.emplace_back();
        out.firstSource = static_cast<std::int32_t>(step.sources.size());
        out.firstObstacle = static_cast<std::int32_t>(step.colliders.size());
        if (rowAt(volume.solver).op != SimulationOp::VolumeSolver) {
            continue;
        }
        out.solver = rowAt(volume.solver).values;
        for (const std::int32_t source : volume.sources) {
            const auto s = static_cast<std::size_t>(source);
            const SimulationRow& row = moment.rows[s];
            const SimulationRow* earlier = rowOf(before, s, SimulationOp::VolumeSource);
            const std::vector<float>& v = row.values;
            SourceRecord record{};
            if (row.op == SimulationOp::Shockwave) {
                using namespace ShockwaveValues;
                const Mat4 place = translation(vectorAt(v, Position));
                put(place, record.world);
                put(inverted(place), record.inverse);
                put(place, record.before);
                put({at(v, Strength), std::max(at(v, Width), 1.0e-3F), std::max(at(v, Reach), 1.0e-3F)}, SourceRecord::Front, record.shape);
                record.amounts[0] = at(v, Start);
                record.amounts[1] = std::max(at(v, Speed), 1.0e-3F);
                step.sources.push_back(record);
                continue;
            }
            Mat4 world = placeOf(row, SourceValues::Position, SourceValues::Rotation);
            Mat4 then = earlier ? placeOf(*earlier, SourceValues::Position, SourceValues::Rotation) : world;
            const int shape = choiceAt(v, SourceValues::Shape, 4);
            if (shape == 3) {
                record.kind[0] = fieldOf(moment, source, &step);
                if (record.kind[0] < 0) {
                    continue;
                }
            } else if (shape == 2) {
                const Geometry geometry = geometryOf(row.geometry);
                if (!geometry.surface || geometry.surface->distance.isEmpty()) {
                    continue;
                }
                const Geometry old = earlier ? geometryOf(earlier->geometry) : Geometry();
                then = then * (old.surface ? old.world : geometry.world);
                world = world * geometry.world;
                record.kind[0] = field(geometry.surface, &step);
            }
            put(world, record.world);
            put(inverted(world), record.inverse);
            put(then, record.before);
            put(vectorAt(v, SourceValues::Size), shape == 3 ? SourceRecord::Field : static_cast<float>(shape), record.shape);
            record.amounts[0] = at(v, SourceValues::Density);
            record.amounts[1] = at(v, SourceValues::Temperature);
            record.amounts[2] = at(v, SourceValues::Fuel);
            record.amounts[3] = at(v, SourceValues::Softness);
            put(vectorAt(v, SourceValues::Velocity), at(v, SourceValues::Noise), record.velocity);
            const float expansion = at(v, SourceValues::Expansion);
            std::memcpy(&record.kind[1], &expansion, sizeof expansion);
            step.sources.push_back(record);
        }
        out.sources = static_cast<std::int32_t>(step.sources.size()) - out.firstSource;
        out.firstForce = static_cast<std::int32_t>(step.forces.size());
        for (const std::int32_t force : volume.forces) {
            addForce(moment, force, &step);
        }
        out.forces = static_cast<std::int32_t>(step.forces.size()) - out.firstForce;
        for (const SimulationMoment::Injection& injection : volume.injections) {
            const std::vector<float>& v = rowAt(injection.row).values;
            for (const std::int32_t system : injection.systems) {
                using namespace ParticleSourceValues;
                // Fewer of them in a draft: each gives off as much more.
                const float larger = 1.0F / share;
                out.injections.push_back({system, at(v, Radius), {at(v, Density) * larger, at(v, Temperature), at(v, Fuel) * larger, at(v, Velocity)}});
                step.systems[static_cast<std::size_t>(system)].traced = true;
            }
        }
        for (const std::int32_t obstacle : volume.obstacles) {
            addColliders(rowAt(obstacle), rowOf(before, static_cast<std::size_t>(obstacle), SimulationOp::VolumeCollision), aspect, &step);
        }
        if (volume.bodies && bodies) {
            addBodies(*bodies, 1.0 / std::max(recipe.framesPerSecond, 1.0), &step);
        }
        out.obstacles = static_cast<std::int32_t>(step.colliders.size()) - out.firstObstacle;
    }
    if (moment.liquid.solver >= 0) {
        step.liquid.solver = rowAt(moment.liquid.solver).values;
        const auto sea = [&] {
            if (moment.liquid.ocean >= 0) {
                addSea(moment, &step);
            }
        };
        addMatter(moment.liquid, moment, before, aspect, bodies, 1.0 / std::max(recipe.framesPerSecond, 1.0), sea, &step.liquid, &step);
    }
    if (moment.grains.solver >= 0 && step.grains.system >= 0) {
        addGrains(recipe, moment, before, aspect, bodies, &step);
    }
    if (moment.deformer.solver >= 0) {
        addDeformer(recipe, moment, before, bodies, &step);
    }
    return step;
}
