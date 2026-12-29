#include "RigidWorld.h"

#include "backend/Concurrency/Parallel.h"

#include <Jolt/Jolt.h>

#include <Jolt/Core/FPFlushDenormals.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/EstimateCollisionResponse.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/PlaneShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <mutex>
#include <numeric>
#include <thread>
#include <tuple>

namespace {

constexpr float Unbreakable = std::numeric_limits<float>::infinity();
constexpr float ImpactSpeed = 0.5F; // m / s, slower touches are no events
constexpr std::size_t MostEvents = 16384; // of a step
constexpr JPH::ObjectLayer Resting = 0;
constexpr JPH::ObjectLayer Moving = 1;

JPH::Vec3 joltOf(const Vec3& v) { return {v.x, v.y, v.z}; }
Vec3 vecOf(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }

// What all worlds share: Jolt's types and its worker threads.
class Runtime final {
public:
    static Runtime& instance() {
        static Runtime runtime;
        return runtime;
    }
    JPH::JobSystem& jobs() { return *jobs_; }

private:
    Runtime() {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
        jobs_ = std::make_unique<JPH::JobSystemThreadPool>();
        jobs_->SetThreadInitFunction([](int) { // tiny numbers count the same on every thread
            thread_local const JPH::FPFlushDenormals flush;
            static_cast<void>(flush);
            lowerThreadPriority();
        });
        const int hardware = static_cast<int>(std::max(2U, std::thread::hardware_concurrency()));
        jobs_->Init(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, std::min(hardware - 1, 15));
    }
    ~Runtime() {
        jobs_.reset();
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
    std::unique_ptr<JPH::JobSystemThreadPool> jobs_;
};

struct Pose {
    JPH::Vec3 position = JPH::Vec3::sZero();
    JPH::Quat rotation = JPH::Quat::sIdentity();
};
// Bodies do not scale: only where it is and how it is turned.
Pose poseOf(const Mat4& m) {
    Vec3 x = normalized({m.at(0, 0), m.at(1, 0), m.at(2, 0)});
    Vec3 y{m.at(0, 1), m.at(1, 1), m.at(2, 1)};
    y = normalized(y - x * dot(x, y));
    const Vec3 z = cross(x, y);
    if (!(length(z) > 0.5F)) {
        return {JPH::Vec3(m.at(0, 3), m.at(1, 3), m.at(2, 3)), JPH::Quat::sIdentity()};
    }
    const JPH::Mat44 turn(JPH::Vec4(joltOf(x), 0.0F), JPH::Vec4(joltOf(y), 0.0F), JPH::Vec4(joltOf(z), 0.0F), JPH::Vec4(0.0F, 0.0F, 0.0F, 1.0F));
    return {JPH::Vec3(m.at(0, 3), m.at(1, 3), m.at(2, 3)), turn.GetQuaternion().Normalized()};
}

// --- shapes, in the space of the object at rest ------------------------------

using ShapeHandle = JPH::RefConst<JPH::Shape>;

ShapeHandle boxShape(const Vec3& low, const Vec3& high) {
    const Vec3 size = high - low;
    const float least = std::max(0.005F * length(size), 1e-4F);
    const JPH::Vec3 half(std::max(size.x * 0.5F, least), std::max(size.y * 0.5F, least), std::max(size.z * 0.5F, least));
    const ShapeHandle box = new JPH::BoxShape(half, std::min(0.02F, half.ReduceMin() * 0.1F));
    return JPH::RotatedTranslatedShapeSettings(joltOf((low + high) * 0.5F), JPH::Quat::sIdentity(), box).Create().Get();
}

ShapeHandle hullShape(const RigidSolid& solid, const RigidSolid::Piece& piece) {
    JPH::Array<JPH::Vec3> points;
    points.reserve(static_cast<std::size_t>(piece.points));
    for (std::int32_t i = 0; i < piece.points; ++i) {
        points.push_back(joltOf(solid.points[static_cast<std::size_t>(piece.firstPoint + i)]));
    }
    const Vec3 size = piece.high - piece.low;
    const float thin = std::min({size.x, size.y, size.z});
    JPH::ConvexHullShapeSettings settings(points, std::min(0.02F, thin * 0.05F));
    settings.mHullTolerance = std::min(1e-3F, length(size) * 1e-3F);
    const JPH::Shape::ShapeResult made = settings.Create();
    return made.IsValid() ? ShapeHandle(made.Get()) : boxShape(piece.low, piece.high);
}

ShapeHandle meshShape(const RigidSolid& solid) {
    const MeshData& mesh = *solid.mesh;
    JPH::VertexList vertices;
    vertices.reserve(mesh.vertexCount());
    for (std::size_t i = 0; i < mesh.vertexCount(); ++i) {
        vertices.push_back(JPH::Float3(mesh.positions[i * 3], mesh.positions[i * 3 + 1], mesh.positions[i * 3 + 2]));
    }
    JPH::IndexedTriangleList triangles;
    triangles.reserve(mesh.indices.size() / 3);
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        triangles.push_back(JPH::IndexedTriangle(mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2], 0));
    }
    JPH::MeshShapeSettings settings(std::move(vertices), std::move(triangles));
    const JPH::Shape::ShapeResult made = settings.Create();
    return made.IsValid() ? ShapeHandle(made.Get()) : boxShape(solid.pieces[0].low, solid.pieces[0].high);
}

std::vector<ShapeHandle> hullsOf(const RigidSolid& solid) {
    std::vector<ShapeHandle> hulls(solid.pieces.size());
    parallelFor(static_cast<int>(hulls.size()), [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            hulls[static_cast<std::size_t>(i)] = hullShape(solid, solid.pieces[static_cast<std::size_t>(i)]);
        }
    }, 8);
    return hulls;
}

ShapeHandle compoundOf(const std::vector<ShapeHandle>& hulls, const std::int32_t* pieces, std::int32_t count) {
    JPH::StaticCompoundShapeSettings settings;
    settings.mSubShapes.reserve(static_cast<std::size_t>(count));
    for (std::int32_t i = 0; i < count; ++i) {
        settings.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), hulls[static_cast<std::size_t>(pieces[i])], static_cast<JPH::uint32>(pieces[i]));
    }
    return settings.Create().Get();
}

// A hollow or branched thing as a bundle of convex cells.
ShapeHandle decomposedShape(const RigidSolid& whole) {
    RigidFracture cells;
    cells.pieces = 40;
    const RigidSolidHandle cut = shatter(whole, cells);
    if (!cut || cut->pieces.size() < 2) {
        return hullShape(whole, whole.pieces[0]);
    }
    std::vector<std::int32_t> all(cut->pieces.size());
    std::iota(all.begin(), all.end(), 0);
    return compoundOf(hullsOf(*cut), all.data(), static_cast<std::int32_t>(all.size()));
}

ShapeHandle wholeShape(const RigidObjectSetup& setup) {
    const RigidSolid& solid = *setup.solid;
    const RigidSolid::Piece& piece = solid.pieces[0];
    const bool moves = setup.kind == RigidMotionKind::Active;
    switch (setup.shape) {
    case RigidShapeKind::Box: return boxShape(piece.low, piece.high);
    case RigidShapeKind::Sphere: {
        const ShapeHandle ball = new JPH::SphereShape(std::max(std::max({piece.high.x - piece.low.x, piece.high.y - piece.low.y, piece.high.z - piece.low.z}) * 0.5F, 1e-4F));
        return JPH::RotatedTranslatedShapeSettings(joltOf((piece.low + piece.high) * 0.5F), JPH::Quat::sIdentity(), ball).Create().Get();
    }
    case RigidShapeKind::Decomposed: return decomposedShape(solid);
    case RigidShapeKind::Triangles:
        if (!moves) { // triangles have no inside: nothing that falls can be made of them
            return meshShape(solid);
        }
        return decomposedShape(solid);
    case RigidShapeKind::Automatic:
        if (!moves) {
            return meshShape(solid);
        }
        break;
    case RigidShapeKind::Hull: return hullShape(solid, piece);
    }
    const ShapeHandle hull = hullShape(solid, piece);
    return piece.closed && hull->GetVolume() > piece.volume * 1.2F ? decomposedShape(solid) : hull;
}

// --- contacts ----------------------------------------------------------------

struct Contact {
    std::uint32_t a = 0; // rows of the groups; None: the ground
    std::uint32_t b = 0;
    std::int32_t pieceA = 0;
    std::int32_t pieceB = 0;
    Vec3 point;
    Vec3 normal; // from a to b
    float impulse = 0.0F;
    float speed = 0.0F; // they meet with
};
constexpr std::uint32_t None = std::numeric_limits<std::uint32_t>::max();

std::int32_t pieceAt(const JPH::Shape& shape, JPH::SubShapeID at) {
    if (shape.GetSubType() != JPH::EShapeSubType::StaticCompound) {
        return -1;
    }
    const auto& compound = static_cast<const JPH::StaticCompoundShape&>(shape);
    JPH::SubShapeID rest;
    return static_cast<std::int32_t>(compound.GetCompoundUserData(compound.GetSubShapeIndexFromID(at, rest)));
}

// Called by all workers at once. What it gathers is sorted before anyone reads it.
class Contacts final : public JPH::ContactListener {
public:
    // Pairs that a joint holds do not collide.
    std::vector<std::pair<JPH::BodyID, JPH::BodyID>> jointed;

    JPH::ValidateResult OnContactValidate(const JPH::Body& a, const JPH::Body& b, JPH::RVec3Arg, const JPH::CollideShapeResult&) override {
        const bool held = !jointed.empty() && std::binary_search(jointed.begin(), jointed.end(), std::minmax(a.GetID(), b.GetID()));
        return held ? JPH::ValidateResult::RejectAllContactsForThisBodyPair : JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
    }
    void OnContactAdded(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, JPH::ContactSettings& settings) override { add(a, b, manifold, settings); }
    void OnContactPersisted(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, JPH::ContactSettings& settings) override { add(a, b, manifold, settings); }

    void take(std::vector<Contact>* contacts) {
        contacts->clear();
        for (Lane& lane : lanes_) {
            contacts->insert(contacts->end(), lane.contacts.begin(), lane.contacts.end());
            lane.contacts.clear();
        }
        const auto keyOf = [](const Contact& c) { return std::tie(c.a, c.b, c.pieceA, c.pieceB, c.impulse, c.point.x, c.point.y, c.point.z); };
        std::sort(contacts->begin(), contacts->end(), [&](const Contact& x, const Contact& y) { return keyOf(x) < keyOf(y); });
    }

private:
    struct alignas(64) Lane {
        std::mutex mutex;
        std::vector<Contact> contacts;
    };

    void add(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold& manifold, const JPH::ContactSettings& settings) {
        if (manifold.mRelativeContactPointsOn1.empty()) {
            return;
        }
        JPH::Vec3 middle = JPH::Vec3::sZero();
        for (const JPH::Vec3& p : manifold.mRelativeContactPointsOn1) {
            middle += p;
        }
        const JPH::RVec3 point = manifold.mBaseOffset + middle / static_cast<float>(manifold.mRelativeContactPointsOn1.size());
        const float speed = (a.GetPointVelocity(point) - b.GetPointVelocity(point)).Dot(manifold.mWorldSpaceNormal);
        if (speed < ImpactSpeed) {
            return; // at rest on each other
        }
        JPH::CollisionEstimationResult result;
        JPH::EstimateCollisionResponse(a, b, manifold, result, settings, 1.0F, 5);
        float impulse = 0.0F;
        for (const float part : result.mContactImpulse) {
            impulse += part;
        }
        if (!(impulse > 0.0F)) {
            return;
        }
        Contact contact;
        contact.a = static_cast<std::uint32_t>(a.GetUserData());
        contact.b = static_cast<std::uint32_t>(b.GetUserData());
        contact.pieceA = pieceAt(*a.GetShape(), manifold.mSubShapeID1);
        contact.pieceB = pieceAt(*b.GetShape(), manifold.mSubShapeID2);
        contact.point = vecOf(point);
        contact.normal = vecOf(manifold.mWorldSpaceNormal);
        contact.impulse = impulse;
        contact.speed = speed;
        Lane& lane = lanes_[std::hash<std::thread::id>()(std::this_thread::get_id()) % lanes_.size()];
        const std::lock_guard lock(lane.mutex);
        lane.contacts.push_back(contact);
    }

    std::array<Lane, 32> lanes_;
};

struct Roots { // of trees of things that hang together
    std::vector<std::int32_t> parent;
    explicit Roots(std::size_t count) : parent(count) { std::iota(parent.begin(), parent.end(), 0); }
    std::int32_t of(std::int32_t i) {
        while (parent[static_cast<std::size_t>(i)] != i) {
            i = parent[static_cast<std::size_t>(i)] = parent[static_cast<std::size_t>(parent[static_cast<std::size_t>(i)])];
        }
        return i;
    }
    void join(std::int32_t a, std::int32_t b) {
        a = of(a);
        b = of(b);
        parent[static_cast<std::size_t>(std::max(a, b))] = std::min(a, b);
    }
};

} // namespace

class RigidWorld::Impl final {
public:
    explicit Impl(RigidWorldSetup setup) : setup_(std::move(setup)), runtime_(Runtime::instance()) {
        const JPH::FPFlushDenormals flush;
        layers_.EnableCollision(Resting, Moving);
        layers_.EnableCollision(Moving, Moving);
        broad_.MapObjectToBroadPhaseLayer(Resting, JPH::BroadPhaseLayer(0));
        broad_.MapObjectToBroadPhaseLayer(Moving, JPH::BroadPhaseLayer(1));
        filter_ = std::make_unique<JPH::ObjectVsBroadPhaseLayerFilterTable>(broad_, 2, layers_, 2);

        std::size_t most = 1;
        for (const RigidObjectSetup& object : setup_.objects) {
            // Twice: the bodies of a break exist before the broken one is gone.
            most += object.fractured ? static_cast<std::size_t>(std::max(object.fracture.pieces, 1)) * 2 + 2 : 2;
        }
        const auto bodies = static_cast<JPH::uint>(std::min<std::size_t>(most, 1U << 20U));
        system_.Init(bodies, 0, std::clamp(bodies * 16U, 4096U, 1U << 19U), std::clamp(bodies * 8U, 4096U, 1U << 18U), broad_, *filter_, layers_);
        memory_ = std::make_unique<JPH::TempAllocatorImplWithMallocFallback>(std::clamp(bodies * 4096U, 4U << 20U, 64U << 20U));
        JPH::PhysicsSettings physics;
        physics.mNumVelocitySteps = static_cast<JPH::uint>(std::clamp(setup_.velocityIterations, 2, 64));
        physics.mNumPositionSteps = static_cast<JPH::uint>(std::clamp(setup_.positionIterations, 1, 32));
        physics.mAllowSleeping = setup_.sleeping;
        system_.SetPhysicsSettings(physics);
        system_.SetContactListener(&contacts_);

        if (setup_.ground) {
            JPH::BodyCreationSettings floor(new JPH::PlaneShape(JPH::Plane(JPH::Vec3::sAxisY(), -setup_.groundHeight), nullptr, 1.0e4F), JPH::RVec3::sZero(),
                                            JPH::Quat::sIdentity(), JPH::EMotionType::Static, Resting);
            floor.mFriction = setup_.groundFriction;
            floor.mRestitution = setup_.groundBounce;
            floor.mUserData = None;
            interface().CreateAndAddBody(floor, JPH::EActivation::DontActivate);
        }
        objects_.resize(setup_.objects.size());
        for (std::size_t i = 0; i < objects_.size(); ++i) {
            place(static_cast<std::int32_t>(i));
        }
        for (const RigidJointSetup& joint : setup_.joints) {
            joints_.push_back({joint, pieceNear(joint.a, joint.point), joint.b >= 0 ? pieceNear(joint.b, joint.kind == RigidJointKind::Spring ? joint.otherPoint : joint.point) : -1});
        }
        settle();
        connect();
        system_.OptimizeBroadPhase();
    }
    ~Impl() {
        for (Joint& joint : joints_) {
            release(joint);
        }
        JPH::BodyIDVector all;
        system_.GetBodies(all);
        interface().RemoveBodies(all.data(), static_cast<int>(all.size()));
        interface().DestroyBodies(all.data(), static_cast<int>(all.size()));
    }

    RigidFrame frame() const {
        RigidFrame frame;
        frame.step = step_;
        frame.layout = layout_;
        frame.motions.resize(groups_.size());
        frame.yields.resize(groups_.size());
        parallelFor(static_cast<int>(groups_.size()), [&](int from, int to) {
            for (int i = from; i < to; ++i) {
                const Group& group = groups_[static_cast<std::size_t>(i)];
                const JPH::Body& body = *group.body;
                RigidMotion& motion = frame.motions[static_cast<std::size_t>(i)];
                motion.centre = vecOf(body.GetCenterOfMassPosition());
                if (body.IsStatic()) {
                    continue; // where it lay
                }
                const JPH::Quat turn = body.GetRotation();
                motion.rotation[0] = turn.GetX();
                motion.rotation[1] = turn.GetY();
                motion.rotation[2] = turn.GetZ();
                motion.rotation[3] = turn.GetW();
                motion.position = vecOf(body.GetPosition());
                motion.velocity = vecOf(body.GetLinearVelocity());
                motion.spin = vecOf(body.GetAngularVelocity());
                if (body.IsDynamic()) {
                    RigidYield& yield = frame.yields[static_cast<std::size_t>(i)];
                    yield.mass = body.GetMotionProperties()->GetInverseMass();
                    const JPH::Mat44 inertia = body.GetInverseInertia();
                    for (int row = 0; row < 3; ++row) {
                        for (int column = 0; column < 3; ++column) yield.inertia[row][column] = inertia(static_cast<JPH::uint>(row), static_cast<JPH::uint>(column));
                    }
                }
            }
        }, 1024);
        return frame;
    }

    RigidFrame step(const RigidDrive& drive) {
        const JPH::FPFlushDenormals flush;
        events_.clear();
        const int count = std::clamp(setup_.substeps, 1, 32);
        const float seconds = setup_.seconds / static_cast<float>(count);
        system_.SetGravity(joltOf(drive.gravity));
        ++step_;
        std::vector<Pose> targets(objects_.size());
        for (std::size_t i = 0; i < objects_.size(); ++i) {
            targets[i] = i < drive.places.size() ? poseOf(drive.places[i]) : Pose{};
        }
        letGo();
        for (std::size_t g = 0; g < groups_.size(); ++g) {
            groups_[g].flow = g < drive.flows.size() ? drive.flows[g] : RigidFlow{};
        }
        for (int i = 0; i < count; ++i) {
            follow(targets, static_cast<float>(i + 1) / static_cast<float>(count), seconds);
            push(drive, seconds);
            if (!drive.flows.empty()) {
                carry(drive.gravity, seconds, i == 0);
            }
            before_.resize(groups_.size());
            for (std::size_t g = 0; g < groups_.size(); ++g) {
                const JPH::Body& body = *groups_[g].body;
                before_[g] = body.IsStatic() ? Moves{} : Moves{body.GetLinearVelocity(), body.GetAngularVelocity()};
            }
            nudge(drive.gravity, seconds);
            system_.Update(seconds, 1, memory_.get(), &runtime_.jobs());
            settleNudge(drive.gravity, seconds);
            time_ += seconds;
            contacts_.take(&hits_);
            tear(seconds);
            strike();
            settle();
            connect();
        }
        for (std::size_t i = 0; i < objects_.size(); ++i) {
            objects_[i].pose = targets[i];
        }
        RigidFrame result = frame();
        result.events = std::move(events_);
        return result;
    }

private:
    struct Hold { // between two pieces, or a piece and the world (b < 0)
        std::int32_t a = 0;
        std::int32_t b = -1;
        Vec3 centre;
        Vec3 normal;
        float area = 0.0F;
        float strength = 0.0F; // N s; 0: broken
    };
    struct Object {
        RigidSolidHandle solid;
        std::vector<ShapeHandle> shapes; // of the pieces
        std::vector<Hold> holds; // unbroken, but for those since the last settle()
        std::vector<std::int32_t> home; // of a piece: the first piece of its group
        Pose pose;                      // of the animation at the last step
        float density = 1000.0F;
        bool whole = true;   // not broken into pieces yet
        bool torn = false;   // holds broke since the last settle()
    };
    struct Moves {
        JPH::Vec3 linear = JPH::Vec3::sZero();
        JPH::Vec3 angular = JPH::Vec3::sZero();
    };
    struct Group { // pieces that are one body
        std::int32_t object = 0;
        std::vector<std::int32_t> pieces; // rising
        JPH::Body* body = nullptr;
        bool follows = false; // the animation
        bool dormant = false; // asleep from the start
        bool stale = false;   // its body has the shape from before the crack
        bool holds = false;   // glue in it or to the world that may break
        RigidFlow flow;       // round it in this step
        Moves nudged;         // by nudge(), for one step
    };
    struct Joint {
        RigidJointSetup setup;
        std::int32_t pieceA = 0;
        std::int32_t pieceB = -1;
        JPH::Ref<JPH::TwoBodyConstraint> constraint;
        bool broken = false;
    };
    struct State { // a new body starts with
        Pose pose;
        JPH::Vec3 centre = JPH::Vec3::sZero(); // about which it turns
        Moves moves;
        bool awake = true;
    };

    JPH::BodyInterface& interface() { return system_.GetBodyInterfaceNoLock(); }
    const RigidObjectSetup& setupOf(std::int32_t object) const { return setup_.objects[static_cast<std::size_t>(object)]; }
    Object& objectAt(std::int32_t object) { return objects_[static_cast<std::size_t>(object)]; }
    bool breaks(std::int32_t object) const { return setupOf(object).kind != RigidMotionKind::Static; }

    float substep() const { return setup_.seconds / static_cast<float>(std::clamp(setup_.substeps, 1, 32)); }

    // --- making bodies ---

    float glueOf(const RigidObjectSetup& setup) const { // of a bond of average size; the force counts for a step
        if (!setup.glued) {
            return 0.0F;
        }
        const float byForce = setup.glueForce > 0.0F ? setup.glueForce * substep() : Unbreakable;
        return std::min(setup.glueImpulse > 0.0F ? setup.glueImpulse : Unbreakable, byForce);
    }

    void place(std::int32_t row) {
        const RigidObjectSetup& setup = setupOf(row);
        Object& object = objectAt(row);
        object.solid = setup.solid;
        float volume = 0.0F;
        for (const RigidSolid::Piece& piece : setup.solid->pieces) {
            volume += piece.volume;
        }
        object.density = setup.mass > 0.0F ? setup.mass / std::max(volume, 1e-12F) : std::max(setup.density, 1e-3F);
        if (setup.fractured && !setup.onImpact && breaks(row)) {
            fracture(row, setup.fracture);
        }
        if (object.whole) {
            object.shapes = {wholeShape(setup)};
            anchor(row);
        }
        Group group;
        group.object = row;
        group.pieces.resize(object.solid->pieces.size());
        std::iota(group.pieces.begin(), group.pieces.end(), 0);
        object.home.assign(group.pieces.size(), 0);
        group.follows = setup.kind == RigidMotionKind::Animated || (setup.kind == RigidMotionKind::Active && setup.release > 0);
        group.dormant = setup.asleep;
        State state;
        if (!group.follows && !setup.asleep) {
            state.moves = {joltOf(setup.velocity), joltOf(setup.spin)};
        }
        state.awake = !setup.asleep;
        state.centre = joltOf(setup.solid->pieces[0].centre);
        fresh_.push_back({std::move(group), state});
        object.torn = true;
    }

    // What a field leaves of a bond. Not quite nothing times what never breaks is no number.
    static float shareOf(const std::optional<SimulationField>& strength, const Vec3& at) {
        FieldPlace place;
        place.position = at;
        return strength ? std::max(strength->amountAt(place), 0.0F) : 1.0F;
    }
    // Cuts the object; its pieces stay together as far as something holds them.
    bool fracture(std::int32_t row, const RigidFracture& how) {
        const RigidObjectSetup& setup = setupOf(row);
        Object& object = objectAt(row);
        const RigidSolidHandle cut = shatter(*setup.solid, how);
        if (!cut || cut->pieces.size() < 2) {
            return false;
        }
        object.whole = false;
        object.solid = cut;
        object.shapes = hullsOf(*cut);
        object.holds.clear();
        float area = 0.0F;
        for (const RigidSolid::Bond& bond : cut->bonds) {
            area += bond.area;
        }
        area = std::max(area / static_cast<float>(std::max<std::size_t>(cut->bonds.size(), 1)), 1e-12F);
        const float glue = glueOf(setup);
        const float chunk = setup.chunkImpulse > 0.0F ? setup.chunkImpulse : Unbreakable;
        for (const RigidSolid::Bond& bond : cut->bonds) {
            const std::int32_t a = cut->pieces[static_cast<std::size_t>(bond.a)].cluster;
            const bool together = a >= 0 && a == cut->pieces[static_cast<std::size_t>(bond.b)].cluster;
            const float strength = (together ? chunk : glue) * (bond.area / area) * shareOf(setup.strength, bond.centre);
            if (strength > 0.0F) {
                object.holds.push_back({bond.a, bond.b, bond.centre, bond.normal, bond.area, strength});
            }
        }
        anchor(row);
        return true;
    }

    // Glue to the world holds pieces as glue between pieces does.
    void anchor(std::int32_t row) {
        Object& object = objectAt(row);
        for (const RigidJointSetup& joint : setup_.joints) {
            if (joint.kind != RigidJointKind::Glue || joint.a != row || joint.b >= 0) {
                continue;
            }
            const float byForce = joint.breakForce > 0.0F ? joint.breakForce * substep() : Unbreakable;
            const float strength = std::min(joint.breakImpulse > 0.0F ? joint.breakImpulse : Unbreakable, byForce);
            const std::int32_t nearest = pieceNear(row, joint.point);
            for (std::int32_t i = 0; i < static_cast<std::int32_t>(object.solid->pieces.size()); ++i) {
                const RigidSolid::Piece& piece = object.solid->pieces[static_cast<std::size_t>(i)];
                if (i == nearest || distanceTo(piece, joint.point) < joint.reach) {
                    const float side = std::cbrt(piece.volume);
                    if (const float own = strength * shareOf(joint.strength, piece.centre); own > 0.0F) {
                        object.holds.push_back({i, -1, piece.centre, {0.0F, 1.0F, 0.0F}, side * side, own});
                    }
                }
            }
        }
    }

    static float distanceTo(const RigidSolid::Piece& piece, const Vec3& p) {
        const Vec3 in{std::clamp(p.x, piece.low.x, piece.high.x), std::clamp(p.y, piece.low.y, piece.high.y), std::clamp(p.z, piece.low.z, piece.high.z)};
        return length(in - p);
    }
    std::int32_t pieceNear(std::int32_t row, const Vec3& point) {
        const std::vector<RigidSolid::Piece>& pieces = objectAt(row).solid->pieces;
        std::int32_t best = 0;
        auto least = std::make_pair(Unbreakable, Unbreakable);
        for (std::size_t i = 0; i < pieces.size(); ++i) {
            const auto distance = std::make_pair(distanceTo(pieces[i], point), length(pieces[i].centre - point));
            if (distance < least) {
                least = distance;
                best = static_cast<std::int32_t>(i);
            }
        }
        return best;
    }

    JPH::Body* bodyOf(const Group& group, const State& state, bool anchored) {
        const RigidObjectSetup& setup = setupOf(group.object);
        const Object& object = objectAt(group.object);
        const ShapeHandle shape = group.pieces.size() == 1 ? object.shapes[static_cast<std::size_t>(group.pieces[0])]
                                                           : compoundOf(object.shapes, group.pieces.data(), static_cast<std::int32_t>(group.pieces.size()));
        const bool rests = setup.kind == RigidMotionKind::Static;
        const bool held = group.follows || anchored;
        JPH::BodyCreationSettings body(shape, state.pose.position, state.pose.rotation,
                                       rests ? JPH::EMotionType::Static : held ? JPH::EMotionType::Kinematic : JPH::EMotionType::Dynamic, rests ? Resting : Moving);
        if (!rests) {
            float volume = 0.0F;
            for (const std::int32_t piece : group.pieces) {
                volume += object.solid->pieces[static_cast<std::size_t>(piece)].volume;
            }
            const float mass = std::max(object.density * volume, 1e-5F);
            JPH::MassProperties properties;
            if (shape->MustBeStatic()) {
                properties.mMass = mass;
                properties.mInertia = JPH::Mat44::sScale(mass);
            } else {
                properties = shape->GetMassProperties();
                properties.ScaleToMass(mass);
            }
            body.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
            body.mMassPropertiesOverride = properties;
            body.mMotionQuality = JPH::EMotionQuality::LinearCast;
            body.mMaxAngularVelocity = 100.0F;
        }
        body.mFriction = setup.friction;
        body.mRestitution = setup.bounce;
        body.mLinearDamping = std::max(setup.linearDamping, 0.0F);
        body.mAngularDamping = std::max(setup.angularDamping, 0.0F);
        JPH::Body* made = interface().CreateBody(body);
        if (made && !rests && !anchored) { // a part of something that turns moves with its own place
            made->SetAngularVelocityClamped(state.moves.angular);
            made->SetLinearVelocityClamped(state.moves.linear + state.moves.angular.Cross(made->GetCenterOfMassPosition() - state.centre));
        }
        return made;
    }

    // Everything that no longer hangs together becomes bodies of its own.
    void settle() {
        const bool any = std::any_of(objects_.begin(), objects_.end(), [](const Object& object) { return object.torn; });
        if (!any) {
            return;
        }
        for (Joint& joint : joints_) {
            if (objectAt(joint.setup.a).torn || (joint.setup.b >= 0 && objectAt(joint.setup.b).torn)) {
                release(joint);
            }
        }
        std::vector<Group> kept;
        for (Group& group : groups_) {
            if (!objectAt(group.object).torn) {
                kept.push_back(std::move(group));
                continue;
            }
            State state;
            state.pose = {group.body->GetPosition(), group.body->GetRotation()};
            state.centre = group.body->GetCenterOfMassPosition();
            if (!group.body->IsStatic()) {
                state.moves = {group.body->GetLinearVelocity(), group.body->GetAngularVelocity()};
            }
            fresh_.push_back({std::move(group), state});
        }
        std::vector<JPH::BodyID> asleep;
        std::vector<JPH::BodyID> awake;
        std::vector<JPH::BodyID> gone;
        Roots found(0); // of the object at hand
        std::vector<std::uint8_t> anchored;
        std::int32_t at = -1;
        std::sort(fresh_.begin(), fresh_.end(), [](const auto& a, const auto& b) { return std::tie(a.first.object, a.first.pieces.front()) < std::tie(b.first.object, b.first.pieces.front()); });
        for (auto& [group, state] : fresh_) {
            Object& object = objectAt(group.object);
            if (at != group.object) {
                at = group.object;
                std::vector<Hold>& holds = object.holds;
                holds.erase(std::remove_if(holds.begin(), holds.end(), [](const Hold& hold) { return !(hold.strength > 0.0F); }), holds.end());
                found = Roots(object.solid->pieces.size());
                for (const Hold& hold : holds) {
                    if (hold.b >= 0) {
                        found.join(hold.a, hold.b);
                    }
                }
                anchored.assign(object.solid->pieces.size(), 0);
                for (const Hold& hold : holds) {
                    if (hold.b < 0) {
                        anchored[static_cast<std::size_t>(found.of(hold.a))] = 1;
                    }
                }
                object.home.assign(object.solid->pieces.size(), 0);
            }
            std::vector<std::pair<std::int32_t, std::int32_t>> order; // root, piece
            order.reserve(group.pieces.size());
            for (const std::int32_t piece : group.pieces) {
                order.emplace_back(found.of(piece), piece);
            }
            std::sort(order.begin(), order.end());
            const bool one = order.front().first == order.back().first;
            const bool held = anchored[static_cast<std::size_t>(order.front().first)] != 0;
            if (one && group.body && !group.stale && (group.follows || held == group.body->IsKinematic() || group.body->IsStatic())) {
                for (const std::int32_t piece : group.pieces) {
                    object.home[static_cast<std::size_t>(piece)] = group.pieces.front();
                }
                kept.push_back(std::move(group));
                continue;
            }
            // The largest part goes on with the animation.
            std::size_t largest = 0;
            std::size_t largestCount = 0;
            for (std::size_t i = 0, j = 0; i < order.size(); i = j) {
                for (j = i; j < order.size() && order[j].first == order[i].first; ++j) {
                }
                if (j - i > largestCount) {
                    largest = i;
                    largestCount = j - i;
                }
            }
            for (std::size_t i = 0, j = 0; i < order.size(); i = j) {
                Group part;
                part.object = group.object;
                part.flow = group.flow;
                for (j = i; j < order.size() && order[j].first == order[i].first; ++j) {
                    part.pieces.push_back(order[j].second);
                }
                part.follows = group.follows && i == largest;
                part.dormant = group.dormant && !group.body;
                const bool fixed = anchored[static_cast<std::size_t>(order[i].first)] != 0;
                part.holds = part.pieces.size() > 1 || fixed;
                part.body = bodyOf(part, state, fixed);
                if (!part.body) {
                    continue; // no room left: cannot happen with the limits of the constructor
                }
                for (const std::int32_t piece : part.pieces) {
                    object.home[static_cast<std::size_t>(piece)] = part.pieces.front();
                }
                (part.dormant && !part.follows ? asleep : awake).push_back(part.body->GetID());
                kept.push_back(std::move(part));
            }
            if (group.body) {
                gone.push_back(group.body->GetID());
            }
        }
        fresh_.clear();
        for (Object& object : objects_) {
            object.torn = false;
        }
        if (!gone.empty()) {
            interface().RemoveBodies(gone.data(), static_cast<int>(gone.size()));
            interface().DestroyBodies(gone.data(), static_cast<int>(gone.size()));
        }
        for (auto* list : {&awake, &asleep}) {
            if (!list->empty()) {
                const auto activation = list == &awake ? JPH::EActivation::Activate : JPH::EActivation::DontActivate;
                const JPH::BodyInterface::AddState state = interface().AddBodiesPrepare(list->data(), static_cast<int>(list->size()));
                interface().AddBodiesFinalize(list->data(), static_cast<int>(list->size()), state, activation);
            }
        }
        groups_ = std::move(kept);
        std::sort(groups_.begin(), groups_.end(), [](const Group& a, const Group& b) { return std::tie(a.object, a.pieces.front()) < std::tie(b.object, b.pieces.front()); });
        auto layout = std::make_shared<RigidLayout>();
        for (const Object& object : objects_) {
            layout->solids.push_back(object.solid);
        }
        for (std::size_t g = 0; g < groups_.size(); ++g) {
            const Group& group = groups_[g];
            group.body->SetUserData(g);
            layout->bodies.push_back({setupOf(group.object).object, group.object, static_cast<std::int32_t>(layout->pieces.size()), static_cast<std::int32_t>(group.pieces.size())});
            layout->pieces.insert(layout->pieces.end(), group.pieces.begin(), group.pieces.end());
        }
        layout_ = std::move(layout);
    }

    std::int32_t groupOf(std::int32_t object, std::int32_t piece) {
        const auto key = std::make_pair(object, objectAt(object).home[static_cast<std::size_t>(piece)]);
        const auto found = std::lower_bound(groups_.begin(), groups_.end(), key,
                                            [](const Group& group, const auto& k) { return std::make_pair(group.object, group.pieces.front()) < k; });
        return static_cast<std::int32_t>(found - groups_.begin());
    }

    // --- joints ---

    void release(Joint& joint) {
        if (joint.constraint) {
            system_.RemoveConstraint(joint.constraint);
            joint.constraint = nullptr;
            rewired_ = true;
        }
    }

    void connect() {
        for (Joint& joint : joints_) {
            const RigidJointSetup& setup = joint.setup;
            if (joint.constraint || joint.broken || (setup.kind == RigidJointKind::Glue && setup.b < 0)) {
                continue;
            }
            JPH::Body& a = *groups_[static_cast<std::size_t>(groupOf(setup.a, joint.pieceA))].body;
            JPH::Body& b = setup.b >= 0 ? *groups_[static_cast<std::size_t>(groupOf(setup.b, joint.pieceB))].body : JPH::Body::sFixedToWorld;
            if (&a == &b || (!a.IsDynamic() && !b.IsDynamic() && setupOf(setup.a).kind != RigidMotionKind::Active)) {
                continue;
            }
            joint.constraint = constraintOf(setup, b, a);
            system_.AddConstraint(joint.constraint);
            rewired_ = true;
        }
        if (rewired_) {
            rewired_ = false;
            contacts_.jointed.clear();
            for (const Joint& joint : joints_) {
                if (joint.constraint && joint.setup.b >= 0 && joint.setup.kind != RigidJointKind::Spring) {
                    contacts_.jointed.push_back(std::minmax(joint.constraint->GetBody1()->GetID(), joint.constraint->GetBody2()->GetID()));
                }
            }
            std::sort(contacts_.jointed.begin(), contacts_.jointed.end());
        }
    }

    // From b to a: limits count the way of a.
    static JPH::Ref<JPH::TwoBodyConstraint> constraintOf(const RigidJointSetup& setup, JPH::Body& b, JPH::Body& a) {
        // Points of the shape at rest: they hold however far the bodies have come.
        const JPH::Vec3 inA = joltOf(setup.point) - a.GetShape()->GetCenterOfMass();
        const JPH::Vec3 atB = joltOf(setup.kind == RigidJointKind::Spring ? setup.otherPoint : setup.point);
        const JPH::Vec3 inB = setup.b >= 0 ? atB - b.GetShape()->GetCenterOfMass() : atB;
        const JPH::Vec3 axis = joltOf(setup.axis).NormalizedOr(JPH::Vec3::sAxisY());
        const JPH::Vec3 normal = axis.GetNormalizedPerpendicular();
        const bool limited = setup.low != 0.0F || setup.high != 0.0F;
        const auto space = JPH::EConstraintSpace::LocalToBodyCOM;
        switch (setup.kind) {
        case RigidJointKind::Glue: {
            JPH::FixedConstraintSettings s;
            s.mSpace = space;
            s.mPoint1 = inB;
            s.mPoint2 = inA;
            return s.Create(b, a);
        }
        case RigidJointKind::Hinge: {
            JPH::HingeConstraintSettings s;
            s.mSpace = space;
            s.mPoint1 = inB;
            s.mPoint2 = inA;
            s.mHingeAxis1 = s.mHingeAxis2 = axis;
            s.mNormalAxis1 = s.mNormalAxis2 = normal;
            if (limited) {
                s.mLimitsMin = std::clamp(std::min(setup.low, setup.high), -JPH::JPH_PI, 0.0F);
                s.mLimitsMax = std::clamp(std::max(setup.low, setup.high), 0.0F, JPH::JPH_PI);
            }
            return s.Create(b, a);
        }
        case RigidJointKind::Spring: {
            JPH::DistanceConstraintSettings s;
            s.mSpace = space;
            s.mPoint1 = inB;
            s.mPoint2 = inA;
            s.mMinDistance = s.mMaxDistance = length(setup.point - setup.otherPoint);
            s.mLimitsSpringSettings = JPH::SpringSettings(JPH::ESpringMode::FrequencyAndDamping, std::max(setup.frequency, 0.01F), std::max(setup.damping, 0.0F));
            return s.Create(b, a);
        }
        case RigidJointKind::Slider: break;
        }
        JPH::SliderConstraintSettings s;
        s.mSpace = space;
        s.mPoint1 = inB;
        s.mPoint2 = inA;
        s.mSliderAxis1 = s.mSliderAxis2 = axis;
        s.mNormalAxis1 = s.mNormalAxis2 = normal;
        if (limited) {
            s.mLimitsMin = std::min({setup.low, setup.high, 0.0F});
            s.mLimitsMax = std::max({setup.low, setup.high, 0.0F});
        }
        return s.Create(b, a);
    }

    static float loadOf(const Joint& joint) { // N s of the last substep
        const JPH::Constraint* c = joint.constraint;
        switch (joint.setup.kind) {
        case RigidJointKind::Glue: return static_cast<const JPH::FixedConstraint*>(c)->GetTotalLambdaPosition().Length();
        case RigidJointKind::Hinge: return static_cast<const JPH::HingeConstraint*>(c)->GetTotalLambdaPosition().Length();
        case RigidJointKind::Spring: return std::abs(static_cast<const JPH::DistanceConstraint*>(c)->GetTotalLambdaPosition());
        case RigidJointKind::Slider: break;
        }
        const auto* slider = static_cast<const JPH::SliderConstraint*>(c);
        const JPH::Vector<2> side = slider->GetTotalLambdaPosition();
        const float along = slider->GetTotalLambdaPositionLimits();
        return std::sqrt(side[0] * side[0] + side[1] * side[1] + along * along);
    }

    void tear(float seconds) {
        for (Joint& joint : joints_) {
            if (!joint.constraint || (joint.setup.breakImpulse <= 0.0F && joint.setup.breakForce <= 0.0F)) {
                continue;
            }
            const float load = loadOf(joint);
            if ((joint.setup.breakImpulse > 0.0F && load >= joint.setup.breakImpulse) || (joint.setup.breakForce > 0.0F && load >= joint.setup.breakForce * seconds)) {
                const JPH::Body& a = *joint.constraint->GetBody2();
                const float side = std::cbrt(objectAt(joint.setup.a).solid->pieces[static_cast<std::size_t>(joint.pieceA)].volume);
                report(RigidEvent::Break, vecOf(a.GetWorldTransform() * joltOf(joint.setup.point)), joint.setup.axis, 0.1F * side * side, load, a, joint.setup.a);
                joint.broken = true;
                release(joint);
            }
        }
    }

    // --- forces and motion ---

    void letGo() { // whose animation ends here
        for (Group& group : groups_) {
            const RigidObjectSetup& setup = setupOf(group.object);
            if (!group.follows || setup.kind != RigidMotionKind::Active || step_ <= setup.release) {
                continue;
            }
            group.follows = false;
            if (isAnchored(group)) {
                group.body->SetLinearVelocity(JPH::Vec3::sZero());
                group.body->SetAngularVelocity(JPH::Vec3::sZero());
                continue;
            }
            interface().SetMotionType(group.body->GetID(), JPH::EMotionType::Dynamic, JPH::EActivation::Activate);
            group.body->SetLinearVelocityClamped(group.body->GetLinearVelocity() + joltOf(setup.velocity));
            group.body->SetAngularVelocityClamped(group.body->GetAngularVelocity() + joltOf(setup.spin));
        }
    }
    bool isAnchored(const Group& group) {
        const std::vector<Hold>& holds = objectAt(group.object).holds;
        return std::any_of(holds.begin(), holds.end(), [&](const Hold& hold) {
            return hold.b < 0 && hold.strength > 0.0F && std::binary_search(group.pieces.begin(), group.pieces.end(), hold.a);
        });
    }

    void follow(const std::vector<Pose>& targets, float share, float seconds) {
        for (const Group& group : groups_) {
            if (!group.follows) {
                continue;
            }
            const Pose& from = objectAt(group.object).pose;
            const Pose& to = targets[static_cast<std::size_t>(group.object)];
            interface().MoveKinematic(group.body->GetID(), from.position + (to.position - from.position) * share, from.rotation.SLERP(to.rotation, share).Normalized(), seconds);
        }
    }

    void push(const RigidDrive& drive, float seconds) {
        if (drive.forces.empty()) {
            return;
        }
        const auto actsOn = [](const RigidDrive::Force& force, std::int32_t object) {
            const auto i = static_cast<std::size_t>(object);
            return i >= force.acts.size() || force.acts[i] != 0;
        };
        parallelFor(static_cast<int>(groups_.size()), [&](int from, int to) {
            for (int g = from; g < to; ++g) {
                const Group& group = groups_[static_cast<std::size_t>(g)];
                JPH::Body& body = *group.body;
                if (!body.IsDynamic()) {
                    continue;
                }
                const Vec3 centre = vecOf(body.GetCenterOfMassPosition());
                const Vec3 velocity = vecOf(body.GetLinearVelocity());
                FieldPlace place;
                place.position = centre;
                place.velocity = velocity;
                place.seconds = time_;
                RigidPush push;
                Vec3 blow;
                for (const RigidDrive::Force& force : drive.forces) {
                    if (!actsOn(force, group.object)) {
                        continue;
                    }
                    if (force.record.kind[0] == RigidDrive::Blast) {
                        blow = blow + blastAt(force.record, centre) * seconds;
                    } else {
                        addForce(force.record, force.field, place, &push);
                    }
                }
                const Vec3 change = pushed(velocity, push, seconds) - velocity + blow;
                // What sleeps wakes in a gale, not in a breeze.
                if (body.IsActive() || length(blow) > 0.05F || (!group.dormant && length(change) > seconds)) {
                    body.SetLinearVelocityClamped(body.GetLinearVelocity() + joltOf(change));
                    if (length(blow) > 0.0F) {
                        body.SetAngularVelocityClamped(body.GetAngularVelocity() + joltOf(tumbleOf(group, blow)));
                    }
                }
            }
        }, 128);
        for (const Group& group : groups_) { // what sleeps has no velocity but the one from here
            if (group.body->IsDynamic() && !group.body->IsActive() && group.body->GetLinearVelocity().LengthSq() > 0.0F) {
                interface().ActivateBody(group.body->GetID());
            }
        }
        blast(drive, seconds, actsOn);
    }

    // --- what flows round them ---

    static constexpr float LiquidDrag = 0.5F; // Jolt: linear, and of what turns
    static constexpr float LiquidSpin = 0.05F;
    // Drag of the air: half its density times what a blunt body holds against it.
    static constexpr float AirDrag = 0.5F * 1.2F * 1.1F;
    // What a body shows the wind on average, whichever way it lies.
    static float areaOf(const JPH::Shape& shape) {
        const JPH::Vec3 size = JPH::Vec3::sMax(shape.GetLocalBounds().GetSize(), JPH::Vec3::sReplicate(1.0e-4F));
        const float box = size.GetX() * size.GetY() * size.GetZ();
        const float full = std::clamp(shape.GetVolume() / box, 0.0F, 1.0F); // of the box
        return 0.5F * (size.GetX() * size.GetY() + size.GetY() * size.GetZ() + size.GetZ() * size.GetX()) * std::cbrt(full * full);
    }
    void carry(const Vec3& gravity, float seconds, bool first) {
        std::vector<std::uint8_t> wakes(groups_.size(), 0);
        parallelFor(static_cast<int>(groups_.size()), [&](int from, int to) {
            for (int g = from; g < to; ++g) {
                Group& group = groups_[static_cast<std::size_t>(g)];
                JPH::Body& body = *group.body;
                const RigidFlow& flow = group.flow;
                if (!body.IsDynamic() || (flow.push <= 0.0F && flow.density <= 0.0F && flow.touched <= 0.0F && flow.held <= 0.0F)) {
                    continue;
                }
                const float inverseMass = body.GetMotionProperties()->GetInverseMass();
                const bool awake = body.IsActive();
                bool moved = false;
                if (flow.push > 0.0F) {
                    const JPH::Vec3 wind = joltOf(flow.air) - body.GetLinearVelocity();
                    // Taken to its end implicitly: the wind never makes it faster than itself.
                    const float rate = flow.push * AirDrag * areaOf(*body.GetShape()) * wind.Length() * inverseMass;
                    const float share = rate * seconds / (1.0F + rate * seconds);
                    const JPH::Vec3 change = wind * share;
                    if (awake || change.Length() > (group.dormant ? 0.05F : seconds)) {
                        body.SetLinearVelocityClamped(body.GetLinearVelocity() + change);
                        body.SetAngularVelocityClamped(body.GetAngularVelocity() + (joltOf(flow.turn) - body.GetAngularVelocity()) * share);
                        moved = true;
                    }
                }
                if (flow.density > 0.0F) {
                    // Pressure grows downwards from the surface, so a slope pushes sideways.
                    const JPH::Vec3 centre = body.GetCenterOfMassPosition();
                    const JPH::Vec3 up(-flow.slope[0], 1.0F, -flow.slope[1]);
                    const JPH::Vec3 surface(centre.GetX(), flow.level, centre.GetZ());
                    const float lift = flow.density * body.GetShape()->GetVolume() * inverseMass;
                    moved = body.ApplyBuoyancyImpulse(surface, up.Normalized(), lift, LiquidDrag, LiquidSpin, joltOf(flow.liquid), up * gravity.y, seconds) || moved;
                }
                if (flow.touched > 0.0F) {
                    moved = bear(body, flow, gravity, seconds) || moved;
                }
                if (flow.held > 0.0F) {
                    moved = tug(body, flow, gravity, seconds, first) || moved;
                }
                wakes[static_cast<std::size_t>(g)] = moved && !awake ? 1 : 0;
            }
        }, 64);
        for (std::size_t g = 0; g < groups_.size(); ++g) {
            if (wakes[g] != 0) {
                interface().ActivateBody(groups_[g].body->GetID());
            }
        }
        for (std::int32_t row = 0; row < static_cast<std::int32_t>(objects_.size()); ++row) {
            pressApart(row, seconds);
        }
        settle();
        connect();
    }
    // What touches a body bears it and takes it along, but does not throw it: the force holds for
    // a whole step, and works only until the body goes along with it as fast as that does itself.
    // True: it has to wake.
    static bool bear(JPH::Body& body, const RigidFlow& flow, const Vec3& gravity, float seconds) {
        const JPH::MotionProperties& motion = *body.GetMotionProperties();
        const JPH::Vec3 press = joltOf(flow.press);
        const JPH::Vec3 drift = joltOf(flow.drift);
        const float strong = press.Length() * motion.GetInverseMass(); // m / s^2
        if (!body.IsActive()) { // it lies: until they carry it off or give way under it
            const JPH::Vec3 weight = joltOf(gravity);
            return drift.Length() > 0.1F || (press * motion.GetInverseMass() + weight).Length() > 0.25F * weight.Length();
        }
        if (strong <= 0.0F) {
            return false;
        }
        const JPH::Vec3 way = press / press.Length();
        constexpr float Rub = 0.5F;
        // Of how fast it will be: the weight of these seconds is yet to come.
        const JPH::Vec3 weight = joltOf(gravity) * seconds;
        JPH::Vec3 velocity = body.GetLinearVelocity() + weight;
        const float along = velocity.Dot(way);
        const float after = along + std::clamp(drift.Dot(way) - along, 0.0F, strong * seconds);
        velocity += way * (after - along);
        // Across it friction lets it go with them.
        JPH::Vec3 across = velocity - drift;
        across -= way * across.Dot(way);
        velocity -= across * std::min(Rub * strong * seconds / std::max(across.Length(), 1.0e-6F), 1.0F) + weight;
        body.SetLinearVelocityClamped(velocity);
        constexpr float Slow = 0.2F; // m / s: about what the grains round it take of a turn before it has gone so far
        const JPH::Vec3 turn = body.GetAngularVelocity() + body.GetInverseInertia().Multiply3x3(joltOf(flow.twist)) * seconds;
        body.SetAngularVelocityClamped(turn / (1.0F + strong / Slow * seconds));
        return true;
    }
    // What bends worked out by itself how the body gives way to it (Shaders/deform.comp): it
    // gets that, and goes on under the same force.
    static bool tug(JPH::Body& body, const RigidFlow& flow, const Vec3& gravity, float seconds, bool first) {
        const JPH::Vec3 faster = joltOf(flow.pull) * body.GetMotionProperties()->GetInverseMass();
        const JPH::Vec3 kick = joltOf(flow.kick);
        if (!body.IsActive()) {
            const JPH::Vec3 weight = joltOf(gravity);
            const bool hangs = (faster + weight).Length() < 0.25F * weight.Length();
            return kick.Length() > 0.05F || (!hangs && faster.Length() > 0.25F * weight.Length());
        }
        body.ResetSleepTimer(); // asleep it would no longer give way
        body.SetLinearVelocityClamped(body.GetLinearVelocity() + faster * seconds + (first ? kick : JPH::Vec3::sZero()));
        body.SetAngularVelocityClamped(body.GetAngularVelocity() + body.GetInverseInertia().Multiply3x3(joltOf(flow.wrench)) * seconds + (first ? joltOf(flow.whirl) : JPH::Vec3::sZero()));
        return true;
    }
    // A body makes up within the frame for how much farther it got before, and goes as far under
    // a force as it would if that was not only felt once a step: by a speed for this step alone.
    void nudge(const Vec3& gravity, float seconds) {
        for (Group& group : groups_) {
            JPH::Body& body = *group.body;
            const RigidFlow& flow = group.flow;
            group.nudged = {};
            if (flow.held <= 0.0F || !body.IsDynamic() || !body.IsActive()) {
                continue;
            }
            const float late = 0.5F * seconds;
            group.nudged.linear = joltOf(flow.shift) / setup_.seconds - (joltOf(flow.pull) * body.GetMotionProperties()->GetInverseMass() + joltOf(gravity)) * late;
            group.nudged.angular = joltOf(flow.twirl) / setup_.seconds - body.GetInverseInertia().Multiply3x3(joltOf(flow.wrench)) * late;
            body.SetLinearVelocityClamped(body.GetLinearVelocity() + group.nudged.linear);
            body.SetAngularVelocityClamped(body.GetAngularVelocity() + group.nudged.angular);
        }
    }
    // It loses that again, but for as much of it as something stopped: taking off more would
    // throw it back.
    void settleNudge(const Vec3& gravity, float seconds) {
        for (std::size_t g = 0; g < groups_.size(); ++g) {
            const JPH::Vec3 linear = groups_[g].nudged.linear;
            JPH::Body& body = *groups_[g].body;
            if (linear.LengthSq() <= 0.0F || body.IsStatic()) {
                continue;
            }
            const float had = (before_[g].linear + linear + joltOf(gravity) * seconds).Dot(linear);
            const float stopped = (had - body.GetLinearVelocity().Dot(linear)) / linear.LengthSq();
            body.SetLinearVelocityClamped(body.GetLinearVelocity() - linear * std::clamp(1.0F - stopped, 0.0F, 1.0F));
            body.SetAngularVelocityClamped(body.GetAngularVelocity() - groups_[g].nudged.angular);
        }
    }
    // A gale tears at every piece by itself.
    void pressApart(std::int32_t row, float seconds) {
        if (!breaks(row)) {
            return;
        }
        const auto impulseOn = [&](const Group& group, std::int32_t piece) {
            const float volume = objectAt(row).solid->pieces[static_cast<std::size_t>(piece)].volume;
            const JPH::Vec3 wind = joltOf(group.flow.air) - (group.body->IsStatic() ? JPH::Vec3::sZero() : group.body->GetLinearVelocity());
            return group.flow.push * AirDrag * std::cbrt(volume * volume) * wind.LengthSq() * seconds;
        };
        if (mayCrack(row)) {
            const Group& group = groups_[static_cast<std::size_t>(groupOf(row, 0))];
            if (group.flow.push > 0.0F && impulseOn(group, 0) >= setupOf(row).threshold) {
                const JPH::RMat44 back = group.body->GetWorldTransform().InversedRotationTranslation();
                const RigidSolid::Piece& piece = objectAt(row).solid->pieces[0];
                crack(row, clampedTo(piece, piece.centre - vecOf(back.Multiply3x3(joltOf(group.flow.air))) * 1.0e3F)); // where the wind meets it
            }
        }
        for (Hold& hold : objectAt(row).holds) {
            if (hold.strength > 0.0F && hold.strength != Unbreakable) {
                const Group& group = groups_[static_cast<std::size_t>(groupOf(row, hold.a))];
                const float load = group.flow.push <= 0.0F ? 0.0F : std::max(impulseOn(group, hold.a), hold.b >= 0 ? impulseOn(group, hold.b) : 0.0F);
                if (load >= hold.strength && load > 0.0F) {
                    snap(group, hold, load);
                }
            }
        }
    }

    static Vec3 blastAt(const ForceRecord& f, const Vec3& point) { // m / s^2
        const Vec3 away = point - Vec3{f.position[0], f.position[1], f.position[2]};
        const float r = length(away);
        float falloff = 1.0F;
        if (f.position[3] > 0.0F) {
            const float t = std::clamp(1.0F - r / f.position[3], 0.0F, 1.0F);
            falloff = t * t * (3.0F - 2.0F * t);
        }
        return r > 1e-5F ? away * (f.direction[3] * falloff / r) : Vec3{0.0F, f.direction[3] * falloff, 0.0F};
    }
    // A blast never meets a splinter in its middle.
    Vec3 tumbleOf(const Group& group, const Vec3& blow) const {
        const std::uint32_t key = static_cast<std::uint32_t>(group.object) * 92821U + static_cast<std::uint32_t>(group.pieces.front()) * 68917U + 17U;
        const auto part = [key](std::uint32_t axis) {
            std::uint32_t h = (key + axis * 2654435769U) * 2246822519U;
            h = (h ^ (h >> 13U)) * 3266489917U;
            return static_cast<float>((h ^ (h >> 16U)) & 0xFFFFU) / 32767.5F - 1.0F;
        };
        const JPH::AABox box = group.body->GetShape()->GetLocalBounds();
        const float size = std::max(box.GetSize().Length(), 0.02F);
        return Vec3{part(1), part(2), part(3)} * (length(blow) / size);
    }

    // What the blast does to glue: every piece pulls at its bonds with the impulse it gets.
    template <typename Acts>
    void blast(const RigidDrive& drive, float seconds, const Acts& actsOn) {
        for (std::int32_t row = 0; row < static_cast<std::int32_t>(objects_.size()); ++row) {
            Object& object = objectAt(row);
            const RigidObjectSetup& setup = setupOf(row);
            if (!breaks(row) || (object.holds.empty() && !mayCrack(row))) {
                continue;
            }
            for (const RigidDrive::Force& force : drive.forces) {
                if (force.record.kind[0] != RigidDrive::Blast || !actsOn(force, row)) {
                    continue;
                }
                const auto impulseOn = [&](const Group& group, std::int32_t piece) {
                    const RigidSolid::Piece& p = object.solid->pieces[static_cast<std::size_t>(piece)];
                    return length(blastAt(force.record, vecOf(group.body->GetWorldTransform() * joltOf(p.centre)))) * p.volume * object.density * seconds;
                };
                if (mayCrack(row)) {
                    const Group& group = groups_[static_cast<std::size_t>(groupOf(row, 0))];
                    const JPH::Vec3 source(force.record.position[0], force.record.position[1], force.record.position[2]);
                    if (impulseOn(group, 0) >= setup.threshold) {
                        crack(row, clampedTo(object.solid->pieces[0], vecOf(group.body->GetWorldTransform().InversedRotationTranslation() * source)));
                    }
                }
                for (Hold& hold : object.holds) {
                    if (hold.strength > 0.0F && hold.strength != Unbreakable) {
                        const Group& group = groups_[static_cast<std::size_t>(groupOf(row, hold.a))];
                        const float load = std::max(impulseOn(group, hold.a), hold.b >= 0 ? impulseOn(group, hold.b) : 0.0F);
                        if (load >= hold.strength) {
                            snap(group, hold, load);
                        }
                    }
                }
            }
        }
        settle();
        connect();
    }
    static Vec3 clampedTo(const RigidSolid::Piece& piece, const Vec3& p) {
        return {std::clamp(p.x, piece.low.x, piece.high.x), std::clamp(p.y, piece.low.y, piece.high.y), std::clamp(p.z, piece.low.z, piece.high.z)};
    }

    // --- breaking ---

    bool mayCrack(std::int32_t row) const {
        const RigidObjectSetup& setup = setupOf(row);
        return setup.fractured && setup.onImpact && objects_[static_cast<std::size_t>(row)].whole;
    }
    void report(RigidEvent::Kind kind, const Vec3& point, const Vec3& normal, float area, float impulse, const JPH::Body& body, std::int32_t object) {
        if (events_.size() >= MostEvents) {
            return;
        }
        RigidEvent event;
        event.point = point;
        event.area = area;
        event.normal = normal;
        event.impulse = impulse;
        event.velocity = body.IsStatic() ? Vec3{} : vecOf(body.GetPointVelocity(joltOf(point)));
        event.kind = kind;
        event.object = setupOf(object).object;
        events_.push_back(event);
    }
    void snap(const Group& group, Hold& hold, float impulse) {
        hold.strength = 0.0F;
        objectAt(group.object).torn = true;
        const JPH::RMat44 pose = group.body->GetWorldTransform();
        report(RigidEvent::Break, vecOf(pose * joltOf(hold.centre)), vecOf(pose.Multiply3x3(joltOf(hold.normal))), hold.area, impulse, *group.body, group.object);
    }
    // Breaks something whole where it was hit. Its one group keeps its body until settle().
    bool crack(std::int32_t row, const Vec3& focus) {
        RigidFracture how = setupOf(row).fracture;
        how.focus = focus;
        how.focused = true;
        if (!fracture(row, how)) {
            return false;
        }
        Object& object = objectAt(row);
        for (Group& group : groups_) {
            if (group.object == row) {
                group.pieces.resize(object.solid->pieces.size());
                std::iota(group.pieces.begin(), group.pieces.end(), 0);
                group.stale = true;
                group.holds = true;
            }
        }
        object.home.assign(object.solid->pieces.size(), 0);
        for (Joint& joint : joints_) {
            if (joint.setup.a == row) {
                joint.pieceA = pieceNear(row, joint.setup.point);
            }
            if (joint.setup.b == row) {
                joint.pieceB = pieceNear(row, joint.setup.kind == RigidJointKind::Spring ? joint.setup.otherPoint : joint.setup.point);
            }
        }
        object.torn = true;
        return true;
    }

    void strike() {
        struct Rebound { // how much of what a hit did to two bodies is taken back
            std::uint32_t a;
            std::uint32_t b;
            float share;
        };
        std::vector<Rebound> rebounds;
        for (const Contact& contact : hits_) {
            float share = 0.0F;
            const auto smaller = [&] {
                float side = Unbreakable;
                for (const std::uint32_t g : {contact.a, contact.b}) {
                    if (g != None && groups_[g].body->IsDynamic()) {
                        side = std::min(side, groups_[g].body->GetShape()->GetLocalBounds().GetSize().ReduceMin());
                    }
                }
                return side == Unbreakable ? 0.1F : side;
            };
            const std::uint32_t mover = contact.a != None && !groups_[contact.a].body->IsStatic() ? contact.a : contact.b;
            if (mover == None) {
                continue;
            }
            const float side = smaller();
            report(RigidEvent::Impact, contact.point, contact.b == None || contact.b == mover ? contact.normal : contact.normal * -1.0F, side * side, contact.impulse,
                   *groups_[mover].body, groups_[mover].object);
            for (const auto [g, piece] : {std::make_pair(contact.a, contact.pieceA), std::make_pair(contact.b, contact.pieceB)}) {
                if (g != None && breaks(groups_[g].object)) {
                    share = std::max(share, damage(groups_[g], piece, contact));
                }
            }
            if (share > 0.0F) {
                rebounds.push_back({contact.a, contact.b, share});
            }
        }
        std::vector<float> back(groups_.size(), 0.0F);
        for (const Rebound& rebound : rebounds) {
            for (const std::uint32_t g : {rebound.a, rebound.b}) {
                if (g != None) {
                    back[g] = std::max(back[g], rebound.share);
                }
            }
        }
        for (std::size_t g = 0; g < back.size() && g < before_.size(); ++g) {
            JPH::Body& body = *groups_[g].body;
            if (back[g] > 0.0F && body.IsDynamic()) {
                body.SetLinearVelocity(body.GetLinearVelocity() + (before_[g].linear - body.GetLinearVelocity()) * back[g]);
                body.SetAngularVelocity(body.GetAngularVelocity() + (before_[g].angular - body.GetAngularVelocity()) * back[g]);
            }
        }
    }

    // The share of the impulse that was too much for what broke; 0: nothing broke.
    float damage(const Group& group, std::int32_t piece, const Contact& contact) {
        const RigidObjectSetup& setup = setupOf(group.object);
        Object& object = objectAt(group.object);
        const Vec3 point = vecOf(group.body->GetWorldTransform().InversedRotationTranslation() * joltOf(contact.point));
        float bore = 0.0F;
        bool broke = false;
        if (mayCrack(group.object)) {
            if (contact.impulse < setup.threshold || !crack(group.object, point)) {
                return 0.0F;
            }
            bore = setup.threshold;
            broke = true;
        }
        if (!group.holds) {
            return broke ? std::max(1.0F - bore / contact.impulse, 0.0F) : 0.0F;
        }
        if (group.pieces.size() == 1) {
            piece = group.pieces.front(); // cells of its shape are no pieces
        } else if (group.stale || piece < 0) {
            piece = pieceNear(group.object, point);
        }
        const float radius = std::max(setup.glueRadius, 1e-3F);
        for (Hold& hold : object.holds) {
            if (!(hold.strength > 0.0F) || hold.strength == Unbreakable || !std::binary_search(group.pieces.begin(), group.pieces.end(), hold.a)) {
                continue;
            }
            const bool touched = hold.a == piece || hold.b == piece;
            const float reach = touched ? 1.0F : std::max(1.0F - length(hold.centre - point) / radius, 0.0F);
            if (contact.impulse * reach >= hold.strength) {
                bore += touched ? hold.strength : 0.0F;
                snap(group, hold, contact.impulse * reach);
                broke = true;
            }
        }
        return broke ? std::max(1.0F - bore / contact.impulse, 0.0F) : 0.0F;
    }

    RigidWorldSetup setup_;
    Runtime& runtime_;
    JPH::BroadPhaseLayerInterfaceTable broad_{2, 2};
    JPH::ObjectLayerPairFilterTable layers_{2};
    std::unique_ptr<JPH::ObjectVsBroadPhaseLayerFilterTable> filter_;
    std::unique_ptr<JPH::TempAllocator> memory_;
    Contacts contacts_;
    JPH::PhysicsSystem system_;

    std::vector<Object> objects_;
    std::vector<Group> groups_; // by object and first piece
    std::vector<std::pair<Group, State>> fresh_; // not bodies yet
    std::vector<Joint> joints_;
    std::shared_ptr<const RigidLayout> layout_ = std::make_shared<RigidLayout>();
    std::vector<Contact> hits_;
    std::vector<Moves> before_;
    std::vector<RigidEvent> events_;
    bool rewired_ = false;
    std::int32_t step_ = 0;
    float time_ = 0.0F;
};

RigidWorld::RigidWorld(RigidWorldSetup setup) : impl_(std::make_unique<Impl>(std::move(setup))) {}
RigidWorld::~RigidWorld() = default;
RigidFrame RigidWorld::frame() const { return impl_->frame(); }
RigidFrame RigidWorld::step(const RigidDrive& drive) { return impl_->step(drive); }
