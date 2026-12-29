// Rigid bodies against what mechanics says: pieces that fill what they were cut from,
// flight, bounces, friction, joints, glue, cracks, blasts, animation, the same bits
// twice; and how long it takes.

#include "Support/TestCheck.h"

#include "backend/Scene3D/Model/ExtrudedText.h"
#include "backend/Simulation/Rigid/RigidWorld.h"
#include "backend/Text/TextOutlines.h"

#include <QElapsedTimer>
#include <QGuiApplication>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

using namespace fxtest;

namespace {

constexpr float Gravity = 9.81F;

void checkNear(double value, double wanted, double tolerance, const char* what) {
    check(std::abs(value - wanted) <= tolerance, QStringLiteral("%1: %2, not %3").arg(QString::fromUtf8(what)).arg(value).arg(wanted));
}

RigidSolidHandle boxOf(const Vec3& centre, const Vec3& size) {
    return solidOf({{MeshPrimitives::cube(), translation(centre) * scaling(size)}});
}
RigidSolidHandle ballOf(const Vec3& centre, float radius) {
    const Vec3 size = MeshPrimitives::sphere()->boundsMax - MeshPrimitives::sphere()->boundsMin;
    return solidOf({{MeshPrimitives::sphere(), translation(centre) * scaling({2.0F * radius / size.x, 2.0F * radius / size.y, 2.0F * radius / size.z})}});
}
RigidObjectSetup objectOf(RigidSolidHandle solid) {
    RigidObjectSetup object;
    object.solid = std::move(solid);
    object.linearDamping = 0.0F;
    object.angularDamping = 0.0F;
    return object;
}
RigidDrive driveOf(std::size_t objects) {
    RigidDrive drive;
    drive.places.resize(objects);
    return drive;
}
float volumeOf(const RigidSolid& solid) {
    double sum = 0.0;
    for (const RigidSolid::Piece& piece : solid.pieces) {
        sum += piece.volume;
    }
    return static_cast<float>(sum);
}

// Every edge of a closed surface has a partner the other way round.
bool isClosed(const RigidSolid& solid, const RigidSolid::Piece& piece) {
    std::map<std::array<float, 6>, int> edges;
    const auto at = [&](std::uint32_t i) { return std::array<float, 3>{solid.mesh->positions[i * 3], solid.mesh->positions[i * 3 + 1], solid.mesh->positions[i * 3 + 2]}; };
    for (std::int32_t r = piece.firstRange; r < piece.firstRange + piece.ranges; ++r) {
        const RigidSolid::Range& range = solid.ranges[static_cast<std::size_t>(r)];
        for (std::uint32_t i = range.first; i < range.first + range.count; i += 3) {
            for (int e = 0; e < 3; ++e) {
                const auto a = at(solid.mesh->indices[i + static_cast<std::uint32_t>(e)]);
                const auto b = at(solid.mesh->indices[i + static_cast<std::uint32_t>((e + 1) % 3)]);
                ++edges[{a[0], a[1], a[2], b[0], b[1], b[2]}];
                --edges[{b[0], b[1], b[2], a[0], a[1], a[2]}];
            }
        }
    }
    return std::all_of(edges.begin(), edges.end(), [](const auto& edge) { return edge.second == 0; });
}

void testFracture() {
    const RigidSolidHandle box = boxOf({0.0F, 1.0F, 0.0F}, {2.0F, 2.0F, 0.5F});
    checkNear(box->pieces[0].volume, 2.0, 1e-4, "volume of a box");
    RigidFracture how;
    how.pieces = 200;
    const RigidSolidHandle cut = shatter(*box, how);
    check(cut && cut->pieces.size() == 200, QStringLiteral("200 pieces, got %1").arg(cut ? cut->pieces.size() : 0));
    checkNear(volumeOf(*cut), 2.0, 2e-3, "pieces fill the box");
    int open = 0;
    for (const RigidSolid::Piece& piece : cut->pieces) {
        open += isClosed(*cut, piece) ? 0 : 1;
    }
    check(open == 0, QStringLiteral("%1 pieces of a box are open").arg(open));
    // The walls of two neighbours are one: the bonds add up to half the inside.
    float inside = 0.0F;
    const MeshData& mesh = *cut->mesh;
    for (const RigidSolid::Range& range : cut->ranges) {
        for (std::uint32_t i = range.first; range.part == RigidSolid::Inside && i < range.first + range.count; i += 3) {
            const auto at = [&](std::uint32_t k) { return Vec3{mesh.positions[mesh.indices[k] * 3], mesh.positions[mesh.indices[k] * 3 + 1], mesh.positions[mesh.indices[k] * 3 + 2]}; };
            inside += 0.5F * length(cross(at(i + 1) - at(i), at(i + 2) - at(i)));
        }
    }
    float bonds = 0.0F;
    for (const RigidSolid::Bond& bond : cut->bonds) {
        bonds += bond.area;
    }
    checkNear(bonds * 2.0F, inside, inside * 1e-3, "area of the bonds");

    // The same bits, whichever threads cut.
    const RigidSolidHandle again = shatter(*box, how);
    check(again->key == cut->key && again->mesh->contentHash == cut->mesh->contentHash, "cuts are the same twice");
    how.seed = 2;
    check(shatter(*box, how)->key != cut->key, "another seed cuts elsewhere");

    // Something round.
    const RigidSolidHandle ball = ballOf({}, 1.0F);
    const RigidSolidHandle shards = shatter(*ball, how);
    checkNear(volumeOf(*shards), ball->pieces[0].volume, ball->pieces[0].volume * 2e-3, "pieces fill a ball");

    // Small round the focus.
    how.focused = true;
    how.focus = {-1.0F, 1.0F, 0.0F};
    how.spread = 0.5F;
    const RigidSolidHandle hit = shatter(*box, how);
    int near = 0;
    for (const RigidSolid::Piece& piece : hit->pieces) {
        near += length(piece.centre - how.focus) < 0.6F ? 1 : 0;
    }
    check(near * 2 > static_cast<int>(hit->pieces.size()), QStringLiteral("%1 of %2 pieces are near the focus").arg(near).arg(hit->pieces.size()));
    checkNear(volumeOf(*hit), 2.0, 4e-3, "pieces round a focus fill the box");

    // Chunks and the splinters between them.
    how.focused = false;
    how.clusters = 6;
    how.splinters = 0.4F;
    const RigidSolidHandle chunks = shatter(*box, how);
    std::map<int, int> sizes;
    for (const RigidSolid::Piece& piece : chunks->pieces) {
        ++sizes[piece.cluster];
    }
    check(sizes.size() == 7 && sizes[-1] > 40 && sizes[-1] < 120, QStringLiteral("%1 kinds of pieces, %2 splinters").arg(sizes.size()).arg(sizes[-1]));

    // A sheet has no inside but still falls apart.
    const RigidSolidHandle sheet = solidOf({{MeshPrimitives::plane(), Mat4{}}});
    const RigidSolidHandle torn = shatter(*sheet, RigidFracture{});
    check(!sheet->pieces[0].closed && torn && torn->pieces.size() > 30, "a sheet tears");
    check(solidOf({}) == nullptr, "nothing is no solid");
}

// How often a line along x leaves the surface behind the point, less how often it enters.
bool holds(const RigidSolid& solid, const Vec3& p) {
    const std::vector<float>& at = solid.mesh->positions;
    int crossings = 0;
    for (std::size_t i = 0; i < solid.mesh->indices.size(); i += 3) {
        const float* a = &at[solid.mesh->indices[i] * 3];
        const float* b = &at[solid.mesh->indices[i + 1] * 3];
        const float* c = &at[solid.mesh->indices[i + 2] * 3];
        const auto side = [&p](const float* s, const float* t) {
            return (static_cast<double>(t[1]) - s[1]) * (static_cast<double>(p.z) - s[2]) - (static_cast<double>(t[2]) - s[2]) * (static_cast<double>(p.y) - s[1]);
        };
        const double u = side(b, c), v = side(c, a), w = side(a, b);
        if ((u > 0.0 && v > 0.0 && w > 0.0) || (u < 0.0 && v < 0.0 && w < 0.0)) {
            crossings += (u * a[0] + v * b[0] + w * c[0]) / (u + v + w) > p.x ? (u > 0.0 ? 1 : -1) : 0;
        }
    }
    return crossings != 0;
}

// Letters have holes, bevels and long thin walls: every piece closed, together as
// much as the letter, and no wall across a hole.
void testLetters() {
    TextStyle style;
    style.text = QStringLiteral("AB8%@&");
    style.bold = true;
    const std::shared_ptr<const TextShape> shape = TextOutlines::of(style);
    int cuts = 0;
    int open = 0;
    int outside = 0; // walls where the letter is not
    double worst = 0.0;
    for (const float bevel : {0.0F, 0.02F}) {
        TextExtrusion extrusion;
        extrusion.depth = 0.3F;
        extrusion.bevel = bevel;
        const ExtrudedText::Solids letters = ExtrudedText::of(*shape, extrusion, false);
        for (const TextSolid& letter : *letters) {
            std::vector<RigidPart> parts;
            for (const MeshHandle& zone : letter.zones) {
                if (zone) {
                    parts.push_back({zone, Mat4{}});
                }
            }
            const RigidSolidHandle whole = solidOf(parts);
            for (std::uint32_t seed = 1; seed <= 6; ++seed) {
                RigidFracture how;
                how.pieces = 50;
                how.seed = seed;
                const RigidSolidHandle cut = shatter(*whole, how);
                for (const RigidSolid::Piece& piece : cut->pieces) {
                    open += isClosed(*cut, piece) ? 0 : 1;
                }
                worst = std::max(worst, std::abs(volumeOf(*cut) / static_cast<double>(whole->pieces[0].volume) - 1.0));
                const MeshData& mesh = *cut->mesh;
                const auto at = [&mesh](std::uint32_t k) { return Vec3{mesh.positions[mesh.indices[k] * 3], mesh.positions[mesh.indices[k] * 3 + 1], mesh.positions[mesh.indices[k] * 3 + 2]}; };
                for (const RigidSolid::Range& range : cut->ranges) {
                    for (std::uint32_t i = range.first; range.part == RigidSolid::Inside && i < range.first + range.count; i += 3) {
                        const float area = 0.5F * length(cross(at(i + 1) - at(i), at(i + 2) - at(i)));
                        const Vec3 middle = (at(i) + at(i + 1) + at(i + 2)) * (1.0F / 3.0F);
                        // The line may run along an edge: once more beside it.
                        outside += area > 1e-4F && !holds(*whole, middle) && !holds(*whole, middle + Vec3{0.0F, 1.31e-4F, 0.77e-4F}) ? 1 : 0;
                    }
                }
                cuts += static_cast<int>(cut->pieces.size());
            }
        }
    }
    std::printf("  letters: %d pieces, %d open, volume off by %.5f\n", cuts, open, worst);
    check(open == 0, QStringLiteral("%1 of %2 pieces of letters are open").arg(open).arg(cuts));
    check(worst < 2e-3, "the pieces of a letter fill it");
    check(outside == 0, QStringLiteral("%1 walls lie outside of the letters").arg(outside));
}

void testFlightAndBounce() {
    RigidWorldSetup setup;
    setup.objects = {objectOf(ballOf({0.0F, 10.0F, 0.0F}, 0.5F))};
    setup.objects[0].velocity = {3.0F, 2.0F, 0.0F};
    setup.substeps = 8;
    RigidWorld fall(setup);
    check(fall.frame().motions.size() == 1 && fall.frame().motions[0].position == Vec3{}, "it starts where it lies");
    RigidFrame frame;
    for (int i = 0; i < 24; ++i) {
        frame = fall.step(driveOf(1));
    }
    checkNear(frame.motions[0].centre.x, 3.0, 0.01, "way to the side");
    checkNear(frame.motions[0].centre.y, 10.0 + 2.0 - 0.5 * Gravity, 0.05, "way down");
    checkNear(frame.motions[0].velocity.y, 2.0 - Gravity, 0.02, "speed down");

    setup.objects[0].velocity = {};
    setup.objects[0].bounce = 0.8F;
    setup.objects[0].solid = ballOf({0.0F, 2.5F, 0.0F}, 0.5F);
    RigidWorld bounce(setup);
    float top = 0.0F;
    bool hit = false;
    int impacts = 0;
    for (int i = 0; i < 40; ++i) {
        frame = bounce.step(driveOf(1));
        for (const RigidEvent& event : frame.events) {
            impacts += event.kind == RigidEvent::Impact ? 1 : 0;
            hit = true;
        }
        top = hit ? std::max(top, frame.motions[0].centre.y - 0.5F) : 0.0F;
    }
    checkNear(top, 2.0 * 0.64, 0.12, "height after a bounce");
    check(impacts >= 1, "a landing is an event");
}

void testFriction() {
    // On a ramp of 30 degrees: 0.8 holds, 0.1 slides with g (sin - mu cos).
    for (const float mu : {0.8F, 0.1F}) {
        RigidWorldSetup setup;
        setup.ground = false;
        const Mat4 tilt = eulerRotation({0.0F, 0.0F, -30.0F}, RotationOrder::XYZ);
        setup.objects = {objectOf(solidOf({{MeshPrimitives::cube(), tilt * scaling({40.0F, 1.0F, 4.0F})}})),
                         objectOf(solidOf({{MeshPrimitives::cube(), tilt * translation({-10.0F, 1.0F, 0.0F})}}))};
        setup.objects[0].kind = RigidMotionKind::Static;
        for (RigidObjectSetup& object : setup.objects) {
            object.friction = mu;
            object.bounce = 0.0F;
        }
        RigidWorld world(setup);
        const Vec3 start = world.frame().motions[1].centre;
        RigidFrame frame;
        for (int i = 0; i < 24; ++i) {
            frame = world.step(driveOf(2));
        }
        const double way = mu > 0.5F ? 0.0 : 0.5 * Gravity * (0.5 - 0.1 * std::sqrt(0.75));
        checkNear(length(frame.motions[1].centre - start), way, 0.12, qPrintable(QStringLiteral("way down a ramp with friction %1").arg(mu)));
    }
}

void testJoints() {
    // A pendulum keeps its length; a spring its frequency; a slider its line.
    RigidWorldSetup setup;
    setup.ground = false;
    setup.objects = {objectOf(boxOf({1.0F, 5.0F, 0.0F}, {0.2F, 0.2F, 0.2F})), objectOf(boxOf({5.0F, 4.0F, 0.0F}, {0.2F, 0.2F, 0.2F})),
                     objectOf(boxOf({10.0F, 5.0F, 0.0F}, {0.2F, 0.2F, 0.2F}))};
    RigidJointSetup hinge;
    hinge.a = 0;
    hinge.point = {0.0F, 5.0F, 0.0F};
    hinge.axis = {0.0F, 0.0F, 1.0F};
    RigidJointSetup spring;
    spring.kind = RigidJointKind::Spring;
    spring.a = 1;
    spring.point = {5.0F, 4.0F, 0.0F};
    spring.otherPoint = {5.0F, 5.0F, 0.0F};
    spring.frequency = 1.0F;
    spring.damping = 1.0F;
    RigidJointSetup slider;
    slider.kind = RigidJointKind::Slider;
    slider.a = 2;
    slider.point = {10.0F, 5.0F, 0.0F};
    slider.axis = {1.0F, -1.0F, 0.0F};
    slider.high = 1.0F;
    setup.joints = {hinge, spring, slider};
    setup.sleeping = false;
    RigidWorld world(setup);
    RigidFrame frame;
    float lowest = 5.0F;
    float worst = 0.0F;
    for (int i = 0; i < 96; ++i) {
        frame = world.step(driveOf(3));
        worst = std::max(worst, std::abs(length(frame.motions[0].centre - Vec3{0.0F, 5.0F, 0.0F}) - 1.0F));
        lowest = std::min(lowest, frame.motions[0].centre.y);
    }
    check(worst < 0.01F && lowest < 4.02F, QStringLiteral("pendulum: %1 m off, down to %2").arg(worst).arg(lowest));
    // At rest it hangs lower by g / (2 pi f)^2.
    checkNear(frame.motions[1].centre.y, 4.0 - Gravity / (4.0 * 3.14159265 * 3.14159265), 0.02, "spring under its load");
    const Vec3 slid = frame.motions[2].centre - Vec3{10.0F, 5.0F, 0.0F};
    checkNear(slid.x, 1.0 / std::sqrt(2.0), 0.02, "slider stops at its limit");
    checkNear(slid.x + slid.y, 0.0, 0.01, "slider stays on its line");

    // It bears the weight or it does not.
    for (const float force : {2.0F, 0.5F}) {
        RigidWorldSetup hung;
        hung.ground = false;
        hung.objects = {objectOf(boxOf({0.0F, 5.0F, 0.0F}, {1.0F, 1.0F, 1.0F}))};
        RigidJointSetup joint = hinge;
        joint.point = {0.0F, 5.5F, 0.0F};
        joint.breakForce = 1000.0F * Gravity * force;
        hung.joints = {joint};
        RigidWorld hangs(hung);
        std::size_t breaks = 0;
        for (int i = 0; i < 24; ++i) {
            frame = hangs.step(driveOf(1));
            breaks += frame.events.size();
        }
        check(force > 1.0F ? breaks == 0 && frame.motions[0].centre.y > 4.95F : breaks == 1 && frame.motions[0].centre.y < 2.0F,
              QStringLiteral("a hinge for %1 of the weight: %2 breaks, at %3").arg(force).arg(breaks).arg(frame.motions[0].centre.y));
    }
}

RigidWorldSetup wallSetup(float glue, float ballSpeed) {
    RigidWorldSetup setup;
    setup.objects = {objectOf(boxOf({0.0F, 1.5F, 0.0F}, {4.0F, 3.0F, 0.3F})), objectOf(ballOf({0.0F, 1.5F, 3.0F}, 0.4F))};
    RigidObjectSetup& wall = setup.objects[0];
    wall.fractured = true;
    wall.fracture.pieces = 150;
    wall.glued = true;
    wall.glueImpulse = glue;
    wall.glueRadius = 1.0F;
    wall.density = 2000.0F;
    setup.objects[1].density = 7800.0F;
    setup.objects[1].velocity = {0.0F, 0.0F, -ballSpeed};
    RigidJointSetup foot; // glued to the ground
    foot.kind = RigidJointKind::Glue;
    foot.a = 0;
    foot.point = {0.0F, 0.0F, 0.0F};
    foot.reach = 2.05F;
    foot.breakImpulse = glue;
    setup.joints = {foot};
    return setup;
}

void testGlue() {
    // The wall stands, is one body, and a slow ball bounces off it.
    RigidWorld firm(wallSetup(1.0e6F, 5.0F));
    check(firm.frame().motions.size() == 2, "glued pieces are one body");
    RigidFrame frame;
    for (int i = 0; i < 48; ++i) {
        frame = firm.step(driveOf(2));
    }
    check(frame.motions.size() == 2 && length(frame.motions[0].position) < 1e-4F && frame.motions[1].centre.z > 0.4F, "a firm wall stands");

    // A fast one goes through and leaves the rest standing.
    RigidWorld weak(wallSetup(2000.0F, 25.0F));
    int cracks = 0;
    float energy = 0.0F;
    for (int i = 0; i < 48; ++i) {
        frame = weak.step(driveOf(2));
        for (const RigidEvent& event : frame.events) {
            cracks += event.kind == RigidEvent::Break ? 1 : 0;
        }
        for (const RigidMotion& motion : frame.motions) {
            energy = std::max(energy, length(motion.velocity));
        }
    }
    std::size_t largest = 0;
    std::size_t pieces = 0;
    for (const RigidLayout::Body& body : frame.layout->bodies) {
        if (body.solid == 0) {
            largest = std::max(largest, static_cast<std::size_t>(body.count));
            pieces += static_cast<std::size_t>(body.count);
        }
    }
    const float ball = frame.motions.back().centre.z;
    std::printf("  wall: %zu bodies, largest of %zu pieces, %d cracks, ball at %.1f m, fastest %.1f m/s\n", frame.motions.size(), largest, cracks, static_cast<double>(ball),
                static_cast<double>(energy));
    check(frame.motions.size() > 10 && cracks > 10, "the wall breaks");
    check(pieces == frame.layout->solids[0]->pieces.size(), "no piece is lost");
    check(ball < -1.0F, "the ball goes through");
    check(energy < 40.0F, "no speed out of nothing");
}

void testCrackOnImpact() {
    RigidWorldSetup setup;
    setup.objects = {objectOf(boxOf({0.0F, 3.0F, 0.0F}, {1.0F, 1.0F, 1.0F})), objectOf(boxOf({5.0F, 0.6F, 0.0F}, {1.0F, 1.0F, 1.0F}))};
    for (RigidObjectSetup& object : setup.objects) {
        object.fractured = true;
        object.onImpact = true;
        object.fracture.pieces = 80;
        object.threshold = 3000.0F; // the first lands with 7000 N s, the second with 1400
    }
    RigidWorld world(setup);
    check(world.frame().motions.size() == 2, "whole until it is hit");
    RigidFrame frame;
    for (int i = 0; i < 36; ++i) {
        frame = world.step(driveOf(2));
    }
    const auto& layout = *frame.layout;
    check(layout.solids[0]->pieces.size() > 60 && frame.motions.size() > 60, QStringLiteral("it shatters where it lands: %1 bodies of %2 pieces").arg(frame.motions.size()).arg(layout.solids[0]->pieces.size()));
    check(layout.solids[1]->pieces.size() == 1, "a soft landing leaves it whole");
    int low = 0;
    for (const RigidSolid::Piece& piece : layout.solids[0]->pieces) {
        low += piece.centre.y < 2.9F ? 1 : 0;
    }
    check(low * 2 > static_cast<int>(layout.solids[0]->pieces.size()), "the small pieces are where it was hit");
    for (const RigidMotion& motion : frame.motions) {
        check(motion.centre.y > -0.1F && std::isfinite(motion.centre.x), "nothing falls through the ground");
    }
}

void testBlastAndForces() {
    RigidWorldSetup setup;
    setup.objects = {objectOf(boxOf({0.0F, 1.0F, 0.0F}, {2.0F, 2.0F, 2.0F})), objectOf(boxOf({20.0F, 0.5F, 0.0F}, {1.0F, 1.0F, 1.0F})),
                     objectOf(boxOf({30.0F, 0.5F, 0.0F}, {1.0F, 1.0F, 1.0F}))};
    setup.objects[0].fractured = true;
    setup.objects[0].fracture.pieces = 100;
    setup.objects[0].glued = true;
    setup.objects[0].glueImpulse = 5.0F;
    setup.objects[1].asleep = true;
    setup.objects[2].asleep = true;
    RigidWorld world(setup);
    RigidDrive drive = driveOf(3);
    RigidDrive::Force blast;
    blast.record = {};
    blast.record.position[1] = 0.5F;
    blast.record.position[3] = 6.0F;
    blast.record.direction[3] = 600.0F;
    blast.record.kind[0] = RigidDrive::Blast;
    blast.acts = {1, 1, 1};
    drive.forces = {blast};
    RigidFrame frame = world.step(drive);
    drive.forces.clear();
    int outwards = 0;
    int moving = 0;
    for (std::size_t i = 0; i < frame.motions.size(); ++i) {
        const RigidMotion& motion = frame.motions[i];
        if (frame.layout->bodies[i].object == 0 && frame.layout->bodies[i].solid == 0) {
            ++moving;
            outwards += dot(motion.velocity, motion.centre - Vec3{0.0F, 0.5F, 0.0F}) > 0.0F ? 1 : 0;
        }
    }
    check(moving > 80 && outwards * 10 > moving * 9, QStringLiteral("%1 of %2 pieces fly outwards").arg(outwards).arg(moving));
    check(length(frame.motions.back().velocity) == 0.0F, "what the blast does not reach sleeps on");

    // Drag alone: v = v0 exp(-k t).
    RigidWorldSetup air;
    air.ground = false;
    air.objects = {objectOf(ballOf({}, 0.2F))};
    air.objects[0].velocity = {10.0F, 0.0F, 0.0F};
    RigidWorld drag(air);
    RigidDrive slow = driveOf(1);
    slow.gravity = {};
    RigidDrive::Force force;
    force.record = {};
    force.record.direction[3] = 2.0F;
    force.record.kind[0] = static_cast<int>(ForceKind::Drag);
    force.acts = {1};
    slow.forces = {force};
    for (int i = 0; i < 24; ++i) {
        frame = drag.step(slow);
    }
    checkNear(frame.motions[0].velocity.x, 10.0 * std::exp(-2.0), 0.01, "drag on a body");
}

void testAnimation() {
    // A plate carries a box to the side for 24 steps, then throws the second one.
    RigidWorldSetup setup;
    setup.ground = false;
    setup.objects = {objectOf(boxOf({}, {4.0F, 0.2F, 4.0F})), objectOf(boxOf({0.0F, 0.6F, 0.0F}, {1.0F, 1.0F, 1.0F})), objectOf(boxOf({0.0F, 10.0F, 0.0F}, {1.0F, 1.0F, 1.0F}))};
    setup.objects[0].kind = RigidMotionKind::Animated;
    setup.objects[2].release = 12;
    RigidWorld world(setup);
    RigidFrame frame;
    for (int i = 1; i <= 24; ++i) {
        RigidDrive drive = driveOf(3);
        drive.places[0] = translation({0.05F * static_cast<float>(i), 0.0F, 0.0F});
        drive.places[2] = translation({0.1F * static_cast<float>(i), 0.0F, 0.0F});
        frame = world.step(drive);
        if (i == 12) {
            checkNear(frame.motions[2].position.x, 1.2, 1e-3, "it follows its animation");
            checkNear(frame.motions[2].position.y, 0.0, 1e-4, "and does not fall");
        }
    }
    checkNear(frame.motions[0].position.x, 1.2, 1e-3, "an animated body is where its animation is");
    checkNear(frame.motions[1].position.x, 1.2, 0.15, "it takes along what lies on it");
    checkNear(frame.motions[2].position.x, 2.4, 0.02, "let go it flies on");
    checkNear(frame.motions[2].position.y, -0.5 * Gravity * 0.25, 0.06, "and falls");
    // What the velocity says is where the next frame has it.
    RigidDrive drive = driveOf(3);
    drive.places[0] = translation({1.25F, 0.0F, 0.0F});
    const Mat4 guess = frame.motions[2].placeAfter(1.0F / 24.0F);
    const RigidFrame next = world.step(drive);
    check(length(transformPoint(guess, {}) - next.motions[2].position) < 0.012F, "the velocity leads to the next frame");
}

void testSameBits() {
    RigidWorld a(wallSetup(2000.0F, 25.0F));
    RigidWorld b(wallSetup(2000.0F, 25.0F));
    bool same = true;
    for (int i = 0; i < 48; ++i) {
        const RigidFrame x = a.step(driveOf(2));
        same = same && x.sameMotion(b.step(driveOf(2)));
    }
    check(same, "the same setup gives the same bits");
}

void testSpeed() {
    RigidWorldSetup setup;
    setup.objects = {objectOf(boxOf({0.0F, 4.0F, 0.0F}, {4.0F, 4.0F, 4.0F}))};
    setup.objects[0].fractured = true;
    setup.objects[0].fracture.pieces = 5000;
    QElapsedTimer timer;
    timer.start();
    const RigidSolidHandle cut = shatter(*setup.objects[0].solid, setup.objects[0].fracture);
    const double cutting = static_cast<double>(timer.nsecsElapsed()) * 1e-6;
    RigidWorld world(setup);
    double total = 0.0;
    double worst = 0.0;
    for (int i = 0; i < 48; ++i) {
        timer.restart();
        const RigidFrame frame = world.step(driveOf(1));
        const double ms = static_cast<double>(timer.nsecsElapsed()) * 1e-6;
        total += ms;
        worst = std::max(worst, ms);
    }
    std::printf("  5000 pieces (%zu triangles) cut in %.0f ms; a step of 5000 bodies takes %.1f ms, at most %.1f\n", cut->mesh->indices.size() / 3, cutting, total / 48.0, worst);
    check(cutting < 3000.0 && total / 48.0 < 120.0, "cutting and solving are quick");
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication app(argc, argv);
    testFracture();
    testLetters();
    testFlightAndBounce();
    testFriction();
    testJoints();
    testGlue();
    testCrackOnImpact();
    testBlastAndForces();
    testAnimation();
    testSameBits();
    testSpeed();
    return finish("rbd_physics_tests");
}
