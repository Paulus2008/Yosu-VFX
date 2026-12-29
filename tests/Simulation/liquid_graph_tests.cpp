// Liquids as the user has them: the nodes and what the compiler makes of them, what names a
// bake, solved from the graph with rigid bodies in them, baked and read back, asked for by a
// view that does not wait, exported for other programs, and what is seen: water in front of things, foam, motion, depth,
// deep samples, traced paths.

#if defined(FX_WITH_OPENVDB) && defined(FX_WITH_ALEMBIC)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Alembic/AbcCoreOgawa/All.h>
#include <Alembic/AbcGeom/All.h>
#include <openvdb/openvdb.h>
#include <openvdb/tools/LevelSetMeasure.h>
#endif

#include "SimulationStudio.h"

#include "backend/Scene3D/Graph/SceneParameters.h"
#include "App/Simulation/SimulationBaker.h"

#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QThread>

#include <cmath>
#include <filesystem>
#include <fstream>

using namespace fxtest;
using namespace simstudio;

namespace {

// A basin of 1.6 x 1 x 1 m, the left part of it full: a dam that breaks.
struct Dam {
    EffectStack stack;
    int subnet = 0;
    int output = 0;
    int input = 0;
    int source = 0;
    int solver = 0;
    int surface = 0;
    int white = 0;

    explicit Dam(float separation = 0.02F, float wide = 0.6F, float high = 0.6F) {
        subnet = addNode(stack, "simulation.subnet");
        output = inside(stack, subnet, "simulation.output");
        input = inside(stack, subnet, "simulation.input");
        stack.remove(stack.indexOfNode(inside(stack, subnet, "simulation.particleEmitter")));
        source = addNode(stack, "simulation.liquidSource", subnet);
        solver = addNode(stack, "simulation.liquidSolver", subnet);
        surface = addNode(stack, "simulation.liquidSurface", subnet);
        white = addNode(stack, "simulation.whitewater", subnet);
        const float size[3] = {1.6F, 1.0F, 1.0F};
        const float filled[3] = {wide, high, 1.0F};
        for (int i = 0; i < 3; ++i) {
            set(stack, solver, LiquidSolverValues::Size + i, size[i]);
            set(stack, source, LiquidSourceValues::Size + i, filled[i]);
        }
        set(stack, solver, LiquidSolverValues::Centre + 1, 0.5F);
        set(stack, solver, LiquidSolverValues::Separation, separation);
        set(stack, source, LiquidSourceValues::Position, -0.8F + wide * 0.5F);
        set(stack, source, LiquidSourceValues::Position + 1, high * 0.5F);
        require(stack.connect(source, solver) && stack.connect(solver, surface) && stack.connect(surface, output, EffectPorts::Liquid), "the nodes are wired");
    }
    std::uint64_t identity() const { return simulationAt(stack, subnet, contextAt(0))->identity; }
};

SimulationFrame solved(Studio& studio, const Dam& graph, int step, RigidFrameHandle* bodies = nullptr) {
    std::size_t node = 0;
    const auto recipe = graph.stack.simulationOf(graph.subnet, contextAt(step), &node);
    require(recipe != nullptr, "there is a simulation");
    SimulationFrame frame;
    RigidFrameHandle solids;
    QString error;
    require(studio.frames->simulate(*recipe, node, {}, &frame, bodies ? bodies : &solids, &error), error);
    return frame;
}
std::vector<Vec3> placesOf(const LiquidFrame& liquid) {
    std::vector<Vec3> out;
    const auto n = static_cast<std::size_t>(liquid.particles);
    const auto at = [&liquid](std::size_t word) {
        float value = 0.0F;
        std::memcpy(&value, &liquid.words[word], 4);
        return value;
    };
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(liquid.grid.origin + Vec3{at(i), at(i + n), at(i + 2 * n)} * liquid.grid.voxel);
    }
    return out;
}

void testGraph() {
    Dam graph;
    EffectStack& stack = graph.stack;
    const int force = addNode(stack, "simulation.liquidForce", graph.subnet);
    const int wall = addNode(stack, "simulation.liquidCollision", graph.subnet);
    const int mesh = addNode(stack, "scene3d.mesh");
    set(stack, mesh, SceneValues::MeshSource, 1.0F);
    require(stack.connect(graph.source, force) && stack.connect(force, wall) && stack.connect(wall, graph.solver) && stack.connect(mesh, graph.subnet) &&
                stack.connect(graph.input, wall, EffectPorts::Second),
            "a force and an obstacle");
    auto recipe = simulationAt(stack, graph.subnet, contextAt(5));
    const SimulationMoment& now = *recipe->now;
    const SimulationMoment::Liquid& liquid = now.liquid;
    const auto opAt = [&](std::int32_t row) { return now.rows[static_cast<std::size_t>(row)].op; };
    require(liquid.solver >= 0 && liquid.sources.size() == 1 && liquid.forces.size() == 1 && liquid.colliders.size() == 1 && liquid.surface >= 0, "a row for every node");
    check(opAt(liquid.solver) == SimulationOp::LiquidSolver && opAt(liquid.sources[0]) == SimulationOp::LiquidSource && opAt(liquid.forces[0]) == SimulationOp::LiquidForce &&
              opAt(liquid.colliders[0]) == SimulationOp::LiquidCollision && opAt(liquid.surface) == SimulationOp::LiquidSurface && !liquid.bodies,
          "each where it belongs");
    const auto& geometry = now.rows[static_cast<std::size_t>(liquid.colliders[0])].geometry;
    check(geometry && geometry->nodes.back().op == SceneOp::Mesh, "the mesh arrives at the obstacle");
    check(!stack.connect(graph.solver, graph.output) && !stack.connect(graph.surface, graph.output, EffectPorts::Mask), "a liquid is no particle and no body");

    // Bypassed nodes are not there; without its own node the surface is the usual one.
    stack.setEnabled(stack.indexOfNode(force), false);
    stack.setEnabled(stack.indexOfNode(graph.surface), false);
    recipe = simulationAt(stack, graph.subnet, contextAt(5));
    check(recipe->now->liquid.forces.empty() && recipe->now->liquid.sources.size() == 1, "a bypassed force does nothing, what is above it stays");
    require(recipe->now->liquid.surface >= 0, "a liquid always has a surface");
    check(recipe->now->rows[static_cast<std::size_t>(recipe->now->liquid.surface)].values.size() == static_cast<std::size_t>(LiquidSurfaceValues::Count), "with all its values");

    // Whitewater needs the solver, not its surface.
    require(stack.connect(graph.solver, graph.white) && stack.connect(graph.white, graph.output), "whitewater goes to the particles");
    recipe = simulationAt(stack, graph.subnet, contextAt(5));
    check(recipe->now->systems.size() == 1 && recipe->now->rows[static_cast<std::size_t>(recipe->now->systems[0].emitter)].op == SimulationOp::Whitewater, "it is a system of particles");
    check(stack.sceneOfNode(contextAt(5), graph.subnet) != nullptr, "the 3D view shows it");
    require(stack.disconnect(graph.output, EffectPorts::Liquid), "whitewater alone");
    recipe = simulationAt(stack, graph.subnet, contextAt(5));
    check(recipe->now->liquid.solver >= 0 && recipe->now->liquid.surface < 0 && recipe->now->systems.size() == 1, "alone it still has its liquid, unseen");
}

void testIdentity() {
    Dam graph;
    require(graph.stack.connect(graph.solver, graph.white) && graph.stack.connect(graph.white, graph.output), "whitewater");
    const std::uint64_t base = graph.identity();
    const auto changed = [&](int node, int value, float to) {
        Dam other = graph;
        set(other.stack, node, value, to);
        return other.identity() != base;
    };
    check(!changed(graph.surface, LiquidSurfaceValues::Depth, 9.0F) && !changed(graph.surface, LiquidSurfaceValues::Smoothing, 1.0F) &&
              !changed(graph.white, WhitewaterValues::Look + 1, 0.5F),
          "how it looks names no other bake");
    check(changed(graph.solver, LiquidSolverValues::Viscosity, 3.0F) && changed(graph.source, LiquidSourceValues::Velocity, 1.0F) && changed(graph.white, WhitewaterValues::Amount, 9.0F),
          "what moves it does");
    Dam loaded = graph;
    loaded.stack = EffectStack::fromJson(graph.stack.toJson());
    check(loaded.identity() == base, "saving the project does not");
}

// A block of an RBD solver falls into a basin: the water makes room for it and rises.
void testBodies(Studio& studio) {
    Dam graph(0.02F, 1.6F, 0.4F);
    EffectStack& stack = graph.stack;
    set(stack, graph.solver, LiquidSolverValues::Band, 0.0F);
    const int mesh = addNode(stack, "scene3d.mesh");
    set(stack, mesh, SceneValues::MeshSource, 1.0F);
    set(stack, mesh, SceneValues::UniformScale, 0.4F);
    set(stack, mesh, SceneValues::TranslateY, 0.9F);
    const int object = addNode(stack, "simulation.rigidObject", graph.subnet);
    const int solver = addNode(stack, "simulation.rigidSolver", graph.subnet);
    require(stack.connect(mesh, graph.subnet) && stack.connect(graph.input, object, EffectPorts::Second) && stack.connect(object, solver) &&
                stack.connect(solver, graph.output, EffectPorts::Mask) && stack.connect(solver, graph.solver, EffectPorts::Second),
            "bodies go into the liquid");
    const auto topOf = [](const std::vector<Vec3>& places) { // of most of it
        std::vector<float> heights;
        for (const Vec3& p : places) {
            heights.push_back(p.y);
        }
        std::nth_element(heights.begin(), heights.begin() + static_cast<std::ptrdiff_t>(heights.size() * 97 / 100), heights.end());
        return heights[heights.size() * 97 / 100];
    };
    const std::vector<Vec3> before = placesOf(solved(studio, graph, 2).liquid);
    RigidFrameHandle bodies;
    const std::vector<Vec3> after = placesOf(solved(studio, graph, 60, &bodies).liquid);
    require(bodies && bodies->motions.size() == 1, "there is a block");
    const RigidMotion& block = bodies->motions[0];
    const Mat4 into = inverted(block.place());
    const auto& piece = bodies->layout->solids[0]->pieces[0];
    int inside_ = 0;
    for (const Vec3& p : after) {
        const Vec3 q = transformPoint(into, p);
        constexpr float Skin = 0.02F; // half a voxel
        inside_ += q.x > piece.low.x + Skin && q.y > piece.low.y + Skin && q.z > piece.low.z + Skin && q.x < piece.high.x - Skin && q.y < piece.high.y - Skin && q.z < piece.high.z - Skin;
    }
    const float rose = topOf(after) - topOf(before);
    const float wanted = 0.4F * 0.4F * 0.4F / 1.6F;
    std::printf("  a block at %.2f m in the water: %d of %d particles in it, the water rose %.3f m, its volume makes %.3f\n", static_cast<double>(block.centre.y), inside_,
                static_cast<int>(after.size()), static_cast<double>(rose), static_cast<double>(wanted));
    check(block.centre.y < 0.25F && inside_ < static_cast<int>(after.size()) / 500, "no water in the block");
    check(after.size() > before.size() / 100 * 99, QStringLiteral("none is lost: %1 of %2").arg(after.size()).arg(before.size()));
    check(std::abs(rose - wanted) < 0.02F, "and as much more beside it");
}

void testBake(Studio& studio) {
    Dam graph;
    require(graph.stack.connect(graph.solver, graph.white) && graph.stack.connect(graph.white, graph.output), "whitewater");
    set(graph.stack, graph.white, WhitewaterValues::Amount, 3.0F);
    set(graph.stack, graph.subnet, SubnetValues::End, 12.0F);
    QString error;
    const std::uint64_t identity = graph.identity();
    require(studio.store.begin(identity, &error), error);
    for (int step = 0; step <= 12; ++step) {
        const SimulationFrame frame = solved(studio, graph, step);
        require(!frame.liquid.isEmpty() && studio.store.write(identity, frame, &error), error);
    }
    require(studio.store.finish({identity, 12, QString(), false, 0, false}, &error), error);
    const QImage baked = studio.picture(graph.stack, outputOf(graph.subnet, SimulationOutput::Picture), contextAt(12));
    studio.store.remove(identity);
    Studio plain(VulkanContext::shared(nullptr));
    const QImage live = plain.picture(graph.stack, outputOf(graph.subnet, SimulationOutput::Picture), contextAt(12));
    double apart = 0.0;
    int many = 0;
    for (int y = 0; y < live.height(); ++y) {
        const auto* p = reinterpret_cast<const float*>(live.constScanLine(y));
        const auto* q = reinterpret_cast<const float*>(baked.constScanLine(y));
        for (int x = 0; x < live.width() * 4; ++x) {
            apart = std::max(apart, static_cast<double>(std::abs(p[x] - q[x])));
            many += std::abs(p[x] - q[x]) > 0.02F;
        }
    }
    // A ray at the very edge of a wave may pass on its other side.
    check(mostOf(live, 3) > 0.5F && many < live.width() * live.height() / 1000,
          QStringLiteral("baked it looks as solved: %1 values are apart, by %2 at most").arg(many).arg(apart));
}

// The 3D view asks and never waits; the last surface stays until the next is there.
void testView(const std::shared_ptr<VulkanContext>& context) {
    Studio studio(context);
    std::atomic<int> calls{0};
    studio.frames->setPicturesReady([&calls] { ++calls; });
    const Dam graph(0.015F);
    const auto ask = [&](int frame, SimulationMeshesHandle* out) {
        std::size_t node = 0;
        const auto recipe = graph.stack.simulationOf(graph.subnet, contextAt(frame), &node);
        QElapsedTimer timer;
        timer.start();
        const bool there = studio.frames->simulations().meshes(*recipe->nodes[node].simulation, {}, false, out);
        const double took = static_cast<double>(timer.nsecsElapsed()) * 1e-6;
        return std::pair(there, took);
    };
    SimulationMeshesHandle shown;
    auto [there, worst] = ask(20, &shown);
    check(!there, "it is not there at once");
    QElapsedTimer all;
    all.start();
    while (!there && all.elapsed() < 30000) {
        QThread::msleep(2);
        const auto [now, took] = ask(20, &shown);
        there = now;
        worst = std::max(worst, took);
    }
    std::printf("  the surface of frame 20 is there after %lld ms, the longest question took %.3f ms\n", static_cast<long long>(all.elapsed()), worst);
    require(there && shown && shown->liquid.mesh, "but soon");
    check(shown->step == 20 && shown->liquid.mesh->triangleCount() > 5000, "that of the frame");
    check(worst < 5.0, "nobody waits for it");
    check(calls > 0, "and who draws is told");
    studio.frames->setPicturesReady({});
}

// More cells than any GPU has room for: a preview is coarser and says so, a file is told that
// there is nothing for it.
void testTooLarge(const std::shared_ptr<VulkanContext>& context) {
    Dam graph(0.0009F, 0.05F, 0.05F);
    EffectStack& stack = graph.stack;
    set(stack, graph.subnet, SubnetValues::PreviewVoxels, 0.0F); // as fine as the final one
    set(stack, graph.solver, LiquidSolverValues::Size + 1, 1.6F);
    set(stack, graph.solver, LiquidSolverValues::Size + 2, 1.6F);
    set(stack, graph.source, LiquidSourceValues::Size + 2, 0.05F);
    const int render = addNode(stack, "scene3d.render");
    require(stack.connect(graph.subnet, render) && stack.connect(render, EffectStack::MediaOut), "a picture of it");
    for (const bool draft : {true, false}) {
        Studio studio(context);
        const EffectChain chain = stack.chain(contextAt(0, draft));
        require(chain.media().size() == 1, "one picture");
        QString missing;
        studio.frames->frame(chain.media()[0], {}, &missing);
        const QString said = studio.frames->lastError();
        std::printf("  too large for the GPU, %s: %s\n", draft ? "a preview" : "for a file", qPrintable(draft ? said : missing));
        check(!said.isEmpty(), "it is said");
        check(draft || !missing.isEmpty(), "and a file does not get less than was asked for");
    }
}

double meanOf(const QImage& image, int channel, QRect where) {
    double sum = 0.0;
    for (int y = where.top(); y <= where.bottom(); ++y) {
        const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
        for (int x = where.left(); x <= where.right(); ++x) {
            sum += static_cast<double>(row[x * 4 + channel]);
        }
    }
    return sum / (where.width() * where.height());
}

void testPictures(Studio& studio, const QString& keep) {
    Dam graph(0.015F);
    EffectStack& stack = graph.stack;
    // Before a grey wall, lit, seen from the front.
    const int wall = addNode(stack, "scene3d.mesh");
    set(stack, wall, SceneValues::MeshSource, 2.0F);
    set(stack, wall, SceneValues::RotateX, 90.0F);
    set(stack, wall, SceneValues::TranslateY, 0.5F);
    set(stack, wall, SceneValues::TranslateZ, -1.0F);
    set(stack, wall, SceneValues::UniformScale, 6.0F);
    set(stack, wall, SceneValues::MeshSurface + SceneValues::SurfaceCulling, 2.0F);
    for (int i = 0; i < 3; ++i) {
        set(stack, wall, SceneValues::MeshColor + i, 0.35F);
    }
    const int light = addNode(stack, "scene3d.light");
    set(stack, light, SceneValues::RotateX, -40.0F);
    set(stack, light, SceneValues::LightIntensity, 2.0F);
    const int camera = addNode(stack, "scene3d.camera");
    set(stack, camera, SceneValues::TranslateY, 0.7F);
    set(stack, camera, SceneValues::TranslateZ, 3.0F);
    set(stack, camera, SceneValues::RotateX, -5.0F);
    int last = graph.subnet;
    for (const int part : {wall, light, camera}) {
        const int merge = addNode(stack, "scene3d.merge");
        require(stack.connect(last, merge) && stack.connect(part, merge, EffectPorts::Second), "a scene of all");
        last = merge;
    }
    const int render = addNode(stack, "scene3d.render");
    require(stack.connect(last, render), "a picture of it");
    const auto shoot = [&](int frame, const char* name) {
        if (!keep.isEmpty()) {
            EffectStack large = stack;
            set(large, render, SceneValues::RenderScale, 4.0F);
            const QImage image = studio.picture(large, render, contextAt(frame));
            QImage shown(image.size(), QImage::Format_RGB888);
            for (int y = 0; y < image.height(); ++y) {
                const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
                for (int x = 0; x < image.width(); ++x) {
                    const auto byte = [&](int c) { return static_cast<int>(255.0F * std::pow(std::clamp(row[x * 4 + c], 0.0F, 1.0F), 1.0F / 2.2F)); };
                    shown.setPixelColor(x, y, QColor(byte(0), byte(1), byte(2)));
                }
            }
            shown.save(QDir(keep).filePath(QString::fromLatin1(name)));
        }
        return studio.picture(stack, render, contextAt(frame));
    };
    const QRect full(90, 90, 30, 30); // in the dam
    const QImage wet = shoot(0, "dam0.png");
    set(stack, graph.surface, LiquidSurfaceValues::Depth, 1000.0F);
    const QImage clear = shoot(0, "clear0.png");
    const double red = meanOf(wet, 0, full) / meanOf(clear, 0, full);
    const double blue = meanOf(wet, 2, full) / meanOf(clear, 2, full);
    // The default: 0.45, 0.78, 0.85 after 2 m; it is 1 m deep there.
    check(std::abs(red - std::sqrt(0.45)) < 0.05 && std::abs(blue - std::sqrt(0.85)) < 0.04, QStringLiteral("a metre of water swallows red: %1 and %2 are left").arg(red).arg(blue));
    set(stack, graph.surface, LiquidSurfaceValues::Depth, 2.0F);
    const QImage broken = shoot(12, "dam12.png");
    check(!sameBits(broken, wet), "it moves");
    // Foam makes it brighter than water alone.
    require(stack.connect(graph.solver, graph.white) && stack.connect(graph.white, graph.output), "whitewater");
    const QImage white = shoot(12, "white12.png");
    double brighter = 0.0;
    for (int y = 0; y < white.height(); ++y) {
        const auto* p = reinterpret_cast<const float*>(white.constScanLine(y));
        const auto* q = reinterpret_cast<const float*>(broken.constScanLine(y));
        for (int x = 0; x < white.width(); ++x) {
            brighter += p[x * 4] > q[x * 4] + 0.02F ? 1.0 : 0.0;
        }
    }
    check(brighter > 300.0, QStringLiteral("spray and foam are seen: %1 pixels").arg(brighter));
    stack.disconnect(graph.output);
    require(stack.connect(graph.surface, graph.output, EffectPorts::Liquid), "without whitewater again");
    // The other pictures of the container.
    const auto layer = [&](SimulationOutput output) { return studio.picture(stack, outputOf(graph.subnet, output), contextAt(8)); };
    check(mostOf(layer(SimulationOutput::Velocity), 0) > 0.5F, "its motion is seen");
    check(mostOf(layer(SimulationOutput::Depth), 0) > 0.0F, "so is its depth");
    check(mostOf(layer(SimulationOutput::Deep), 3) > 0.01F, "and there are deep samples");
    // Paths.
    set(stack, render, SceneValues::RenderEngine, 1.0F);
    set(stack, render, SceneValues::RenderEngine + 1, 64.0F);
    const QImage traced = shoot(12, "paths12.png");
    check(mostOf(traced, 3) > 0.99F && meanOf(traced, 1, full) > 0.02, "paths go through it");
}

// Baked as the user does it and written for other programs; read with the libraries they
// use.
void testExport() {
#if defined(FX_WITH_OPENVDB) && defined(FX_WITH_ALEMBIC)
    namespace Geom = Alembic::AbcGeom;
    Dam graph;
    set(graph.stack, graph.subnet, SubnetValues::Start, 3.0F);
    set(graph.stack, graph.subnet, SubnetValues::End, 11.0F);
    require(graph.stack.connect(outputOf(graph.subnet, SimulationOutput::Picture), EffectStack::MediaOut), "a picture of it");
    VideoExportRequest project;
    project.timeline.clear();
    project.frameRate = FrameRate(25, 1);
    project.timelineSize = QSize(640, 360);
    project.totalFrames = 40;
    const int clip = project.timeline.addClip("still.png", project.timeline.tracks().front().id, 0, 40);
    project.timeline.setClipEffects(clip, std::make_shared<const EffectStack>(graph.stack));
    QTemporaryDir directory;
    SimulationStore store(directory.filePath(QStringLiteral("bakes")));
    const SimulationBaker::Target target{clip, graph.subnet};
    std::atomic<bool> cancel{false};
    QString error = SimulationBaker::bake(project, target, QStringLiteral("me"), store, cancel, [](int, int) {});
    require(error.isEmpty(), error);
    TimelineComposer::Format format;
    format.rate = project.frameRate;
    format.timelineSize = project.timelineSize;
    const SimulationStore::Bake bake = SimulationBaker::stateOf(*project.timeline.clipById(clip), graph.subnet, format, store).bake;
    require(bake.last == 8, "nine frames are baked");

    const SimulationBaker::Surfaces surfaces = SimulationBaker::surfacesOf(project, target, store);
    std::vector<SimulationMeshesHandle> made; // what is written
    const SimulationBaker::Surfaces noted = [&](std::int32_t step, QString* why) {
        const SimulationMeshesHandle surface = surfaces(step, why);
        made.push_back(surface);
        return surface;
    };
    const auto write = [&](const QString& name) {
        made.clear();
        QElapsedTimer clock;
        clock.start();
        int told = 0;
        error = SimulationBaker::exportBake(store, bake, noted, directory.filePath(name), {3, 25.0}, cancel, [&told](int done, int) { told = done; });
        require(error.isEmpty() && told == 9 && made.size() == 9, "written: " + error);
        std::printf("  9 frames of %.0f k triangles as %s: %lld ms\n", static_cast<double>(made[8]->liquid.mesh->triangleCount()) / 1000.0, qPrintable(name.right(4)),
                    static_cast<long long>(clock.elapsed()));
    };
    const auto volumeOf = [](const auto& points, const auto& corners, std::size_t count) { // positive: seen counterclockwise from outside
        double sum = 0.0;
        for (std::size_t i = 0; i + 2 < count; i += 3) {
            const auto at = [&](std::size_t c) {
                const auto p = points(static_cast<std::size_t>(corners[i + c]));
                return Vec3{p[0], p[1], p[2]};
            };
            sum += static_cast<double>(dot(at(0), cross(at(1), at(2)))) / 6.0;
        }
        return sum;
    };

    // Alembic, in a folder of any language.
    const QString movie = QStringLiteral("Fl\u00fcssig \u6c34.abc");
    write(movie);
    {
        std::ifstream stream(std::filesystem::path(directory.filePath(movie).toStdU16String()), std::ios::binary);
        const Alembic::Abc::IArchive archive(Alembic::AbcCoreOgawa::ReadArchive(std::vector<std::istream*>{&stream})(std::string()), Alembic::Abc::kWrapExisting);
        const Geom::IPolyMesh mesh(archive.getTop(), "liquid");
        const Geom::IPolyMeshSchema& schema = mesh.getSchema();
        check(schema.getNumSamples() == 9 && schema.getTopologyVariance() == Alembic::AbcGeom::kHeterogeneousTopology, "nine meshes, each of its own");
        check(std::abs(schema.getTimeSampling()->getSampleTime(0) - 3.0 / 25.0) < 1e-9 && std::abs(schema.getTimeSampling()->getSampleTime(8) - 11.0 / 25.0) < 1e-9, "at their times");
        const Geom::IV3fGeomParam v(schema.getArbGeomParams(), "v");
        const Geom::IFloatGeomParam foam(schema.getArbGeomParams(), "foam");
        for (std::size_t i = 0; i < 9; ++i) {
            const MovingMesh& wanted = made[i]->liquid;
            const Alembic::Abc::ISampleSelector at(static_cast<Alembic::Abc::index_t>(i));
            const Geom::IPolyMeshSchema::Sample sample = schema.getValue(at);
            const std::size_t bytes = wanted.mesh->positions.size() * 4;
            const std::size_t points = wanted.mesh->positions.size() / 3;
            require(sample.getPositions()->size() == points && sample.getFaceIndices()->size() == wanted.mesh->indices.size() &&
                        sample.getFaceCounts()->size() == wanted.mesh->indices.size() / 3 && sample.getVelocities() && sample.getVelocities()->size() == points,
                    "all of it is there");
            const auto normals = schema.getNormalsParam().getExpandedValue(at);
            const auto own = v.getExpandedValue(at);
            check(std::memcmp(sample.getPositions()->get(), wanted.mesh->positions.data(), bytes) == 0 &&
                      std::memcmp(sample.getVelocities()->get(), wanted.velocities.data(), bytes) == 0 && std::memcmp(own.getVals()->get(), wanted.velocities.data(), bytes) == 0 &&
                      std::memcmp(normals.getVals()->get(), wanted.mesh->normals.data(), bytes) == 0,
                  "bit by bit");
            check(own.getScope() == Geom::kVertexScope && normals.getScope() == Geom::kVertexScope && foam.getExpandedValue(at).getVals()->size() == points, "a value a point");
            const double volume = volumeOf([&](std::size_t p) { return (*sample.getPositions())[p]; }, sample.getFaceIndices()->get(), sample.getFaceIndices()->size());
            check(volume < -0.3 && volume > -0.4, QStringLiteral("clockwise faces, as Alembic has them: %1").arg(volume));
        }
    }

    // OpenVDB.
    write(QStringLiteral("water.vdb"));
    openvdb::initialize();
    for (const std::size_t i : {std::size_t(0), std::size_t(8)}) {
        openvdb::io::File file(QFile::encodeName(SimulationBaker::fileOf(directory.filePath(QStringLiteral("water.vdb")), 3 + static_cast<int>(i))).toStdString());
        file.open();
        const auto distance = openvdb::gridPtrCast<openvdb::FloatGrid>(file.readGrid("surface"));
        const auto velocity = openvdb::gridPtrCast<openvdb::Vec3SGrid>(file.readGrid("vel"));
        file.close();
        const MeshData& mesh = *made[i]->liquid.mesh;
        const double wanted = volumeOf([&](std::size_t p) { return mesh.positions.data() + p * 3; }, mesh.indices.data(), mesh.indices.size());
        const double volume = openvdb::tools::levelSetVolume(*distance);
        check(distance->getGridClass() == openvdb::GRID_LEVEL_SET && std::abs(volume / wanted - 1.0) < 0.02, QStringLiteral("a level set of as much: %1 for %2").arg(volume).arg(wanted));
        const auto near_ = distance->getConstAccessor();
        const auto fast = velocity->getConstAccessor();
        std::vector<std::pair<float, float>> off; // at the points of the mesh
        for (std::size_t p = 0; p < mesh.positions.size() / 3; p += 97) {
            const float* at = mesh.positions.data() + p * 3;
            const float* speed = made[i]->liquid.velocities.data() + p * 3;
            const openvdb::Coord cell = openvdb::Coord::round(distance->worldToIndex(openvdb::Vec3d(at[0], at[1], at[2])));
            off.emplace_back(std::abs(near_.getValue(cell)), (fast.getValue(cell) - openvdb::Vec3s(speed[0], speed[1], speed[2])).length());
        }
        const float farthest = std::max_element(off.begin(), off.end())->first;
        std::sort(off.begin(), off.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
        std::printf("  frame %d: %.4f of %.4f m3, a point of the mesh at %.1f mm of the level set at most, velocities off by %.3f m/s (95 %%)\n", 3 + static_cast<int>(i), volume, wanted,
                    static_cast<double>(farthest) * 1000.0, static_cast<double>(off[off.size() * 95 / 100].second));
        const double corner = distance->voxelSize()[0] * std::sqrt(0.75); // from the middle of a cell
        check(static_cast<double>(farthest) < corner && off[off.size() * 95 / 100].second < 0.25F, "where the mesh is and as fast");
    }

    // Cancelled, and nowhere to write.
    int steps = 0;
    error = SimulationBaker::exportBake(store, bake, surfaces, directory.filePath(QStringLiteral("half.abc")), {}, cancel, [&](int, int) { cancel = ++steps == 2; });
    check(error.isEmpty() && steps == 2 && QDir(directory.path()).entryList({QStringLiteral("half*")}).isEmpty(), "cancelled, nothing is left of it");
    cancel = false;
    check(!SimulationBaker::exportBake(store, bake, surfaces, directory.filePath(QStringLiteral("no/such/a.abc")), {}, cancel, [](int, int) {}).isEmpty(), "nowhere to write, and it says so");
#endif
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    testGraph();
    testIdentity();
    QString error;
    if (const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error)) {
        Studio studio(context);
        testBodies(studio);
        testBake(studio);
        testView(context);
        testTooLarge(context);
        testExport();
        testPictures(studio, argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString()); // a folder to look at them
    } else {
        std::printf("no Vulkan device, the liquid is skipped: %s\n", qPrintable(error));
    }
    return finish("liquid_graph_tests");
}
