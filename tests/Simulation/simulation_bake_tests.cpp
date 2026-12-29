// A simulation as the user works with it: enter the container, add and wire nodes in
// it, name and switch its outputs; bake it in the background with the button, the badge,
// cancel, what an edit does to it, delete; the same name for viewer and export at any
// preview resolution; what an export finds missing.

#include "Support/TestCheck.h"

#include "App/Effects/EffectNodeGraph.h"
#include "App/Effects/EffectsPanel.h"
#include "App/Project/TimelineComposer.h"
#include "App/Simulation/SimulationController.h"
#include "App/Simulation/SimulationPanel.h"
#include "backend/Effects/Stack/SimulationGraph.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QTemporaryDir>

#include <algorithm>

using namespace fxtest;

namespace {

int idAt(const EffectStack& stack, int index) { return stack.instances()[static_cast<std::size_t>(index)].nodeId; }
int inside(const EffectStack& stack, int container, const char* effect) {
    for (const int index : stack.nodesIn(container)) {
        if (stack.instances()[static_cast<std::size_t>(index)].effectId == QLatin1String(effect)) {
            return idAt(stack, index);
        }
    }
    return EffectStack::Unconnected;
}
void doubleClick(EffectNodeGraph& graph, const QPointF& scene) {
    const QPointF at = graph.mapFromScene(scene);
    const auto send = [&](QEvent::Type type, Qt::MouseButtons held) {
        QMouseEvent event(type, at, graph.viewport()->mapToGlobal(at), Qt::LeftButton, held, Qt::NoModifier);
        QApplication::sendEvent(graph.viewport(), &event);
    };
    send(QEvent::MouseButtonPress, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, Qt::NoButton);
    send(QEvent::MouseButtonDblClick, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, Qt::NoButton);
}

void testGraphView() {
    EffectsPanel panel;
    panel.resize(1400, 800);
    ClipTargets targets;
    targets.currentClipId = 1;
    panel.setTargets(targets);
    int changes = 0;
    panel.setChangedHandler([&changes](const EffectStack&) { ++changes; });
    panel.show();
    QApplication::processEvents();
    EffectNodeGraph& graph = *panel.graph();
    const auto status = [&] { return panel.findChild<QLabel*>(QStringLiteral("effectGraphStatus"))->text(); };

    check(panel.addModule(QStringLiteral("simulation.particleForce"), {}) < 0 && !status().isEmpty(), "a force outside of a container is refused, with the reason");
    const int index = panel.addModule(QStringLiteral("simulation.subnet"), {300, 200});
    require(index >= 0 && changes == 1, "the container is added in one step");
    const int subnet = idAt(panel.stack(), index);
    check(graph.nodeCount() == 1, "outside it is one node");
    const QRectF body = graph.nodeBody(subnet);
    const std::vector<EffectStack::Output> outputs = panel.stack().outputsOf(subnet);
    qreal above = body.top();
    bool rows = outputs.size() == 7;
    for (const EffectStack::Output& output : outputs) {
        const QPointF port = graph.portPosition(output.endpoint, true);
        rows = rows && std::abs(port.x() - body.right()) < 0.5 && port.y() > above + 6 && port.y() < body.bottom();
        above = port.y();
    }
    check(rows, "its outputs stand below each other on its right edge");
    const std::vector<QRectF> texts = graph.textAreas(subnet);
    bool apart = true;
    for (std::size_t i = 0; i < texts.size(); ++i) {
        for (std::size_t k = i + 1; k < texts.size(); ++k) {
            apart = apart && !texts[i].intersects(texts[k]);
        }
        apart = apart && body.contains(texts[i]);
    }
    check(apart, "no text of it touches another");

    // From a named output onto a node.
    const int glow = idAt(panel.stack(), panel.addModule(QStringLiteral("stylize.glow"), {900, 200}));
    int endpoint = 0;
    int port = -1;
    const int picture = EffectStack::endpointOf(subnet, static_cast<int>(SimulationOutput::Picture));
    check(graph.snapTarget(picture, true, 0, graph.nodeCentre(glow), &endpoint, &port) && endpoint == glow && port == EffectPorts::Main, "rgba snaps into Glow");
    check(!graph.snapTarget(subnet, true, 0, graph.nodeCentre(glow), &endpoint, &port), "particles do not");
    check(graph.snapTarget(glow, false, EffectPorts::Main, graph.nodeCentre(subnet), &endpoint, &port) && EffectStack::nodeOfEndpoint(endpoint) == subnet && endpoint != subnet,
          "pulled from Glow, the container offers its first picture");
    check(graph.portToolTip(graph.portPosition(picture, true)).contains(QStringLiteral("Picture")) &&
              graph.portToolTip(graph.portPosition(subnet, true)).contains(QStringLiteral("3D")), "each output says what it is");

    // Inside.
    graph.frameAll();
    doubleClick(graph, graph.nodeCentre(subnet));
    check(graph.container() == subnet && graph.nodeCount() == 3, "a double-click enters it");
    check(panel.stack().instances()[static_cast<std::size_t>(index)].enabled, "and does not bypass it");
    auto* leave = panel.findChild<QPushButton*>(QStringLiteral("effectLeaveContainer"));
    check(leave->isVisible(), "a button leads back");
    std::vector<QRectF> bodies;
    for (const int i : panel.stack().nodesIn(subnet)) {
        bodies.push_back(graph.nodeBody(idAt(panel.stack(), i)));
    }
    bodies.push_back(graph.nodeBody(EffectStack::MediaIn));
    bool free = true;
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        for (std::size_t k = i + 1; k < bodies.size(); ++k) {
            free = free && !bodies[i].intersects(bodies[k]);
        }
    }
    check(free, "its nodes do not stand on each other");
    check(graph.nodeBody(EffectStack::MediaOut).isNull(), "there is no Media Out inside");
    check(panel.addModule(QStringLiteral("simulation.subnet"), {}) < 0 && panel.addModule(QStringLiteral("simulation.output"), {}) < 0, "no container and no second output inside");
    const int emitter = inside(panel.stack(), subnet, "simulation.particleEmitter");
    const int output = inside(panel.stack(), subnet, "simulation.output");
    panel.selectNode(panel.stack().indexOfNode(emitter));
    const int force = idAt(panel.stack(), panel.createNode(QStringLiteral("simulation.particleForce"), {600, 400}));
    check(panel.stack().nodesIn(subnet).size() == 4 && panel.stack().sourceOf(force) == emitter, "a new node goes into it, fed by the selected one");

    // Switching an output off takes its port away at once.
    require(panel.editValues(panel.stack().indexOfNode(output), {{0, 0.0F}}), "the switch turns");
    leave->click();
    check(graph.container() == 0 && !leave->isVisible() && panel.selectedIndex() == panel.stack().indexOfNode(subnet), "outside again, the container is selected");
    check(panel.stack().outputsOf(subnet).size() == 6, "one output less");
    graph.openContainer(subnet);
    panel.setStack(EffectStack());
    check(graph.container() == 0, "a graph without it is shown from outside");
}

struct Editor { // a clip with a small simulation, as MainWindow holds it
    VideoExportRequest project;
    int subnet = 0;
    int emitter = 0;

    Editor() {
        project.timeline.clear();
        project.frameRate = FrameRate(25, 1);
        project.timelineSize = QSize(1920, 1080);
        EffectStack stack;
        EffectInstance node = EffectStack::instanceOf(QStringLiteral("simulation.subnet"));
        node.completeValues();
        node.values[SubnetValues::End] = 24.0F;
        node.values[SubnetValues::AutoRebake] = 0.0F; // sim_cache_invalidation_tests
        subnet = idAt(stack, stack.addUnconnected(std::move(node)));
        emitter = inside(stack, subnet, "simulation.particleEmitter");
        require(stack.connect(EffectStack::endpointOf(subnet, static_cast<int>(SimulationOutput::Picture)), EffectStack::MediaOut), "rgba is the picture");
        clipId = project.timeline.addClip("still.png", project.timeline.tracks().front().id, 40, 20);
        project.timeline.setClipEffects(clipId, std::make_shared<const EffectStack>(stack));
        project.totalFrames = 60;
    }
    const TimelineClip* clip() const { return project.timeline.clipById(clipId); }
    void edit(int nodeId, int value, float to) {
        EffectStack stack = *clip()->effects;
        const int index = stack.indexOfNode(nodeId);
        EffectInstance node = stack.instances()[static_cast<std::size_t>(index)];
        node.completeValues();
        node.values[static_cast<std::size_t>(value)] = to;
        stack.setValues(index, node.values);
        project.timeline.setClipEffects(clipId, std::make_shared<const EffectStack>(stack));
    }
    TimelineComposer::Format format() const {
        TimelineComposer::Format format;
        format.rate = project.frameRate;
        format.timelineSize = project.timelineSize;
        return format;
    }
    int clipId = -1;
};

void testIdentityEverywhere() {
    const Editor editor;
    QTemporaryDir directory;
    const SimulationStore store(directory.path());
    const std::uint64_t wanted = SimulationBaker::stateOf(*editor.clip(), editor.subnet, editor.format(), store).identity;
    check(wanted != 0 && SimulationBaker::stateOf(*editor.clip(), editor.emitter, editor.format(), store).identity == 0, "only a container has a name");
    bool same = true;
    for (const int scale : {1, 2, 4}) {
        for (const bool canvas : {false, true}) {
            TimelineComposer::Format format;
            format.rate = editor.project.frameRate;
            format.timelineSize = editor.project.timelineSize;
            format.previewScale = scale;
            format.effectsOnCanvas = canvas;
            const QSize decoded(1919 / scale, 803 / scale);
            const FrameComposition viewer = TimelineComposer::composeForViewer(editor.project.timeline.layersAt(45), 45, 60, {}, decoded, {}, false, format);
            const FrameComposition file = TimelineComposer::compose(editor.project.timeline.layersAt(45), 45, 60, {}, QSize(1280, 720), format);
            for (const FrameComposition* composition : {&viewer, &file}) {
                const auto media = composition->primaryMedia();
                const bool scene = media.size() == 1 && media[0].scene && media[0].scene->nodes[0].simulation;
                same = same && scene && media[0].scene->nodes[0].simulation->identity == wanted &&
                       media[0].scene->nodes[0].simulation->isDraft() == (composition == &viewer) && media[0].scene->nodes[0].simulation->step == 5;
            }
        }
    }
    check(same, "viewer and export ask for the bake by the same name, at every preview resolution; only the viewer has a preview");
}

void testController() {
    Editor editor;
    QTemporaryDir directory;
    SimulationStore store(directory.path());
    SimulationPanel panel;
    panel.show();
    int changed = 0;
    QString message;
    SimulationController::Host host;
    host.timeline = [&]() -> const TimelineModel& { return editor.project.timeline; };
    host.format = [&] { return editor.format(); };
    host.project = [&] { return editor.project; };
    host.projectKey = [] { return QStringLiteral("test.fx"); };
    host.status = [&](const QString& text) { message = text; };
    host.bakesChanged = [&] { ++changed; };
    SimulationController controller(&panel, store, host);
    const auto button = [&](const char* name) { return panel.findChild<QPushButton*>(QLatin1String(name)); };
    const auto badge = [&] { return panel.findChild<QLabel*>(QStringLiteral("simulationBadge"))->text(); };
    const auto wait = [&] {
        QElapsedTimer timer;
        timer.start();
        qint64 longest = 0;
        while (controller.isRunning() && timer.elapsed() < 60000) {
            QElapsedTimer turn;
            turn.start();
            QApplication::processEvents(QEventLoop::AllEvents, 5);
            longest = std::max(longest, turn.elapsed());
        }
        require(!controller.isRunning(), "the bake ends");
        return longest;
    };

    controller.setTarget(-1, -1);
    check(!button("simulationBake")->isEnabled(), "nothing selected: nothing to bake");
    controller.setTarget(editor.clipId, editor.subnet);
    const QString open = badge();
    check(button("simulationBake")->isEnabled() && !button("simulationRemove")->isEnabled(), "it can be baked");
    check(SimulationBaker::unbaked(editor.project, store).all.size() == 1, "the export finds it missing");
    button("simulationBake")->click();
    check(controller.isRunning() && !button("simulationBake")->isEnabled() && button("simulationCancel")->isEnabled(), "it runs in the background");
    const qint64 longest = wait();
    check(message == QStringLiteral("Simulation baked."), message);
    check(longest < 250, QStringLiteral("the window stays responsive: longest turn %1 ms").arg(longest));
    check(badge() == QStringLiteral("Baked / Ready") && button("simulationRemove")->isEnabled() && changed == 1, "the badge says it is ready");
    check(controller.statesIn(editor.clipId) == SimulationController::CacheStates{{editor.subnet, SimulationPanel::Badge::Ready}}, "and so does its node");
    check(SimulationBaker::unbaked(editor.project, store).all.empty(), "the export has what it needs");
    const SimulationStore::Bake first = SimulationBaker::stateOf(*editor.clip(), editor.subnet, editor.format(), store).bake;
    QString error;
    const auto last = store.load(first.identity, 24, &error);
    check(first.last == 24 && last && last->systems.size() == 1 && last->systems[0].used > 1500, QStringLiteral("25 frames with every particle: %1").arg(last ? last->systems[0].used : -1));

    editor.edit(editor.emitter, EmitterValues::Look + ParticleLook::Opacity, 0.2F);
    controller.setTarget(editor.clipId, editor.subnet);
    check(badge() == QStringLiteral("Baked / Ready"), "a look keeps it");
    editor.edit(editor.emitter, EmitterValues::Speed, 4.0F);
    controller.setTarget(editor.clipId, editor.subnet);
    const QString stale = badge();
    check(stale == QStringLiteral("Dirty / Stale") && controller.statesIn(editor.clipId) == SimulationController::CacheStates{{editor.subnet, SimulationPanel::Badge::Stale}},
          "an edit of the simulation takes it out of use at once");

    // Cancelled: nothing of it stays, the older one does.
    button("simulationBake")->click();
    button("simulationCancel")->click();
    wait();
    check(badge() == stale && store.find(first.identity) && QDir(store.directory()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size() == 1, "a cancelled bake leaves nothing");
    // A new one takes the place of the older one.
    button("simulationBake")->click();
    wait();
    check(badge() == QStringLiteral("Baked / Ready") && !store.find(first.identity), "a new bake replaces the older one of the node");
    button("simulationRemove")->click();
    check(badge() == open && QDir(store.directory()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(), "deleted, it is gone from the drive");

    // Before an export.
    editor.edit(editor.subnet, SubnetValues::Unbaked, 1.0F);
    const SimulationBaker::Unbaked missing = SimulationBaker::unbaked(editor.project, store);
    check(missing.all.size() == 1 && missing.automatic.size() == 1, "one that wants to be baked before an export");
    check(controller.readyForExport(editor.project, true, nullptr) && SimulationBaker::unbaked(editor.project, store).all.empty(), "is baked without a question");
    EffectStack loose = *editor.clip()->effects;
    loose.disconnect(EffectStack::MediaOut);
    editor.project.timeline.setClipEffects(editor.clipId, std::make_shared<const EffectStack>(loose));
    editor.edit(editor.emitter, EmitterValues::Speed, 7.0F);
    check(SimulationBaker::unbaked(editor.project, store).all.empty(), "what does not reach Media Out is not asked for");
    // The clip goes while it is shown.
    editor.project.timeline.clear();
    controller.setTarget(editor.clipId, editor.subnet);
    check(!button("simulationBake")->isEnabled(), "a clip that is gone has nothing to bake");
}

} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    testGraphView();
    testIdentityEverywhere();
    QString error;
    if (VulkanContext::shared(&error)) {
        testController();
    } else {
        std::printf("no Vulkan device, bakes skipped: %s\n", qPrintable(error));
    }
    return finish("simulation_bake_tests");
}
