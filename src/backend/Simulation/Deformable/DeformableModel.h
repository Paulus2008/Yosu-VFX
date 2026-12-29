#pragma once

#include "backend/Scene3D/Math/Matrix4.h"
#include "backend/Scene3D/Model/MeshData.h"
#include "backend/Simulation/Rigid/RigidFrame.h"
#include "backend/Simulation/Rigid/RigidSolid.h"
#include "backend/Simulation/SimulationParameters.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

struct SimulationField;

// Cloth, ropes and soft bodies as the GPU solves them (Shaders/deform.comp): points with a
// mass, rods that know how they are turned, and constraints between them, sorted so that those
// of a batch share nothing and can be solved at once. Made once, as all lies at the start.
struct DeformableModel {
    struct Point { // std430
        float rest[4];  // where it starts; 1 / mass
        float body[4];  // thickness, radius against other points (0: inside), length of its tether, how much air pushes it
        std::int32_t links[4]; // pin, -1 or -2 - the pin on a body it is next to; first of `faces`, faces, object
        std::int32_t anchor = -1; // point the tether hangs on
        float friction = 0.0F;
        float damping = 0.0F; // 1 / s
        float area = 0.0F;    // of a rope towards the wind, m^2; of cloth: how its tether gives, m / N
    };
    static_assert(sizeof(Point) == 64, "std430 layout of Point");
    struct Rod { // from a point of a rope to the next; its z runs along it
        float turn[4]; // quaternion at the start
        float body[4]; // 1 / inertia of the quaternion, length, damping, share of the force it tears at
        std::int32_t links[4]; // pin that holds how it is turned or -1, object, its points
    };
    static_assert(sizeof(Rod) == 48, "std430 layout of Rod");
    struct Constraint {
        std::int32_t at[4];
        float values[12];
    };
    static_assert(sizeof(Constraint) == 64, "std430 layout of Constraint");
    // Stretch: 2 points; length, compliance.
    // Bend: 2 points off an edge, its 2; angle, compliance.
    // Chain: first point and points, first rod and rods of a rope; length of a rod, stiffness (N), force it tears at (0: never).
    // Rod: 2 points, a rod; length, stiffness (N).
    // Turn: 2 rods; length, stiffness against bending and twisting (N m^2).
    // Solid: 4 points; the inverse of its edges at rest by column with volume, Lame's shear and bulk in w.
    enum class Kind : std::int32_t { Stretch, Bend, Chain, Rod, Turn, Solid };
    static constexpr int Kinds = 6;
    struct Batch {
        Kind kind = Kind::Stretch;
        std::int32_t first = 0;
        std::int32_t count = 0;
    };
    struct Pin { // of one object
        std::int32_t row = 0;    // of the moment: DeformablePinValues
        std::int32_t object = 0;
        std::int32_t solid = -1; // follows the body with this piece of RigidLayout::solids
        std::int32_t piece = 0;
        std::int32_t points = 0; // it holds
        Mat4 rest;               // of the geometry of its object at the start, inverted
    };
    // How the mesh that is seen hangs on the points.
    struct Skin {
        struct Corner {
            std::int32_t at[4] = {0, 0, 0, 0}; // cloth: the first alone
            float share[4] = {1.0F, 0.0F, 0.0F, 0.0F};
        };
        std::vector<Corner> corners; // by vertex of `mesh`; a rope has none
        std::vector<std::array<float, 9>> backs; // of a solid: the inverse of the edges of that tetrahedron at rest, by column
        MeshHandle mesh; // at rest
        std::vector<std::int32_t> materials; // of its parts
        float radius = 0.0F; // of a rope
    };
    struct Object {
        DeformableKind kind = DeformableKind::Cloth;
        std::int32_t firstPoint = 0;
        std::int32_t points = 0;
        std::int32_t firstRod = 0;
        std::int32_t rods = 0;
        Skin skin;
    };

    std::vector<Point> points;
    std::vector<Vec3> speeds; // at the start
    std::vector<Rod> rods;
    std::vector<Constraint> constraints; // batch by batch
    std::vector<Batch> batches;
    std::vector<std::int32_t> faces; // of each point the other two corners of its triangles, in their order
    std::vector<Pin> pins;
    std::vector<Object> objects; // by SimulationMoment::Deformer
    float mass = 0.0F;     // of all, kg
    float reach = 0.0F;    // twice the largest radius against others: the edge of a cell to look for them in
    std::uint64_t key = 0; // of all numbers the GPU sees

    // Numbers of a state: place and speed of the points, turn and spin of the rods, 4 each.
    std::size_t stateFloats() const noexcept { return (points.size() + rods.size()) * 8; }
    std::vector<float> start() const;
};
using DeformableModelHandle = std::shared_ptr<const DeformableModel>;

// Puts objects into a model, one after the other.
class DeformableBuilder final {
public:
    struct Material { // and size: DeformableValues, checked
        explicit Material(const std::vector<float>& values);
        DeformableKind kind;
        float detail, weight, thickness, stretch, bend, twist, tear, young, poisson, damping, friction, drag;
        Vec3 velocity;
    };
    struct Hold { // a pin as it acts on an object
        std::int32_t row = 0;
        DeformablePinPlace place = DeformablePinPlace::Sphere;
        Mat4 back; // from the world into its unit sphere or box
        Mat4 rest; // Pin::rest
        bool clamps = false;
        bool onBody = false;
    };
    // `bodies`: for holds on them, may be null. An object nothing can be made of is empty.
    void add(const Material& material, const std::vector<RigidPart>& parts, const std::vector<Hold>& holds, const RigidLayout* bodies);
    void addRope(const Material& material, const Vec3& from, const Vec3& to, float length, const std::vector<Hold>& holds, const RigidLayout* bodies,
                 const SimulationField* strength = nullptr); // x the force it tears at, place by place
    DeformableModelHandle finish();

    static constexpr int MostPoints = 1 << 19;  // of an object: it gets coarser instead
    static constexpr int MostSolids = 1 << 19;  // tetrahedra of one

private:
    struct Fine;
    static Fine refined(const RigidSolid& whole, float detail);
    void addCloth(const Material& material, const Fine& fine, DeformableModel::Object* object);
    void addSolid(const Material& material, const RigidSolid& whole, const Fine& fine, DeformableModel::Object* object);
    void hold(const std::vector<Hold>& holds, const RigidLayout* bodies, const DeformableModel::Object& object);
    void tether(const Material& material, const DeformableModel::Object& object);
    void surround(const std::vector<std::array<std::int32_t, 3>>& triangles, const DeformableModel::Object& object);
    void add(DeformableModel::Kind kind, std::array<std::int32_t, 4> at, std::initializer_list<float> values);

    std::shared_ptr<DeformableModel> model_ = std::make_shared<DeformableModel>();
    std::vector<DeformableModel::Constraint> unsorted_[DeformableModel::Kinds];
};
