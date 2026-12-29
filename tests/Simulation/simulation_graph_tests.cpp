// Simulation Subnets in the graph: the container and what lies in it, its outputs, what
// a wire may do, undo-able edits, projects, what names a bake and what does not, what
// the compiler makes of it, 3D tracks; and from the node to the pixel on the GPU, with
// a bake.

#include "SimulationStudio.h"

#include "backend/Deep/DeepRecipe.h"
#include "backend/RenderCore/Scene3D/HalfFloat.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Simulation/SimulationStore.h"
#include "backend/Tracking/Camera/CameraTrackData.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace fxtest;
using namespace simstudio;

namespace {

struct Smoke { // a container with particles and a volume
    EffectStack stack;
    int subnet = 0;
    int emitter = 0;
    int output = 0;
    int solver = 0;
    int source = 0;
    Smoke() {
        subnet = addNode(stack, "simulation.subnet");
        emitter = inside(stack, subnet, "simulation.particleEmitter");
        output = inside(stack, subnet, "simulation.output");
        solver = addNode(stack, "simulation.volumeSolver", subnet);
        source = addNode(stack, "simulation.volumeSource", subnet);
        require(stack.connect(source, solver) && stack.connect(solver, output, EffectPorts::Second), "the volume is wired");
    }
};

void testContainer() {
    EffectStack stack;
    const int glow = addNode(stack, "stylize.glow");
    const int subnet = addNode(stack, "simulation.subnet");
    check(stack.nodesIn(0).size() == 2 && stack.nodesIn(subnet).size() == 3, "a new container holds an input, an output and an emitter");
    const int output = inside(stack, subnet, "simulation.output");
    const int emitter = inside(stack, subnet, "simulation.particleEmitter");
    check(stack.sourceOf(output) == emitter, "which are wired");
    std::vector<EffectStack::Output> outputs = stack.outputsOf(subnet);
    check(outputs.size() == 7 && outputs.front().endpoint == subnet && outputs.front().stream == EffectStream::Scene, "particles: seven outputs, no volume");
    check(!stack.canConnect(outputOf(subnet, SimulationOutput::Volume), glow), "no wire from an output that is not there");

    check(!stack.connect(emitter, glow) && !stack.connect(glow, output), "no wire crosses its border");
    check(stack.connect(outputOf(subnet, SimulationOutput::Picture), glow), "its picture goes into a 2D node");
    check(stack.connect(glow, EffectStack::MediaOut) && stack.isConnected(), "and on to Media Out");
    check(!stack.canConnect(outputOf(subnet, SimulationOutput::Particles), glow), "its particles are no picture");
    const int render = addNode(stack, "scene3d.render");
    const int merge = addNode(stack, "scene3d.merge");
    const int deep = addNode(stack, "deep.merge");
    const int shuffle = addNode(stack, "composite.shuffle");
    check(stack.connect(subnet, merge) && stack.connect(merge, render) && stack.connect(outputOf(subnet, SimulationOutput::Deep), deep) &&
              stack.connect(outputOf(subnet, SimulationOutput::Depth), shuffle) &&
              stack.connect(outputOf(subnet, SimulationOutput::Alpha), glow, EffectPorts::Mask),
          "scene, deep, depth and mask go where they belong");
    check(!stack.connect(render, subnet) && !stack.connect(merge, subnet), "no loop through a container");
    const std::vector<int> rendered = stack.renderedNodes();
    const auto isRendered = [&](int node) { return std::find(rendered.begin(), rendered.end(), stack.indexOfNode(node)) != rendered.end(); };
    check(isRendered(subnet) && isRendered(output) && isRendered(emitter) && !isRendered(render), "what is inside counts as rendered");
    check(stack.isTimeDependent(), "it moves");

    // Without a wire inside the output goes, and what hangs on it shows nothing.
    EffectStack open = stack;
    open.disconnect(output);
    check(open.outputsOf(subnet).empty() && !open.isConnected(), "nothing in it: no outputs, no picture");
    set(open, output, 1, 0.0F);
    open.connect(emitter, output);
    check(open.outputsOf(subnet).size() == 6, "a switched off output is gone");

    // Copies and files.
    EffectStack pasted;
    addNode(pasted, "blur.gaussian");
    pasted.addNodes(stack);
    int copy = 0;
    for (const EffectInstance& node : pasted.instances()) {
        copy = node.effectId == QLatin1String("simulation.subnet") ? node.nodeId : copy;
    }
    check(copy > 0 && pasted.nodesIn(copy).size() == 3 && pasted.outputsOf(copy).size() == 7, "a copy keeps its contents");
    bool rewired = false;
    for (const EffectInstance& node : pasted.instances()) {
        rewired = rewired || (node.effectId == QLatin1String("stylize.glow") && node.input == outputOf(copy, SimulationOutput::Picture));
    }
    check(rewired, "and the output a wire came from");
    const EffectStack loaded = EffectStack::fromJson(stack.toJson());
    check(loaded == stack, "a project brings all of it back");
    QJsonArray broken = stack.toJson();
    for (qsizetype i = 0; i < broken.size(); ++i) {
        QJsonObject node = broken[i].toObject();
        if (node.value(QStringLiteral("id")).toString() == QLatin1String("simulation.particleEmitter")) {
            node.insert(QStringLiteral("container"), 999);
            broken[i] = node;
        }
    }
    const EffectStack mended = EffectStack::fromJson(broken);
    check(mended.indexOfNode(emitter) < 0 && mended.outputsOf(subnet).empty(), "a node of a lost container is dropped, its wires open");

    // Removing.
    EffectStack removed = stack;
    removed.remove(removed.indexOfNode(subnet));
    check(removed.nodesIn(subnet).empty() && removed.sourceOf(glow) == EffectStack::Unconnected && removed.size() == stack.size() - 4,
          "a container goes with its contents, wires to it open");
    const int force = addNode(stack, "simulation.particleForce", subnet);
    stack.connect(emitter, force);
    stack.connect(force, output);
    stack.remove(stack.indexOfNode(force));
    check(stack.sourceOf(output) == emitter, "a force that goes leaves its stream");
    // From the library, on the picture path.
    EffectStack appended;
    appended.append(QStringLiteral("blur.gaussian"));
    appended.append(QStringLiteral("simulation.subnet"));
    check(appended.renderPath().size() == 1 && appended.isConnected(), "it never cuts the picture path");
}

void testIdentity() {
    const Smoke smoke;
    const auto identity = [&](const EffectStack& stack, const EffectContext& context) {
        return SimulationGraph::identityOf(stack, smoke.subnet, context);
    };
    const std::uint64_t base = identity(smoke.stack, contextAt(10));
    EffectContext other = contextAt(55, true);
    other.pictureSize = QSize(1920, 1080);
    other.pixelScale = 0.5F;
    other.totalFrames = 7;
    check(identity(smoke.stack, other) == base, "frame, draft and size of the picture do not name another bake");
    check(identity(EffectStack::fromJson(smoke.stack.toJson()), contextAt(10)) == base, "nor does saving the project");
    const auto changed = [&](int node, int value, float to) {
        EffectStack stack = smoke.stack;
        set(stack, node, value, to);
        return identity(stack, contextAt(10)) != base;
    };
    check(!changed(smoke.emitter, EmitterValues::Look + ParticleLook::Opacity, 0.1F) && !changed(smoke.emitter, EmitterValues::Look + ParticleLook::Kind, 2.0F) &&
              !changed(smoke.solver, SolverValues::Look + VolumeLook::Thickness, 1.0F) && !changed(smoke.subnet, SubnetValues::PreviewVoxels, 0.0F) &&
              !changed(smoke.output, 0, 0.0F),
          "looks and previews keep it");
    check(changed(smoke.emitter, EmitterValues::Rate, 10.0F) && changed(smoke.emitter, EmitterValues::Seed, 7.0F) &&
              changed(smoke.solver, SolverValues::Resolution, 0.0F) && changed(smoke.source, SourceValues::Density, 1.0F) &&
              changed(smoke.subnet, SubnetValues::End, 50.0F) && changed(smoke.subnet, SubnetValues::Substeps, 3.0F),
          "every number of the simulation changes it");
    EffectStack edited = smoke.stack;
    const int moved = edited.indexOfNode(smoke.emitter);
    edited.setPosition(moved, 500.0F, 500.0F);
    check(identity(edited, contextAt(10)) == base, "moving a node does not");
    edited.toggleKey(moved, EmitterValues::Rate, 5);
    edited.editValue(moved, EmitterValues::Rate, 9.0F, 20, true);
    const std::uint64_t keyed = identity(edited, contextAt(10));
    check(keyed != base && identity(edited, contextAt(80)) == keyed, "keys count, the frame looked at does not");
    edited = smoke.stack;
    edited.setEnabled(moved, false);
    check(identity(edited, contextAt(10)) != base, "a bypass counts");
    edited = smoke.stack;
    const int loose = addNode(edited, "simulation.particleForce", smoke.subnet);
    check(identity(edited, contextAt(10)) == base, "a node wired to nothing does not count");
    edited.connect(smoke.emitter, loose);
    edited.connect(loose, smoke.output);
    check(identity(edited, contextAt(10)) != base, "wired it does");
    // What comes in from outside.
    edited = smoke.stack;
    const int mesh = addNode(edited, "scene3d.mesh");
    edited.connect(mesh, smoke.subnet);
    const std::uint64_t fed = identity(edited, contextAt(10));
    set(edited, mesh, 0, 1.0F);
    check(fed != base && identity(edited, contextAt(10)) != fed, "the scene wired into the container counts");
    EffectContext clip = contextAt(10);
    clip.rate = FrameRate(30000, 1001);
    check(identity(smoke.stack, clip) != base, "the frame rate counts");
}

void testCompiler() {
    Smoke smoke;
    const int gravity = addNode(smoke.stack, "simulation.particleForce", smoke.subnet);
    const int floor = addNode(smoke.stack, "simulation.particleCollision", smoke.subnet);
    const int drag = addNode(smoke.stack, "simulation.particleForce", smoke.subnet);
    const int second = addNode(smoke.stack, "simulation.particleEmitter", smoke.subnet);
    const int merge = addNode(smoke.stack, "simulation.particleMerge", smoke.subnet);
    set(smoke.stack, drag, ForceValues::Kind, 5.0F);
    // emitter -> gravity -> floor -> merge -> drag -> output; second -> merge
    require(smoke.stack.connect(smoke.emitter, gravity) && smoke.stack.connect(gravity, floor) && smoke.stack.connect(floor, merge) &&
                smoke.stack.connect(second, merge, EffectPorts::Second) && smoke.stack.connect(merge, drag) && smoke.stack.connect(drag, smoke.output),
            "a chain of forces");
    std::shared_ptr<const SimulationRecipe> recipe = simulationAt(smoke.stack, smoke.subnet, contextAt(30));
    require(recipe != nullptr, "there is a simulation");
    const SimulationMoment& now = *recipe->now;
    check(now.systems.size() == 2 && now.systems[0].forces.size() == 2 && now.systems[0].colliders.size() == 1 && now.systems[1].forces.size() == 1,
          "each emitter with what acts on it");
    check(now.rows[static_cast<std::size_t>(now.systems[0].forces[0])].values[ForceValues::Kind] == 0.0F &&
              now.systems[0].forces[1] == now.systems[1].forces[0],
          "in the order of the wires, a shared force once");
    check(now.volumes.size() == 1 && now.volumes[0].solver >= 0 && now.volumes[0].sources.size() == 1, "the solver and its source");
    check(recipe->step == 30 && recipe->last == 120 && recipe->framesPerSecond == 25.0 && !recipe->isDraft(), "the frame wanted, the final counts");
    check(simulationAt(smoke.stack, smoke.subnet, contextAt(-5))->step == -1 && simulationAt(smoke.stack, smoke.subnet, contextAt(500))->step == 120,
          "nothing before the start, held after the end");
    const auto draft = simulationAt(smoke.stack, smoke.subnet, contextAt(30, true));
    check(draft->isDraft() && draft->particleShare == 4 && draft->voxelShare == 2 && draft->identity == recipe->identity, "a preview has less of the same");
    smoke.stack.setEnabled(smoke.stack.indexOfNode(gravity), false);
    check(simulationAt(smoke.stack, smoke.subnet, contextAt(30))->now->systems[0].forces.size() == 1, "a bypassed force lets them through");
    smoke.stack.setEnabled(smoke.stack.indexOfNode(second), false);
    check(simulationAt(smoke.stack, smoke.subnet, contextAt(30))->now->systems.size() == 1, "a bypassed emitter sends none");

    // The timeline stands on its own and knows every frame.
    const int emitter = smoke.stack.indexOfNode(smoke.emitter);
    smoke.stack.toggleKey(emitter, EmitterValues::Rate, 0);
    smoke.stack.editValue(emitter, EmitterValues::Rate, 100.0F, 0, true);
    smoke.stack.editValue(emitter, EmitterValues::Rate, 200.0F, 10, true);
    recipe = simulationAt(smoke.stack, smoke.subnet, contextAt(30));
    smoke.stack = EffectStack();
    const auto rateAt = [&](std::int64_t frame) {
        const SimulationMoment moment = recipe->timeline->at(frame);
        return moment.rows[static_cast<std::size_t>(moment.systems[0].emitter)].values[EmitterValues::Rate];
    };
    check(rateAt(0) == 100.0F && rateAt(10) == 200.0F && rateAt(5) > 100.0F && rateAt(5) < 200.0F, "keys at every frame, after the graph is gone");
}

void testScene() {
    // Geometry from outside through Sim Input.
    Smoke smoke;
    const int mesh = addNode(smoke.stack, "scene3d.mesh");
    const int input = inside(smoke.stack, smoke.subnet, "simulation.input");
    require(smoke.stack.connect(input, smoke.emitter, EffectPorts::Second), "the scene of the container is geometry inside");
    check(simulationAt(smoke.stack, smoke.subnet, contextAt(0))->now->rows[0].geometry == nullptr, "nothing wired outside: none");
    require(smoke.stack.connect(mesh, smoke.subnet), "a mesh goes into the container");
    const auto now = simulationAt(smoke.stack, smoke.subnet, contextAt(0))->now;
    const auto& geometry = now->rows[static_cast<std::size_t>(now->systems[0].emitter)].geometry;
    check(geometry && geometry->nodes.back().op == SceneOp::Mesh, "the mesh arrives at the emitter");

    // Out: rows of the scene of a Render 3D.
    const int render = addNode(smoke.stack, "scene3d.render");
    const int merge = addNode(smoke.stack, "scene3d.merge");
    require(smoke.stack.connect(smoke.subnet, merge) && smoke.stack.connect(outputOf(smoke.subnet, SimulationOutput::Volume), merge, EffectPorts::Second) &&
                smoke.stack.connect(merge, render) && smoke.stack.connect(render, EffectStack::MediaOut),
            "both outputs go into a scene");
    const std::shared_ptr<const SceneRecipe> scene = smoke.stack.sceneAtOutput(contextAt(12));
    require(scene != nullptr, "there is a scene");
    int particles = 0;
    int volumes = 0;
    for (const SceneRecipeNode& node : scene->nodes) {
        particles += node.op == SceneOp::Simulation && node.particles ? 1 : 0;
        volumes += node.op == SceneOp::Simulation && node.volume ? 1 : 0;
    }
    check(particles == 1 && volumes == 1, "one row for the particles, one for the volume");
    check(smoke.stack.sceneAtOutput(contextAt(13))->hash != scene->hash, "another frame is another scene");
    check(smoke.stack.sceneOfNode(contextAt(12), smoke.subnet) != nullptr, "the 3D view shows its particles");
    bool complete = false;
    const EffectChain chain = smoke.stack.chain(contextAt(12), &complete);
    check(complete && chain.media().size() == 1 && chain.media()[0].scene, "the 2D chain gets one picture");
}

void testTrack() {
    // A tracked object moves an emitter, by its own tracker or that of the container.
    Smoke smoke;
    const auto placed = [&](qint64 frame) {
        const auto now = simulationAt(smoke.stack, smoke.subnet, contextAt(frame))->now;
        return transformPoint(now->rows[static_cast<std::size_t>(now->systems[0].emitter)].placement, {});
    };
    check(placed(0) == Vec3{}, "without a track it stays");
    auto analysis = std::make_shared<CameraTrackAnalysis>();
    for (int frame = 0; frame < 3; ++frame) {
        CameraTrackFrame solved;
        solved.frame = frame;
        solved.position = {static_cast<double>(frame), 0.0, 0.0};
        solved.flags = CameraTrackFlags::Solved;
        analysis->solve.frames.push_back(solved);
    }
    const int tracker = addNode(smoke.stack, "scene3d.objectTracker");
    smoke.stack.setCameraTrack(smoke.stack.indexOfNode(tracker), analysis);
    require(smoke.stack.connect(tracker, smoke.subnet, EffectPorts::Motion), "a 3D track goes into the container");
    const Vec3 first = placed(0);
    const Vec3 last = placed(2);
    check(std::abs(length(last - first) - 2.0F) < 1e-4F, QStringLiteral("it follows the track: %1 m").arg(length(last - first)));
    const int own = addNode(smoke.stack, "scene3d.objectTracker", smoke.subnet);
    require(smoke.stack.connect(own, smoke.emitter, EffectPorts::Motion), "and one into the emitter");
    check(placed(2) == Vec3{}, "its own tracker decides, solved or not");
}

void measure() { // printed, not judged: this happens for every frame shown
    const Smoke smoke;
    EffectStack stack = smoke.stack;
    stack.connect(outputOf(smoke.subnet, SimulationOutput::Picture), EffectStack::MediaOut);
    QElapsedTimer timer;
    timer.start();
    constexpr int Rounds = 200;
    for (int i = 0; i < Rounds; ++i) {
        SimulationGraph::identityOf(stack, smoke.subnet, contextAt(i));
    }
    const double name = static_cast<double>(timer.nsecsElapsed()) / Rounds / 1000.0;
    timer.restart();
    for (int i = 0; i < Rounds; ++i) {
        stack.chain(contextAt(i));
    }
    std::printf("  a frame of the graph: %.0f us, of which its name %.0f us\n", static_cast<double>(timer.nsecsElapsed()) / Rounds / 1000.0, name);
}

void testPixels(const std::shared_ptr<VulkanContext>& context) {
    Studio studio(context);
    Smoke smoke;
    set(smoke.stack, smoke.solver, SolverValues::Resolution, 0.0F);
    set(smoke.stack, smoke.subnet, SubnetValues::End, 12.0F);
    const auto shoot = [&](SimulationOutput output, const EffectContext& at) { return studio.picture(smoke.stack, outputOf(smoke.subnet, output), at); };
    const QImage draft = shoot(SimulationOutput::Picture, contextAt(12, true));
    const QImage final = shoot(SimulationOutput::Picture, contextAt(12));
    check(mostOf(draft, 3) > 0.2F && mostOf(final, 3) > 0.2F, "smoke and sparks are seen, in the preview and at full count");
    check(!sameBits(draft, final), "the preview is another simulation");
    check(mostOf(shoot(SimulationOutput::Picture, contextAt(-1)), 3) == 0.0F, "nothing before it starts");
    const float farthest = mostOf(shoot(SimulationOutput::Depth, contextAt(12)), 0);
    check(farthest > 2.0F && farthest < 8.0F, QStringLiteral("depth in metres: %1").arg(farthest));
    check(mostOf(shoot(SimulationOutput::Normal, contextAt(12)), 3) == 1.0F && mostOf(shoot(SimulationOutput::Velocity, contextAt(12)), 3) == 1.0F,
          "normals and velocities");
    check(std::abs(mostOf(shoot(SimulationOutput::Deep, contextAt(12)), 3) - mostOf(final, 3)) < 0.05F, "the deep stream as a camera sees it");

    // A bake, as the application makes it.
    std::vector<std::uint64_t> identities;
    QString error;
    for (int step = 0; step <= 12; ++step) {
        std::size_t node = 0;
        const auto recipe = smoke.stack.simulationOf(smoke.subnet, contextAt(step), &node);
        const std::uint64_t identity = recipe->nodes[node].simulation->identity;
        identities.push_back(identity);
        SimulationFrame frame;
        RigidFrameHandle bodies;
        require(step > 0 || studio.store.begin(identity, &error), error);
        require(studio.frames->simulate(*recipe, node, {}, &frame, &bodies, &error), error);
        require(frame.step == step && studio.store.write(identity, frame, &error), error);
    }
    check(std::all_of(identities.begin(), identities.end(), [&](std::uint64_t i) { return i == identities[0]; }), "one name for all frames");
    require(studio.store.finish({identities[0], 12, QString()}, &error), error);
    check(sameBits(shoot(SimulationOutput::Picture, contextAt(12, true)), final), "baked, the viewer shows the final one, bit by bit");
    check(sameBits(shoot(SimulationOutput::Picture, contextAt(12)), final), "and so does the export");
    set(smoke.stack, smoke.emitter, EmitterValues::Rate, 500.0F);
    check(!sameBits(shoot(SimulationOutput::Picture, contextAt(12, true)), final), "an edit takes the bake out of use");
    set(smoke.stack, smoke.emitter, EmitterValues::Rate, 2000.0F);
    check(sameBits(shoot(SimulationOutput::Picture, contextAt(12, true)), final), "taken back, it is valid again");
}

// A box full of smoke, drawn: its sides are not to be seen in the picture.
void testSoftSides(const std::shared_ptr<VulkanContext>& context) {
    Studio studio(context);
    Smoke smoke;
    for (const auto& [index, value] : {std::pair<int, float>{SolverValues::Resolution, 0.0F}, {SolverValues::Expand, 0.0F}, {SolverValues::Floor, 0.0F}, {SolverValues::Buoyancy, 0.0F},
                                       {SolverValues::Turbulence, 0.0F}, {SolverValues::Dissipation, 0.0F}}) {
        set(smoke.stack, smoke.solver, index, value);
    }
    for (int axis = 0; axis < 3; ++axis) {
        set(smoke.stack, smoke.source, SourceValues::Size + axis, 50.0F);
    }
    set(smoke.stack, smoke.source, SourceValues::Density, 2.0F);
    set(smoke.stack, smoke.source, SourceValues::Noise, 0.0F);
    set(smoke.stack, smoke.emitter, EmitterValues::Rate, 0.0F);
    const QImage image = studio.picture(smoke.stack, outputOf(smoke.subnet, SimulationOutput::Picture), contextAt(12));
    float jump = 0.0F;
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
        for (int x = 1; x < image.width(); ++x) {
            jump = std::max(jump, std::abs(row[x * 4 + 3] - row[x * 4 - 1]));
        }
    }
    check(mostOf(image, 3) > 0.5F && jump < 0.2F * mostOf(image, 3), QStringLiteral("the box of smoke has no edge: a step of %1 of %2").arg(jump).arg(mostOf(image, 3)));
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    testContainer();
    testIdentity();
    testCompiler();
    testScene();
    testTrack();
    measure();
    QString error;
    if (const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error)) {
        testPixels(context);
        testSoftSides(context);
    } else {
        std::printf("no Vulkan device, pictures skipped: %s\n", qPrintable(error));
    }
    return finish("simulation_graph_tests");
}
