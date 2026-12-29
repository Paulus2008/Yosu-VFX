#include "RigidScene.h"

#include "backend/Scene3D/Graph/SceneEvaluator.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float Degrees = 3.14159265358979F / 180.0F;

float at(const std::vector<float>& values, int index) { return static_cast<std::size_t>(index) < values.size() ? values[static_cast<std::size_t>(index)] : 0.0F; }
Vec3 vectorAt(const std::vector<float>& values, int index) { return {at(values, index), at(values, index + 1), at(values, index + 2)}; }
int wholeAt(const std::vector<float>& values, int index) { return static_cast<int>(std::lround(at(values, index))); }
int choiceAt(const std::vector<float>& values, int index, int count) { return std::clamp(wholeAt(values, index), 0, count - 1); }

const SimulationRow& rowAt(const SimulationMoment& moment, std::int32_t row) { return moment.rows[static_cast<std::size_t>(row)]; }

RigidFracture fractureOf(const std::vector<float>& v) {
    using namespace FractureValues;
    RigidFracture how;
    how.pieces = std::clamp(wholeAt(v, Pieces), 1, 20000);
    how.focused = choiceAt(v, Pattern, 2) == 1;
    how.focus = vectorAt(v, Focus);
    how.spread = std::max(at(v, Spread), 1e-3F);
    how.clusters = std::max(wholeAt(v, Clusters), 0);
    how.splinters = std::clamp(at(v, Splinters), 0.0F, 1.0F);
    how.uvScale = std::max(at(v, UvScale), 0.0F);
    how.seed = static_cast<std::uint32_t>(std::max(wholeAt(v, Seed), 0));
    return how;
}

struct Box {
    Vec3 low;
    Vec3 high;
    Vec3 centre() const { return (low + high) * 0.5F; }
};
Box boxOf(const RigidObjectSetup& object) { return {object.solid->pieces[0].low, object.solid->pieces[0].high}; }
Vec3 gapOf(const Box& a, const Box& b) { // between them, by axis
    const auto one = [](float lowA, float highA, float lowB, float highB) { return std::max({lowB - highA, lowA - highB, 0.0F}); };
    return {one(a.low.x, a.high.x, b.low.x, b.high.x), one(a.low.y, a.high.y, b.low.y, b.high.y), one(a.low.z, a.high.z, b.low.z, b.high.z)};
}
Vec3 betweenOf(const Box& a, const Box& b) { // the middle of where they meet
    const auto one = [](float lowA, float highA, float lowB, float highB) { return 0.5F * (std::max(lowA, lowB) + std::min(highA, highB)); };
    return {one(a.low.x, a.high.x, b.low.x, b.high.x), one(a.low.y, a.high.y, b.low.y, b.high.y), one(a.low.z, a.high.z, b.low.z, b.high.z)};
}

// The joints a constraint makes among `mine` and with `others`.
void addJoints(const std::vector<float>& v, const std::optional<SimulationField>& strength, const std::vector<std::int32_t>& mine, const std::vector<std::int32_t>& others, RigidWorldSetup* setup) {
    using namespace RigidConstraintValues;
    RigidJointSetup joint;
    joint.kind = static_cast<RigidJointKind>(choiceAt(v, Kind, 4));
    joint.axis = vectorAt(v, Axis);
    joint.breakImpulse = std::max(at(v, BreakImpulse), 0.0F);
    joint.breakForce = std::max(at(v, BreakForce), 0.0F);
    joint.frequency = at(v, Frequency);
    joint.damping = at(v, Damping);
    const float unit = joint.kind == RigidJointKind::Hinge ? Degrees : 1.0F;
    joint.low = at(v, Low) * unit;
    joint.high = at(v, High) * unit;
    joint.reach = joint.kind == RigidJointKind::Glue ? std::max(at(v, Radius), 0.0F) : 0.0F;
    const bool placed = choiceAt(v, Where, 2) == 1;
    const Vec3 point = vectorAt(v, Point);
    const auto objectAt = [&](std::int32_t i) -> RigidObjectSetup& { return setup->objects[static_cast<std::size_t>(i)]; };
    const auto add = [&](std::int32_t a, std::int32_t b) {
        const Box boxA = boxOf(objectAt(a));
        joint.a = a;
        joint.b = b;
        if (joint.kind == RigidJointKind::Spring) {
            joint.point = boxA.centre();
            joint.otherPoint = b >= 0 ? boxOf(objectAt(b)).centre() : placed ? point : joint.point;
        } else {
            joint.point = placed ? point : b >= 0 ? betweenOf(boxA, boxOf(objectAt(b))) : boxA.centre();
        }
        RigidJointSetup made = joint;
        if (joint.kind == RigidJointKind::Glue && b < 0) { // piece by piece
            made.strength = strength;
        } else if (strength) {
            FieldPlace place;
            place.position = joint.point;
            const float share = std::max(strength->amountAt(place), 0.0F);
            if (!(share > 0.0F)) {
                return; // loose
            }
            made.breakImpulse *= share;
            made.breakForce *= share;
        }
        setup->joints.push_back(std::move(made));
    };
    switch (choiceAt(v, Connect, 3)) {
    case 0: { // what touches, from left to right
        std::vector<std::int32_t> order = mine;
        std::sort(order.begin(), order.end(), [&](std::int32_t a, std::int32_t b) { return std::make_pair(boxOf(objectAt(a)).low.x, a) < std::make_pair(boxOf(objectAt(b)).low.x, b); });
        for (std::size_t i = 0; i < order.size(); ++i) {
            const Box a = boxOf(objectAt(order[i]));
            const float near = 0.02F * length(a.high - a.low) + 1e-3F;
            for (std::size_t j = i + 1; j < order.size() && boxOf(objectAt(order[j])).low.x <= a.high.x + near; ++j) {
                if (length(gapOf(a, boxOf(objectAt(order[j])))) <= near) {
                    add(order[i], order[j]);
                }
            }
        }
        if (joint.kind == RigidJointKind::Glue) { // and the pieces of each
            for (const std::int32_t i : mine) {
                RigidObjectSetup& object = objectAt(i);
                object.glued = true;
                object.glueImpulse = joint.breakImpulse;
                object.glueForce = joint.breakForce;
                object.glueRadius = std::max(joint.reach, 1e-3F);
                object.strength = strength;
            }
        }
        break;
    }
    case 1: // each to the nearest of the other group
        for (const std::int32_t a : mine) {
            std::int32_t best = -1;
            float least = 0.0F;
            for (const std::int32_t b : others) {
                const float away = b == a ? 0.0F : length(gapOf(boxOf(objectAt(a)), boxOf(objectAt(b)))) * 1.0e3F + length(boxOf(objectAt(a)).centre() - boxOf(objectAt(b)).centre());
                if (b != a && (best < 0 || away < least)) {
                    best = b;
                    least = away;
                }
            }
            if (best >= 0) {
                add(a, best);
            }
        }
        break;
    default:
        for (const std::int32_t a : mine) {
            add(a, -1);
        }
    }
}

} // namespace

RigidScene::Geometry RigidScene::geometryOf(const std::shared_ptr<const SceneRecipe>& recipe) const {
    Geometry geometry;
    if (recipe) {
        const SceneEvaluation evaluation = evaluateRecipe(*recipe, assets_, import_, SceneLetters::Apart);
        std::int32_t materials = 0;
        for (const ScenePart& part : scenePartsOf(*evaluation.scene)) {
            const auto own = static_cast<std::int32_t>(part.materialCount);
            geometry.parts.push_back({part.mesh, part.world, materials, own});
            geometry.bodies.push_back(part.body);
            materials += own;
        }
    }
    return geometry;
}

RigidWorldSetup RigidScene::setup(const SimulationRecipe& recipe, const SimulationMoment& first) {
    RigidWorldSetup setup;
    rows_.clear();
    const SimulationMoment::Rigid& rigid = first.rigid;
    if (rigid.solver < 0) {
        return setup;
    }
    {
        using namespace RigidSolverValues;
        const std::vector<float>& v = rowAt(first, rigid.solver).values;
        setup.ground = at(v, Ground) > 0.5F;
        setup.groundHeight = at(v, Height);
        setup.groundFriction = std::max(at(v, Friction), 0.0F);
        setup.groundBounce = std::clamp(at(v, Bounce), 0.0F, 1.0F);
        setup.substeps = std::clamp(wholeAt(v, Substeps), 1, 32);
        setup.velocityIterations = wholeAt(v, VelocityIterations);
        setup.positionIterations = wholeAt(v, PositionIterations);
        setup.sleeping = at(v, Sleeping) > 0.5F;
        setup.seconds = static_cast<float>(1.0 / std::max(recipe.framesPerSecond, 1.0));
    }
    std::vector<std::vector<std::int32_t>> rowsOf(rigid.objects.size()); // of each object
    for (std::size_t o = 0; o < rigid.objects.size(); ++o) {
        const SimulationRow& row = rowAt(first, rigid.objects[o].row);
        const std::vector<float>& v = row.values;
        using namespace RigidObjectValues;
        RigidObjectSetup object;
        object.object = static_cast<std::int32_t>(o);
        object.kind = static_cast<RigidMotionKind>(choiceAt(v, Kind, 3));
        object.shape = static_cast<RigidShapeKind>(choiceAt(v, Shape, 6));
        object.density = at(v, Density);
        object.mass = choiceAt(v, MassBy, 2) == 1 ? std::max(at(v, Mass), 1e-4F) : 0.0F;
        object.friction = std::max(at(v, Friction), 0.0F);
        object.bounce = std::clamp(at(v, Bounce), 0.0F, 1.0F);
        object.linearDamping = at(v, LinearDamping);
        object.angularDamping = at(v, AngularDamping);
        object.velocity = vectorAt(v, Velocity);
        object.spin = vectorAt(v, Spin) * Degrees;
        object.asleep = choiceAt(v, Start, 2) == 1;
        object.release = std::max(wholeAt(v, Release), 0);
        for (const std::int32_t step : rigid.objects[o].steps) {
            const SimulationRow& by = rowAt(first, step);
            if (by.op == SimulationOp::RigidFracture) {
                object.fractured = true;
                object.fracture = fractureOf(by.values);
                object.onImpact = choiceAt(by.values, FractureValues::When, 2) == 1;
                object.threshold = std::max(at(by.values, FractureValues::Threshold), 0.0F);
                object.chunkImpulse = std::max(at(by.values, FractureValues::ChunkImpulse), 0.0F);
            }
        }
        const auto [parts, bodies] = geometryOf(row.geometry);
        const auto add = [&, &parts = parts](const std::vector<RigidPart>& own, std::size_t part) {
            object.solid = solidOf(own);
            if (object.solid) {
                rowsOf[o].push_back(static_cast<std::int32_t>(setup.objects.size()));
                rows_.push_back({static_cast<std::int32_t>(o), static_cast<std::int32_t>(part), inverted(parts[part].place)});
                setup.objects.push_back(object);
            }
        };
        if (at(v, Packed) > 0.5F) {
            for (std::size_t first = 0, next = 0; first < parts.size(); first = next) { // the meshes of a letter follow each other
                while (next < parts.size() && bodies[next] == bodies[first]) {
                    ++next;
                }
                add({parts.begin() + static_cast<std::ptrdiff_t>(first), parts.begin() + static_cast<std::ptrdiff_t>(next)}, first);
            }
        } else if (!parts.empty()) {
            add(parts, 0);
        }
    }
    // Constraints act on what comes before them in the graph.
    std::vector<std::int32_t> constraints;
    for (const SimulationMoment::Rigid::Object& object : rigid.objects) {
        for (const std::int32_t step : object.steps) {
            if (rowAt(first, step).op == SimulationOp::RigidConstraint && std::find(constraints.begin(), constraints.end(), step) == constraints.end()) {
                constraints.push_back(step);
            }
        }
    }
    for (const std::int32_t constraint : constraints) {
        const std::vector<float>& v = rowAt(first, constraint).values;
        std::vector<std::int32_t> mine;
        std::vector<std::int32_t> others;
        for (std::size_t o = 0; o < rigid.objects.size(); ++o) {
            const std::vector<std::int32_t>& steps = rigid.objects[o].steps;
            if (std::find(steps.begin(), steps.end(), constraint) != steps.end()) {
                mine.insert(mine.end(), rowsOf[o].begin(), rowsOf[o].end());
            }
            if (wholeAt(rowAt(first, rigid.objects[o].row).values, RigidObjectValues::Group) == wholeAt(v, RigidConstraintValues::Other)) {
                others.insert(others.end(), rowsOf[o].begin(), rowsOf[o].end());
            }
        }
        addJoints(v, SimulationField::wiredTo(first, constraint), mine, others, &setup);
    }
    return setup;
}

RigidDrive RigidScene::drive(const SimulationRecipe& recipe, const SimulationMoment& moment, std::int32_t step) {
    RigidDrive drive;
    const SimulationMoment::Rigid& rigid = moment.rigid;
    if (rigid.solver < 0) {
        return drive;
    }
    drive.gravity = vectorAt(rowAt(moment, rigid.solver).values, RigidSolverValues::Gravity);
    std::vector<std::vector<RigidPart>> parts(rigid.objects.size());
    std::vector<std::uint8_t> known(rigid.objects.size(), 0);
    drive.places.resize(rows_.size());
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        const Row& row = rows_[i];
        const auto o = static_cast<std::size_t>(row.object);
        if (o >= rigid.objects.size()) {
            continue;
        }
        const SimulationRow& object = rowAt(moment, rigid.objects[o].row);
        const int kind = choiceAt(object.values, RigidObjectValues::Kind, 3);
        const bool follows = kind == static_cast<int>(RigidMotionKind::Animated) ||
                             (kind == static_cast<int>(RigidMotionKind::Active) && step <= wholeAt(object.values, RigidObjectValues::Release));
        if (!follows) {
            continue;
        }
        if (!known[o]) {
            known[o] = 1;
            parts[o] = geometryOf(object.geometry).parts;
        }
        if (static_cast<std::size_t>(row.part) < parts[o].size()) {
            drive.places[i] = parts[o][static_cast<std::size_t>(row.part)].place * row.back;
        }
    }
    std::vector<std::int32_t> forces; // each once, whatever it acts on
    for (std::size_t o = 0; o < rigid.objects.size(); ++o) {
        for (const std::int32_t by : rigid.objects[o].steps) {
            if (rowAt(moment, by).op != SimulationOp::RigidForce) {
                continue;
            }
            const auto found = std::find(forces.begin(), forces.end(), by);
            const auto index = static_cast<std::size_t>(found - forces.begin());
            if (found == forces.end()) {
                forces.push_back(by);
                RigidDrive::Force force;
                force.record = forceRecordOf(rowAt(moment, by));
                force.field = SimulationField::wiredTo(moment, by);
                force.acts.assign(rows_.size(), 0);
                drive.forces.push_back(std::move(force));
            }
            for (std::size_t i = 0; i < rows_.size(); ++i) {
                drive.forces[index].acts[i] |= rows_[i].object == static_cast<std::int32_t>(o) ? 1 : 0;
            }
        }
    }
    for (std::size_t f = forces.size(); f-- > 0;) {
        const std::vector<float>& v = rowAt(moment, forces[f]).values;
        if (wholeAt(v, ForceValues::Kind) != RigidForceValues::Explosion) {
            continue;
        }
        const int from = std::max(wholeAt(v, RigidForceValues::From), 1);
        const int frames = std::max(wholeAt(v, RigidForceValues::Frames), 1);
        if (step < from || step >= from + frames) {
            drive.forces.erase(drive.forces.begin() + static_cast<std::ptrdiff_t>(f));
            continue;
        }
        ForceRecord& record = drive.forces[f].record;
        record.kind[0] = RigidDrive::Blast;
        record.direction[3] = at(v, ForceValues::Strength) * static_cast<float>(recipe.framesPerSecond) / static_cast<float>(frames); // a speed, over the time it lasts
    }
    return drive;
}
