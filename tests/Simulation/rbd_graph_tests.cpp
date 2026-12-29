// Rigid bodies as the user has them: the nodes and what the compiler makes of them, what
// names a bake, solved from the graph, baked and read back, damaged files, debris, and
// what the renderer shows: pictures, motion, deep samples, materials; and the times.

#include "SimulationStudio.h"

#include "backend/Scene3D/Graph/SceneParameters.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QThread>

#include <cmath>
#include <map>
#include <set>

using namespace fxtest;
using namespace simstudio;

namespace {

// A cube of 1 m three metres up, cut and glued, above the ground: it falls and breaks.
struct Rubble {
    EffectStack stack;
    int subnet = 0;
    int output = 0;
    int mesh = 0;
    int object = 0;
    int fracture = 0;
    int glue = 0;
    int solver = 0;

    explicit Rubble(float height = 3.0F) {
        subnet = addNode(stack, "simulation.subnet");
        output = inside(stack, subnet, "simulation.output");
        const int input = inside(stack, subnet, "simulation.input");
        stack.remove(stack.indexOfNode(inside(stack, subnet, "simulation.particleEmitter")));
        mesh = addNode(stack, "scene3d.mesh");
        set(stack, mesh, SceneValues::MeshSource, 1.0F);
        set(stack, mesh, 1, height);
        object = addNode(stack, "simulation.rigidObject", subnet);
        fracture = addNode(stack, "simulation.voronoiFracture", subnet);
        glue = addNode(stack, "simulation.rigidConstraint", subnet);
        solver = addNode(stack, "simulation.rigidSolver", subnet);
        set(stack, glue, RigidConstraintValues::BreakImpulse, 5.0F);
        require(stack.connect(mesh, subnet) && stack.connect(input, object, EffectPorts::Second) && stack.connect(object, fracture) && stack.connect(fracture, glue) &&
                    stack.connect(glue, solver) && stack.connect(solver, output, EffectPorts::Mask),
                "the nodes are wired");
    }
    std::shared_ptr<const SceneRecipe> recipe(int frame, std::size_t* node) const { return stack.simulationOf(subnet, contextAt(frame), node); }
    std::uint64_t identity() const { return simulationAt(stack, subnet, contextAt(0))->identity; }
};

RigidFrameHandle solved(Studio& studio, const Rubble& graph, int step, SimulationFrame* particles = nullptr) {
    std::size_t node = 0;
    const auto recipe = graph.recipe(step, &node);
    require(recipe != nullptr, "there is a simulation");
    SimulationFrame frame;
    RigidFrameHandle bodies;
    QString error;
    require(studio.frames->simulate(*recipe, node, {}, particles ? particles : &frame, &bodies, &error), error);
    return bodies;
}

void testGraph() {
    Rubble graph;
    EffectStack& stack = graph.stack;
    auto recipe = simulationAt(stack, graph.subnet, contextAt(10));
    const SimulationMoment::Rigid& rigid = recipe->now->rigid;
    require(rigid.solver >= 0 && rigid.objects.size() == 1 && rigid.objects[0].steps.size() == 2, "a solver, an object and what acts on it");
    const auto opAt = [&](std::int32_t row) { return recipe->now->rows[static_cast<std::size_t>(row)].op; };
    check(opAt(rigid.objects[0].row) == SimulationOp::RigidObject && opAt(rigid.objects[0].steps[0]) == SimulationOp::RigidFracture &&
              opAt(rigid.objects[0].steps[1]) == SimulationOp::RigidConstraint,
          "in the order of the wires");
    check(recipe->now->rows[static_cast<std::size_t>(rigid.objects[0].row)].geometry != nullptr, "the object has its geometry");
    const std::vector<EffectStack::Output> outputs = stack.outputsOf(graph.subnet);
    check(!outputs.empty() && outputs.front().endpoint == outputOf(graph.subnet, SimulationOutput::Particles) &&
              std::none_of(outputs.begin(), outputs.end(), [&](const auto& o) { return o.endpoint == outputOf(graph.subnet, SimulationOutput::Volume); }),
          "bodies leave as geometry");
    check(!stack.canConnect(graph.solver, graph.output, EffectPorts::Main) && !stack.canConnect(graph.object, graph.output, EffectPorts::Second), "streams do not mix");

    // A second object after the fracture: only what comes after it acts on it.
    const int second = addNode(stack, "simulation.rigidObject", graph.subnet);
    require(stack.connect(graph.fracture, second) && stack.connect(second, graph.glue), "a second object");
    recipe = simulationAt(stack, graph.subnet, contextAt(10));
    require(recipe->now->rigid.objects.size() == 2, "two objects");
    check(recipe->now->rigid.objects[0].steps.size() == 2 && recipe->now->rigid.objects[1].steps.size() == 1, "nodes act on what comes before them");
    set(stack, graph.glue, RigidConstraintValues::Group, 2.0F);
    set(stack, second, RigidObjectValues::Group, 2.0F);
    recipe = simulationAt(stack, graph.subnet, contextAt(10));
    check(recipe->now->rigid.objects[0].steps.size() == 1 && recipe->now->rigid.objects[1].steps.size() == 1, "and on their group alone");
    stack.setEnabled(stack.indexOfNode(second), false);
    check(simulationAt(stack, graph.subnet, contextAt(10))->now->rigid.objects.size() == 1, "a bypassed object is not there");
    stack.remove(stack.indexOfNode(second));
    check(simulationAt(stack, graph.subnet, contextAt(10))->now->rigid.objects.size() == 1, "removed, the chain goes on");
}

void testIdentity() {
    const Rubble graph;
    const std::uint64_t base = graph.identity();
    const auto changed = [&](int node, int value, float to) {
        Rubble other = graph;
        set(other.stack, node, value, to);
        return other.identity() != base;
    };
    check(!changed(graph.fracture, FractureValues::Own, 1.0F) && !changed(graph.fracture, FractureValues::Color, 0.9F), "the material inside is a look");
    check(changed(graph.fracture, FractureValues::Pieces, 7.0F) && changed(graph.object, RigidObjectValues::Density, 500.0F) &&
              changed(graph.glue, RigidConstraintValues::BreakImpulse, 9.0F) && changed(graph.solver, RigidSolverValues::Gravity + 1, -1.0F) &&
              changed(graph.mesh, 1, 2.0F),
          "everything else names another bake");
    Rubble loaded = graph;
    loaded.stack = EffectStack::fromJson(graph.stack.toJson());
    check(loaded.identity() == base, "saving the project does not");
}

void testSolved(Studio& studio) {
    const Rubble graph;
    const RigidFrameHandle first = solved(studio, graph, 0);
    require(first && first->layout->solids.size() == 1, "there are bodies");
    const std::size_t pieces = first->layout->solids[0]->pieces.size();
    check(pieces == 40, QStringLiteral("forty pieces: %1").arg(pieces));
    check(first->layout->bodies.size() == 1, "glued they are one body");
    const RigidFrameHandle falling = solved(studio, graph, 10);
    const float height = falling->motions[0].centre.y;
    check(std::abs(height - (3.0F - 0.5F * 9.81F * 0.4F * 0.4F)) < 0.08F, QStringLiteral("it falls: %1").arg(height));
    const RigidFrameHandle broken = solved(studio, graph, 40);
    check(broken->layout->bodies.size() > 5, QStringLiteral("it broke: %1 bodies").arg(broken->layout->bodies.size()));
    check(std::all_of(broken->motions.begin(), broken->motions.end(), [](const RigidMotion& m) { return m.centre.y > -0.05F && m.centre.y < 2.0F; }), "and lies on the ground");
    check(solved(studio, graph, 10)->sameMotion(*falling), "going back gives the same bits");
    Studio other(VulkanContext::shared(nullptr));
    check(solved(other, graph, 40)->sameMotion(*broken), "so does another run");
    // More of them than are kept unused, one after the other as pictures ask for them.
    std::vector<Rubble> several(6, graph);
    std::vector<RigidFrameHandle> theirs;
    for (std::size_t i = 0; i < several.size(); ++i) {
        set(several[i].stack, several[i].object, RigidObjectValues::Density, 600.0F + 50.0F * static_cast<float>(i));
        theirs.push_back(solved(studio, several[i], 10));
    }
    for (std::size_t i = 0; i < several.size(); ++i) {
        check(solved(studio, several[i], 10) == theirs[i], "simulations asked for in turn are not solved again");
    }

    // The 3D view does not wait.
    std::size_t node = 0;
    Rubble slow;
    set(slow.stack, slow.fracture, FractureValues::Pieces, 1500.0F);
    const auto recipe = slow.recipe(30, &node);
    SimulationSource& source = studio.frames->simulations();
    RigidFrameHandle shown;
    QElapsedTimer timer;
    timer.start();
    const bool there = source.bodies(*recipe->nodes[node].simulation, {}, false, &shown);
    const double asked = static_cast<double>(timer.nsecsElapsed()) * 1e-6;
    check(!there && asked < 5.0, QStringLiteral("asking takes %1 ms").arg(asked));
    double worst = asked;
    while (timer.elapsed() < 30000) {
        QElapsedTimer one;
        one.start();
        const bool now = source.bodies(*recipe->nodes[node].simulation, {}, false, &shown);
        worst = std::max(worst, static_cast<double>(one.nsecsElapsed()) * 1e-6);
        if (now) {
            break;
        }
        QThread::msleep(5);
    }
    check(shown && shown->step == 30, "then it is there");
    std::printf("  1500 pieces, 30 frames: there after %lld ms, the longest question %.2f ms\n", static_cast<long long>(timer.elapsed()), worst);
    check(worst < 16.0, QStringLiteral("no question takes long: %1 ms").arg(worst));
}

// Which things of the geometry are bodies, and what their pieces wear.
void testBodies(Studio& studio) {
    Rubble graph;
    EffectStack& stack = graph.stack;
    set(stack, graph.object, RigidObjectValues::Packed, 1.0F);
    set(stack, graph.fracture, FractureValues::Pieces, 12.0F);
    const int text = addNode(stack, "scene3d.text");
    require(stack.setText(stack.indexOfNode(text), QStringLiteral("AB 8")) && stack.connect(text, graph.subnet), "a text as geometry");
    const auto partsOf = [](const RigidSolid& solid) {
        std::set<std::int32_t> parts;
        for (const RigidSolid::Range& range : solid.ranges) {
            parts.insert(range.part);
        }
        return parts;
    };
    RigidFrameHandle bodies = solved(studio, graph, 0);
    require(bodies->layout->solids.size() == 3, QStringLiteral("a letter is a body, front, bevel and sides together; got %1").arg(bodies->layout->solids.size()));
    for (std::int32_t letter = 0; letter < 3; ++letter) {
        const RigidSolid& solid = *bodies->layout->solids[static_cast<std::size_t>(letter)];
        check(std::all_of(solid.pieces.begin(), solid.pieces.end(), [](const RigidSolid::Piece& piece) { return piece.closed; }), "its pieces are solid");
        check(partsOf(solid) == std::set<std::int32_t>{RigidSolid::Inside, letter * 3, letter * 3 + 1, letter * 3 + 2}, "it wears its own three materials");
    }

    // One mesh of a file with two materials: one body that keeps both.
    QTemporaryDir folder;
    const auto write = [&folder](const char* name, const char* what) {
        QFile file(folder.filePath(QLatin1String(name)));
        require(file.open(QIODevice::WriteOnly) && file.write(what) > 0, "a file");
        return file.fileName();
    };
    write("two.mtl", "newmtl red\nKd 1 0 0\nnewmtl blue\nKd 0 0 1\n");
    const QString box = write("two.obj", "mtllib two.mtl\no Box\nv -1 0 -1\nv 1 0 -1\nv 1 2 -1\nv -1 2 -1\nv -1 0 1\nv 1 0 1\nv 1 2 1\nv -1 2 1\n"
                                         "usemtl red\nf 4 3 2 1\nf 5 6 7 8\nf 1 2 6 5\nusemtl blue\nf 2 3 7 6\nf 3 4 8 7\nf 4 1 5 8\n");
    set(stack, graph.mesh, SceneValues::MeshSource, 0.0F);
    require(stack.setText(stack.indexOfNode(graph.mesh), box) && stack.connect(graph.mesh, graph.subnet), "a file as geometry");
    bodies = solved(studio, graph, 0);
    require(bodies->layout->solids.size() == 1, "one mesh, one body");
    check(partsOf(*bodies->layout->solids[0]) == std::set<std::int32_t>{RigidSolid::Inside, 0, 1}, "with both of its materials");
}

void testBake(Studio& studio) {
    Rubble graph;
    set(graph.stack, graph.subnet, SubnetValues::End, 20.0F);
    QString error;
    const std::uint64_t identity = graph.identity();
    require(studio.store.begin(identity, &error), error);
    std::vector<RigidFrameHandle> made;
    for (int step = 0; step <= 20; ++step) {
        SimulationFrame frame;
        made.push_back(solved(studio, graph, step, &frame));
        require(frame.step == step && studio.store.write(identity, frame, &error) && studio.store.writeBodies(identity, *made.back(), &error), error);
    }
    require(studio.store.finish({identity, 20, QString(), false, 0, true}, &error), error);
    const SimulationStore fresh(QFileInfo(studio.store.directory()).path());
    check(fresh.find(identity).bodies && fresh.find(identity).bytes > 0, "the bake says that it has bodies");
    bool same = true;
    for (int step = 0; step <= 20; ++step) {
        const RigidFrameHandle read = fresh.loadBodies(identity, step, &error);
        require(read != nullptr, error);
        same = same && read->sameMotion(*made[static_cast<std::size_t>(step)]) &&
               read->layout->solids[0]->mesh->positions == made[static_cast<std::size_t>(step)]->layout->solids[0]->mesh->positions;
    }
    check(same, "every frame comes back bit by bit");

    const QImage picture = studio.picture(graph.stack, outputOf(graph.subnet, SimulationOutput::Picture), contextAt(20));
    Studio plain(VulkanContext::shared(nullptr));
    check(sameBits(picture, plain.picture(graph.stack, outputOf(graph.subnet, SimulationOutput::Picture), contextAt(20))), "baked it looks as solved");

    // A damaged file is said, and solved instead.
    QDir folder(studio.store.directory());
    QString path;
    for (const QString& bake : folder.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        path = folder.filePath(bake);
    }
    QFile file(QDir(path).filePath(QStringLiteral("bodies_000012.yosusim")));
    require(file.open(QIODevice::ReadWrite), "the file of a frame");
    const qint64 middle = file.size() - 9;
    file.seek(middle);
    const char broken = static_cast<char>(file.read(1).at(0) ^ 0x55);
    file.seek(middle);
    file.write(&broken, 1);
    file.close();
    check(!fresh.loadBodies(identity, 12, &error) && !error.isEmpty(), "a damaged frame is no frame");
    Studio again(VulkanContext::shared(nullptr));
    again.frames = std::make_unique<SceneFrameSource>(nullptr, VulkanContext::Queue::Graphics, VulkanContext::shared(nullptr), studio.store);
    std::size_t node = 0;
    RigidFrameHandle instead;
    again.frames->simulations().bodies(*graph.recipe(12, &node)->nodes[node].simulation, {}, true, &instead);
    check(instead && instead->sameMotion(*made[12]), "it is solved instead");
    studio.store.remove(identity);
    check(!QDir(path).exists(), "removed, nothing stays behind");
}

struct Seen {
    int pixels = 0;
    double y = 0.0; // of its middle
};
Seen coverageOf(const QImage& image) {
    Seen seen;
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (row[x * 4 + 3] > 0.5F) {
                ++seen.pixels;
                seen.y += y;
            }
        }
    }
    seen.y /= std::max(seen.pixels, 1);
    return seen;
}
double meanOf(const QImage& image, const QImage& where, int channel) {
    double sum = 0.0;
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
        const auto* mask = reinterpret_cast<const float*>(where.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (mask[x * 4 + 3] > 0.5F) {
                sum += row[x * 4 + channel];
                ++count;
            }
        }
    }
    return sum / std::max(count, 1);
}

void testPictures(Studio& studio) {
    Rubble graph(1.0F);
    set(graph.stack, graph.solver, RigidSolverValues::Height, -50.0F);
    const auto shoot = [&](SimulationOutput output, int frame) { return studio.picture(graph.stack, outputOf(graph.subnet, output), contextAt(frame)); };
    const QImage start = shoot(SimulationOutput::Picture, 0);
    const QImage later = shoot(SimulationOutput::Picture, 8);
    const QImage next = shoot(SimulationOutput::Picture, 9);
    const Seen a = coverageOf(start);
    const Seen b = coverageOf(later);
    check(a.pixels > 300 && b.pixels > 300 && b.y > a.y + 5.0, QStringLiteral("it is seen falling: %1 px at %2, then %3").arg(a.pixels).arg(a.y).arg(b.y));
    const QImage motion = shoot(SimulationOutput::Velocity, 8);
    const double said = std::abs(meanOf(motion, later, 1));
    const double went = coverageOf(next).y - b.y;
    check(std::abs(said - went) < 0.25 * went + 0.3, QStringLiteral("the motion layer says %1 px, it went %2").arg(said).arg(went));
    const double deep = mostOf(shoot(SimulationOutput::Deep, 8), 3);
    check(std::abs(deep - 1.0) < 0.01, "deep samples of the bodies are opaque");
    // A cube cut and glued looks as the whole one.
    Rubble whole = graph;
    whole.stack.setEnabled(whole.stack.indexOfNode(whole.fracture), false);
    const QImage uncut = studio.picture(whole.stack, outputOf(whole.subnet, SimulationOutput::Picture), contextAt(0));
    double most = 0.0;
    int differ = 0;
    for (int y = 0; y < uncut.height(); ++y) {
        const auto* p = reinterpret_cast<const float*>(uncut.constScanLine(y));
        const auto* q = reinterpret_cast<const float*>(start.constScanLine(y));
        for (int x = 0; x < uncut.width() * 4; ++x) {
            const double d = std::abs(p[x] - q[x]);
            most = std::max(most, d);
            differ += d > 0.02 ? 1 : 0;
        }
    }
    check(differ < uncut.width(), QStringLiteral("unbroken it shows no cracks: %1 values differ, by %2 at most").arg(differ).arg(most));
    // The colour inside shows once it is in pieces.
    Rubble red;
    const auto reddest = [&](const Rubble& of) {
        const QImage image = studio.picture(of.stack, outputOf(of.subnet, SimulationOutput::Picture), contextAt(40));
        double least = 1e9;
        for (int y = 0; y < image.height(); ++y) {
            const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                least = row[x * 4 + 3] > 0.9F && row[x * 4] > 0.02F ? std::min(least, static_cast<double>(row[x * 4 + 1] / row[x * 4])) : least;
            }
        }
        return least;
    };
    const double before = reddest(red);
    set(red.stack, red.fracture, FractureValues::Own, 1.0F);
    set(red.stack, red.fracture, FractureValues::Color, 1.0F);
    set(red.stack, red.fracture, FractureValues::Color + 1, 0.0F);
    set(red.stack, red.fracture, FractureValues::Color + 2, 0.0F);
    const double after = reddest(red);
    check(before > 0.5 && after < 0.2, QStringLiteral("the inside is red: green over red %1, before %2").arg(after).arg(before));
}

void testDebris(Studio& studio) {
    Rubble graph;
    const int debris = addNode(graph.stack, "simulation.rigidDebris", graph.subnet);
    const int smoke = addNode(graph.stack, "simulation.particleVolumeSource", graph.subnet);
    const int volume = addNode(graph.stack, "simulation.volumeSolver", graph.subnet);
    set(graph.stack, volume, SolverValues::Resolution, 0.0F);
    set(graph.stack, debris, RigidDebrisValues::Life, 5.0F);
    set(graph.stack, debris, RigidDebrisValues::LifeVariation, 0.0F);
    set(graph.stack, debris, RigidDebrisValues::Trigger, 0.0F);
    set(graph.stack, debris, RigidDebrisValues::Impulse, 0.0F);
    set(graph.stack, debris, RigidDebrisValues::Amount, 10.0F);
    require(graph.stack.connect(graph.solver, debris) && graph.stack.connect(debris, graph.output) && graph.stack.connect(debris, smoke, EffectPorts::Second) &&
                graph.stack.connect(smoke, volume) && graph.stack.connect(volume, graph.output, EffectPorts::Second),
            "bodies, debris and smoke in one container");
    std::size_t cracks = 0;
    std::size_t cracksBefore = 0;
    int first = -1;
    SimulationFrame frame;
    for (int step = 0; step <= 30; ++step) {
        const RigidFrameHandle bodies = solved(studio, graph, step, &frame);
        const std::size_t now = static_cast<std::size_t>(std::count_if(bodies->events.begin(), bodies->events.end(), [](const RigidEvent& e) { return e.kind == RigidEvent::Break; }));
        cracksBefore = cracks;
        cracks += now;
        if (first < 0 && now > 0) {
            first = step;
            require(!frame.systems.empty(), "a system for the debris");
            check(std::abs(frame.systems[0].used - static_cast<int>(now * 10)) <= 1, QStringLiteral("ten of each crack: %1 of %2").arg(frame.systems[0].used).arg(now));
            Vec3 low = bodies->events[0].point;
            Vec3 high = low;
            for (const RigidEvent& e : bodies->events) {
                low = {std::min(low.x, e.point.x), std::min(low.y, e.point.y), std::min(low.z, e.point.z)};
                high = {std::max(high.x, e.point.x), std::max(high.y, e.point.y), std::max(high.z, e.point.z)};
            }
            bool near = true;
            for (const ParticleRecord& p : frame.records()) {
                near = near && p.x > low.x - 0.8F && p.x < high.x + 0.8F && p.y > low.y - 0.8F && p.y < high.y + 0.8F && p.z > low.z - 0.8F && p.z < high.z + 0.8F;
            }
            check(near, "they start where it broke");
        } else if (first < 0) {
            check(frame.systems.empty() || frame.systems[0].used == 0, "nothing before");
        }
    }
    check(first > 10 && cracks >= cracksBefore, QStringLiteral("it broke at %1").arg(first));
    check(!frame.volumes[0].bricks.empty(), "the debris smokes");
    check(std::abs(static_cast<double>(frame.systems[0].used) - static_cast<double>(cracks) * 10.0) < 0.02 * static_cast<double>(cracks) * 10.0 + 2.0,
          QStringLiteral("%1 particles of %2 cracks").arg(frame.systems[0].used).arg(cracks));
    check(mostOf(studio.picture(graph.stack, outputOf(graph.subnet, SimulationOutput::Picture), contextAt(30)), 3) > 0.9F, "all of it in one picture");
}

void testSpeed(Studio& studio) {
    Rubble graph;
    set(graph.stack, graph.fracture, FractureValues::Pieces, 5000.0F);
    set(graph.stack, graph.glue, RigidConstraintValues::BreakImpulse, 0.05F);
    const auto shoot = [&](int frame) { return studio.picture(graph.stack, outputOf(graph.subnet, SimulationOutput::Picture), contextAt(frame)); };
    QElapsedTimer timer;
    timer.start();
    shoot(30);
    const double there = static_cast<double>(timer.elapsed());
    timer.restart();
    for (int frame = 31; frame <= 40; ++frame) {
        shoot(frame);
    }
    const double forward = static_cast<double>(timer.elapsed()) / 10.0;
    timer.restart();
    for (int frame = 29; frame >= 20; --frame) {
        shoot(frame);
    }
    std::printf("  5000 pieces: frame 30 after %.0f ms; from the graph to the picture %.1f ms a frame, backwards %.1f\n", there, forward,
                static_cast<double>(timer.elapsed()) / 10.0);
    check(forward < 500.0, "a frame is quick");
    // Frames as large as these go through the memory tiers: all of them comes back.
    const RigidFrameHandle large = solved(studio, graph, 35);
    check(large && large->motions.size() > 2000 && large->yields.size() == large->motions.size() &&
              std::all_of(large->yields.begin(), large->yields.end(), [](const RigidYield& y) { return y.mass >= 0.0F && y.mass < 1.0e6F && y.inertia[0][0] >= 0.0F; }) &&
              std::any_of(large->yields.begin(), large->yields.end(), [](const RigidYield& y) { return y.mass > 0.0F; }),
          "a frame of thousands of bodies comes back whole");
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    testGraph();
    testIdentity();
    QString error;
    if (const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error)) {
        Studio studio(context);
        testSolved(studio);
        testBodies(studio);
        testBake(studio);
        testPictures(studio);
        testDebris(studio);
        testSpeed(studio);
    } else {
        std::printf("no Vulkan device, bodies skipped: %s\n", qPrintable(error));
    }
    return finish("rbd_graph_tests");
}
