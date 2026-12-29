// When a baked simulation is no longer what the project says: files changed on the drive,
// frame rate, size of the timeline, speed of the clip, numbers of the graph. Each makes
// the bake stale at once and has it baked again by itself from the first frame, unless
// that is switched off, cancelled or the cache is frozen.

#include "Support/TestCheck.h"

#include "App/Simulation/SimulationController.h"
#include "backend/Effects/Stack/SimulationGraph.h"
#include "backend/Files/FileStamps.h"
#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>

#include <algorithm>

using namespace fxtest;

namespace {

using Badge = SimulationPanel::Badge;

void writeFile(const QString& path, const QByteArray& content) {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(content) == content.size(), path);
}
// As if it had been saved again `seconds` later.
void touch(const QString& path, int seconds) {
    QFile file(path);
    require(file.open(QIODevice::ReadWrite), path);
    require(file.setFileTime(QFileInfo(path).lastModified().addSecs(seconds), QFileDevice::FileModificationTime), "the time of a file can be set");
}
QByteArray triangle(float size) {
    return QStringLiteral("v 0 0 0\nv %1 0 0\nv 0 %1 0\nf 1 2 3\n").arg(size).toUtf8();
}

int idAt(const EffectStack& stack, int index) { return stack.instances()[static_cast<std::size_t>(index)].nodeId; }

// A clip whose particles come from the surface of a file.
struct Editor {
    QTemporaryDir files;
    VideoExportRequest project;
    QString mesh;
    int clipId = -1;
    int subnet = 0;
    int emitter = 0;
    int geometry = 0;

    Editor() {
        mesh = files.filePath(QStringLiteral("emitter.obj"));
        writeFile(mesh, triangle(1.0F));
        project.timeline.clear();
        project.frameRate = FrameRate(25, 1);
        project.timelineSize = QSize(640, 360);
        EffectStack stack;
        EffectInstance node = EffectStack::instanceOf(QStringLiteral("simulation.subnet"));
        node.completeValues();
        node.values[SubnetValues::End] = 9.0F;
        subnet = idAt(stack, stack.addUnconnected(std::move(node)));
        for (const int index : stack.nodesIn(subnet)) {
            emitter = SimulationGraph::opOf(stack, idAt(stack, index)) == SimulationOp::Emitter ? idAt(stack, index) : emitter;
        }
        geometry = idAt(stack, stack.addUnconnected(EffectStack::instanceOf(QStringLiteral("scene3d.mesh"))));
        require(stack.setText(stack.indexOfNode(geometry), mesh), "the mesh reads the file");
        int input = 0;
        for (const int index : stack.nodesIn(subnet)) {
            input = SimulationGraph::opOf(stack, idAt(stack, index)) == SimulationOp::Input ? idAt(stack, index) : input;
        }
        require(stack.connect(geometry, subnet) && stack.connect(input, emitter, EffectPorts::Second), "the geometry reaches the emitter through the container");
        require(stack.connect(EffectStack::endpointOf(subnet, static_cast<int>(SimulationOutput::Picture)), EffectStack::MediaOut), "rgba is the picture");
        clipId = project.timeline.addClip("clip.mov", project.timeline.tracks().front().id, 0, 40);
        std::vector<TimelineClip> clips = project.timeline.clips();
        clips.front().sourceFrameCount = 100; // known: it can play backwards
        clips.front().sourceRate = FrameRate(25, 1);
        project.timeline = TimelineModel::of(std::move(clips), project.timeline.tracks());
        put(stack);
        edit(emitter, EmitterValues::Shape, static_cast<float>(EmitterShape::Surface));
        edit(geometry, SceneValues::MeshSource, 0.0F); // the file
        project.totalFrames = 60;
    }
    const TimelineClip* clip() const { return project.timeline.clipById(clipId); }
    void put(const EffectStack& stack) { project.timeline.setClipEffects(clipId, std::make_shared<const EffectStack>(stack)); }
    void edit(int nodeId, int value, float to) {
        EffectStack stack = *clip()->effects;
        const int index = stack.indexOfNode(nodeId);
        EffectInstance node = stack.instances()[static_cast<std::size_t>(index)];
        node.completeValues();
        node.values[static_cast<std::size_t>(value)] = to;
        stack.setValues(index, node.values);
        put(stack);
    }
    TimelineComposer::Format format() const {
        TimelineComposer::Format format;
        format.rate = project.frameRate;
        format.timelineSize = project.timelineSize;
        return format;
    }
};

void testStamps() {
    QTemporaryDir directory;
    const QString a = directory.filePath(QStringLiteral("a.obj"));
    writeFile(a, "one");
    FileStamps stamps;
    const std::uint64_t first = stamps.of(a);
    check(first != 0 && stamps.of(a) == first, "a file keeps its stamp");
    touch(a, 60);
    stamps.refresh();
    const std::uint64_t later = stamps.of(a);
    check(later != first && stamps.revision() == 1, "saved again it has another one");
    const QDateTime time = QFileInfo(a).lastModified();
    writeFile(a, "three");
    {
        QFile file(a);
        require(file.open(QIODevice::ReadWrite) && file.setFileTime(time, QFileDevice::FileModificationTime), "same time");
    }
    stamps.refresh();
    check(stamps.of(a) != later, "another size at the same time counts as well");
    const std::uint64_t there = stamps.of(a);
    QFile::remove(a);
    stamps.refresh();
    check(stamps.of(a) != there && stamps.of(a) != 0, "so does a file that is gone");
    check(stamps.of(QString()) == 0 && stamps.of(directory.filePath(QStringLiteral("never.obj"))) != 0, "no path, and one that never was");

    // A sequence: each of its files, and how many there are.
    const auto frame = [&](int i) { return directory.filePath(QStringLiteral("smoke.%1.vdb").arg(i, 4, 10, QLatin1Char('0'))); };
    for (int i = 1; i <= 3; ++i) {
        writeFile(frame(i), "x");
    }
    const QString sequence = FileStamps::sequenceOf(frame(1));
    check(sequence.endsWith(QStringLiteral("smoke.%04d.vdb")) && FileStamps::sequenceOf(QStringLiteral("ball_v2.vdb")) == QStringLiteral("ball_v2.vdb"),
          "a number at the end makes a sequence, a version does not");
    std::uint64_t last = stamps.of(sequence);
    const auto differs = [&] {
        stamps.refresh();
        const std::uint64_t now = stamps.of(sequence);
        const bool other = now != last;
        last = now;
        return other;
    };
    touch(frame(2), 5);
    check(differs(), "one frame of a sequence changed");
    writeFile(frame(4), "x");
    check(differs(), "a frame more");
    writeFile(directory.filePath(QStringLiteral("other.0001.vdb")), "x");
    check(!differs(), "others beside it do not count");
}

void testIdentity() {
    Editor editor;
    QTemporaryDir directory;
    const SimulationStore store(directory.path());
    const auto now = [&] {
        FileStamps::shared().refresh();
        return SimulationBaker::stateOf(*editor.clip(), editor.subnet, editor.format(), store).identity;
    };
    const std::uint64_t base = now();
    check(base != 0 && now() == base, "nothing changed: the same name");
    std::vector<std::uint64_t> names{base};
    const auto isNew = [&](const char* what) {
        const std::uint64_t name = now();
        check(std::find(names.begin(), names.end(), name) == names.end(), QStringLiteral("%1 names another simulation").arg(QLatin1String(what)));
        names.push_back(name);
    };
    touch(editor.mesh, 30);
    isNew("a mesh that was saved again");
    writeFile(editor.mesh, triangle(2.5F));
    isNew("a mesh of another size");

    const std::uint64_t before = now();
    editor.project.frameRate = FrameRate(24, 1);
    isNew("24 frames a second");
    editor.project.frameRate = FrameRate(24000, 1001);
    isNew("23.976 frames a second");
    editor.project.frameRate = FrameRate(25, 1);
    check(now() == before, "back at the old rate it is the old one");
    editor.project.timelineSize = QSize(1920, 1080);
    isNew("another resolution to work in");
    editor.project.timelineSize = QSize(640, 360);

    ClipRetime retime;
    retime.speedPermille = 500;
    require(editor.project.timeline.setClipRetime(editor.clipId, retime), "half speed");
    isNew("half speed");
    retime.speedPermille = 1000;
    retime.reverse = true;
    require(editor.project.timeline.setClipRetime(editor.clipId, retime), "backwards");
    isNew("playing backwards");
    require(editor.project.timeline.setClipRetime(editor.clipId, {}), "as it was");
    check(now() == before, "at its own speed again it is the old one");

    // The project closed and opened, in another place on the timeline.
    EffectStack loaded = EffectStack::fromJson(editor.clip()->effects->toJson());
    editor.put(loaded);
    check(now() == before, "a saved project keeps its bakes");
}

struct Desk { // the controller and all it works on
    Editor editor;
    QTemporaryDir directory;
    SimulationStore store{directory.path()};
    SimulationPanel panel;
    int changed = 0;
    QString message;
    std::unique_ptr<SimulationController> controller;

    Desk() {
        panel.show();
        SimulationController::Host host;
        host.timeline = [this]() -> const TimelineModel& { return editor.project.timeline; };
        host.format = [this] { return editor.format(); };
        host.project = [this] { return editor.project; };
        host.projectKey = [] { return QStringLiteral("cache.fx"); };
        host.status = [this](const QString& text) { message = text; };
        host.bakesChanged = [this] { ++changed; };
        host.setText = [this](const SimulationController::Target& target, const QString& text) {
            EffectStack stack = *editor.clip()->effects;
            stack.setText(stack.indexOfNode(target.nodeId), text);
            editor.put(stack);
        };
        SimulationController::Timing timing;
        timing.look = 20;
        timing.rest = 150;
        controller = std::make_unique<SimulationController>(&panel, store, host, timing);
        controller->setTarget(editor.clipId, editor.subnet);
    }
    QPushButton* button(const char* name) { return panel.findChild<QPushButton*>(QLatin1String(name)); }
    QString words() { return panel.findChild<QLabel*>(QStringLiteral("simulationStatus"))->text(); }
    Badge badge() const {
        const auto states = controller->statesIn(editor.clipId);
        return states.empty() ? Badge::NotBaked : states.front().second;
    }
    template <typename Until>
    bool wait(Until until, int milliseconds = 30000) {
        QElapsedTimer timer;
        timer.start();
        while (!until() && timer.elapsed() < milliseconds) {
            QApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        return until();
    }
    bool ready() { return wait([this] { return badge() == Badge::Ready; }); }
    void idle(int milliseconds) { wait([] { return false; }, milliseconds); }
    SimulationBaker::State state() const { return SimulationBaker::stateOf(*editor.clip(), editor.subnet, editor.format(), store); }
    float widest() const { // of the particles at the end
        QString error;
        const auto frame = store.load(state().bake.identity, 9, &error);
        require(frame != nullptr, error);
        float found = 0.0F;
        for (const ParticleRecord& particle : frame->records()) {
            found = std::max(found, std::abs(particle.x));
        }
        return found;
    }
    int bakes() const { return static_cast<int>(QDir(store.directory()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size()); }
};

void testRebake() {
    Desk desk;
    desk.idle(400);
    check(desk.badge() == Badge::NotBaked && !desk.controller->isRunning(), "what was never baked is not baked by itself");
    desk.button("simulationBake")->click();
    require(desk.ready(), desk.message);

    const auto again = [&](const char* what) {
        const std::uint64_t old = desk.state().bake.identity;
        return [&desk, old, what](bool stale) {
            check(stale, QStringLiteral("%1: stale at once").arg(QLatin1String(what)));
            check(desk.ready(), QStringLiteral("%1: baked again by itself (%2)").arg(QLatin1String(what), desk.message));
            const SimulationStore::Bake bake = desk.state().bake;
            check(bake && bake.identity != old && bake.last == 9 && !desk.store.find(old) && desk.bakes() == 1,
                  QStringLiteral("%1: whole, and in place of the old one").arg(QLatin1String(what)));
        };
    };
    const auto stale = [&] { return desk.wait([&] { return desk.badge() == Badge::Stale; }, 3000); };
    {
        const auto then = again("a saved mesh");
        writeFile(desk.editor.mesh, triangle(3.0F));
        touch(desk.editor.mesh, 90);
        then(stale()); // the drive is looked at twice a second
        const float widest = desk.widest();
        check(widest > 2.0F, QStringLiteral("made with the new geometry: up to %1 m").arg(widest));
    }
    {
        const auto then = again("the frame rate");
        desk.editor.project.frameRate = FrameRate(30000, 1001);
        then(stale());
    }
    {
        const auto then = again("the speed of the clip");
        ClipRetime retime;
        retime.speedPermille = 500;
        require(desk.editor.project.timeline.setClipRetime(desk.editor.clipId, retime), "half speed");
        then(stale());
    }
    {
        const auto then = again("a number of the graph");
        desk.editor.edit(desk.editor.emitter, EmitterValues::Speed, 3.0F);
        desk.controller->setTarget(desk.editor.clipId, desk.editor.subnet);
        then(desk.badge() == Badge::Stale);
    }
    // Edits in a row make one bake, of the last of them.
    const std::uint64_t revision = desk.store.revision();
    for (int i = 0; i < 10; ++i) {
        desk.editor.edit(desk.editor.emitter, EmitterValues::Speed, 4.0F + static_cast<float>(i));
        desk.idle(50);
        check(!desk.controller->isRunning(), "while it is being edited nothing is baked");
    }
    check(desk.ready(), "then it is");
    check(desk.store.revision() - revision <= 4, QStringLiteral("once: %1 changes of the store").arg(desk.store.revision() - revision));

    // Changed in the middle of a bake: begun again with what is there now.
    desk.editor.edit(desk.editor.subnet, SubnetValues::End, 59.0F);
    require(desk.wait([&] { return desk.controller->isRunning(); }), "it bakes");
    check(desk.badge() == Badge::Baking, "and says so");
    desk.editor.edit(desk.editor.subnet, SubnetValues::End, 8.0F);
    check(desk.ready() && desk.state().bake.last == 8 && desk.bakes() == 1, "changed meanwhile it starts over");

    // Cancelled by the user it waits for the next change.
    desk.editor.edit(desk.editor.subnet, SubnetValues::End, 59.0F);
    require(desk.wait([&] { return desk.controller->isRunning(); }), "it bakes");
    desk.button("simulationCancel")->click();
    require(desk.wait([&] { return !desk.controller->isRunning(); }), "it stops");
    desk.idle(500);
    check(desk.badge() == Badge::Stale && !desk.controller->isRunning(), "cancelled, it is left alone");
    desk.editor.edit(desk.editor.subnet, SubnetValues::End, 7.0F);
    check(desk.ready() && desk.state().bake.last == 7, "until something changes");

    // Auto-Rebake off: only said.
    desk.editor.edit(desk.editor.subnet, SubnetValues::AutoRebake, 0.0F);
    desk.idle(100);
    check(desk.badge() == Badge::Ready, "the switch itself changes nothing");
    desk.editor.project.frameRate = FrameRate(50, 1);
    desk.idle(500);
    check(desk.badge() == Badge::Stale && !desk.controller->isRunning() && desk.words().contains(QStringLiteral("Bake it again")), "switched off it stays stale");
    desk.button("simulationBake")->click();
    check(desk.ready(), "and is baked by hand");

    // Deleted, it is not wanted any more; another project knows nothing of it.
    desk.editor.edit(desk.editor.subnet, SubnetValues::AutoRebake, 1.0F);
    desk.idle(60);
    desk.button("simulationRemove")->click();
    desk.editor.edit(desk.editor.emitter, EmitterValues::Speed, 1.0F);
    desk.idle(500);
    check(desk.badge() == Badge::NotBaked && desk.bakes() == 0 && !desk.controller->isRunning(), "a deleted bake does not come back");
}

void testFreeze() {
    Desk desk;
    desk.button("simulationBake")->click();
    require(desk.ready(), desk.message);
    const std::uint64_t frozen = desk.state().bake.identity;
    desk.button("simulationFreeze")->click();
    check(desk.badge() == Badge::Frozen && desk.store.find(frozen).locked, "frozen");
    check(!desk.button("simulationBake")->isEnabled() && !desk.button("simulationRemove")->isEnabled(), "it can be neither replaced nor deleted");

    writeFile(desk.editor.mesh, triangle(9.0F));
    desk.editor.project.frameRate = FrameRate(24, 1);
    desk.editor.edit(desk.editor.emitter, EmitterValues::Speed, 9.0F);
    FileStamps::shared().refresh();
    desk.idle(600);
    check(desk.badge() == Badge::Frozen && !desk.controller->isRunning() && desk.state().identity != frozen && desk.state().bake.identity == frozen,
          "whatever changes, it stays");
    check(SimulationBaker::unbaked(desk.editor.project, desk.store).all.empty(), "the export misses nothing");
    const FrameComposition shown = TimelineComposer::compose(desk.editor.project.timeline.layersAt(5), 5, 60, {}, QSize(640, 360), desk.editor.format());
    const auto media = shown.primaryMedia();
    check(media.size() == 1 && media[0].scene && media[0].scene->nodes[0].simulation && media[0].scene->nodes[0].simulation->bake == frozen,
          "viewer and export show the frozen frames");

    // Saved and opened, also by a store that never saw it.
    desk.editor.put(EffectStack::fromJson(desk.editor.clip()->effects->toJson()));
    desk.idle(60);
    check(desk.badge() == Badge::Frozen && SimulationStore(desk.directory.path()).find(frozen).locked, "a saved project stays frozen");
    // A newer bake of the same owner leaves it alone.
    QString error;
    const QString owner = desk.store.find(frozen).owner;
    SimulationFrame empty;
    require(desk.store.begin(5, &error) && desk.store.write(5, empty, &error) && desk.store.finish({5, 0, owner}, &error), error);
    check(static_cast<bool>(desk.store.find(frozen)), "no newer one takes its place");
    desk.store.remove(5);

    desk.button("simulationFreeze")->click();
    check(!desk.store.find(frozen).locked && desk.badge() != Badge::Frozen, "let go of");
    check(desk.ready() && desk.state().bake.identity != frozen && desk.bakes() == 1, "it catches up with the project");

    // Frozen frames that are not there: said, and simulated.
    desk.button("simulationFreeze")->click();
    desk.store.remove(desk.state().bake.identity);
    desk.idle(60);
    check(desk.badge() == Badge::FrozenMissing, "frozen frames that are gone are missed");
}

// What is read changes while it is baked: the result would be half of either.
void testChangeWhileBaking() {
    Editor editor;
    editor.edit(editor.subnet, SubnetValues::End, 39.0F);
    QTemporaryDir directory;
    SimulationStore store(directory.path());
    const std::atomic<bool> cancel{false};
    const QString error = SimulationBaker::bake(editor.project, {editor.clipId, editor.subnet}, QStringLiteral("me"), store, cancel, [&](int done, int) {
        if (done == 5) {
            writeFile(editor.mesh, triangle(4.0F));
        }
    });
    check(error.contains(QStringLiteral("changed")) && QDir(store.directory()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(),
          "a mesh saved in the middle of a bake: refused, nothing stays (" + error + ")");
}

} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    testStamps();
    testIdentity();
    QString error;
    if (VulkanContext::shared(&error)) {
        testRebake();
        testFreeze();
        testChangeWhileBaking();
    } else {
        std::printf("no Vulkan device, bakes skipped: %s\n", qPrintable(error));
    }
    return finish("sim_cache_invalidation_tests");
}
