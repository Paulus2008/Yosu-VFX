// VFX containers: a grouped graph renders what it did before, ports come and go with the
// wires dropped on "+", containers in containers, bypass, files; the view; bakes of every
// layer and of deep samples, what makes one stale, frozen ones, and what they save.

#include "Support/GraphBuild.h"
#include "Support/StartingTracks.h"
#include "Support/TestCheck.h"

#include "App/Effects/EffectNodeGraph.h"
#include "App/Effects/EffectsPanel.h"
#include "App/Export/VideoExport.h"
#include "App/Project/TimelineComposer.h"
#include "App/Simulation/SimulationController.h"
#include "backend/Color/ColorManagement.h"
#include "backend/Deep/DeepImage.h"
#include "backend/Effects/Stack/SubnetGraph.h"
#include "backend/Effects/Stack/SimulationGraph.h"
#include "backend/ImageIO/ExrFile.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QTemporaryDir>
#include <QtEndian>
#include <qfloat16.h>

#include <algorithm>
#include <cmath>

using namespace fxtest;

namespace {

const EffectInstance& nodeOf(const EffectStack& stack, int id) { return stack.instances()[static_cast<std::size_t>(stack.indexOfNode(id))]; }
int idAt(const EffectStack& stack, int index) { return stack.instances()[static_cast<std::size_t>(index)].nodeId; }
int endOf(const EffectStack& stack, int container, const QString& id) { return idAt(stack, SubnetGraph::boundaryOf(stack, container, id)); }
int plusOf(const EffectStack& stack, int container) { return EffectStack::endpointOf(endOf(stack, container, SubnetGraph::InputId), SubnetGraph::AddSlot); }

const QSize Frame(320, 180);

// Pictures, a mask, a tracker, 3D, deep samples and a key in one graph.
struct Shot {
    EffectStack stack;
    int blur = 0, mask = 0, grade = 0, over = 0, title = 0, camera = 0, light = 0, render = 0, deep = 0, flat = 0, key = 0, tracker = 0, move = 0, glow = 0;
    Shot() {
        stack = EffectStack();
        key = add(stack, "mask.chroma");
        blur = add(stack, "blur.gaussian", {{"radius", 6.0F}});
        mask = add(stack, "mask.ellipse");
        tracker = add(stack, "transform.tracker");
        move = add(stack, "transform.transform", {{"scaleX", 0.8F}});
        title = add(stack, "scene3d.text");
        camera = add(stack, "scene3d.camera");
        light = add(stack, "scene3d.light");
        const int scene = add(stack, "scene3d.merge");
        render = add(stack, "scene3d.render");
        deep = add(stack, "deep.fromimage");
        flat = add(stack, "deep.toimage");
        over = add(stack, "composite.merge");
        glow = add(stack, "stylize.glow");
        wire(stack, EffectStack::MediaIn, key);
        wire(stack, EffectStack::MediaIn, blur);
        wire(stack, key, blur, EffectPorts::Mask);
        wire(stack, mask, key, EffectPorts::Garbage);
        wire(stack, EffectStack::MediaIn, tracker);
        wire(stack, blur, move);
        wire(stack, tracker, move, EffectPorts::Motion);
        for (const int node : {title, camera, light}) {
            wire(stack, node, scene, stack.bestPort(node, scene));
        }
        wire(stack, scene, render, stack.bestPort(scene, render));
        wire(stack, render, deep);
        wire(stack, deep, flat);
        wire(stack, move, over);
        wire(stack, flat, over, EffectPorts::Second);
        wire(stack, over, glow);
        wire(stack, glow, EffectStack::MediaOut);
    }
};

void testGrouping() {
    const Shot shot;
    const EffectChain before = chainOf(shot.stack, Frame);
    const std::vector<std::pair<const char*, std::vector<int>>> groups{
        {"one node", {shot.blur}}, {"a key with its mask", {shot.key, shot.mask}}, {"a key and what follows", {shot.key, shot.blur, shot.move}},
        {"a tracker", {shot.tracker}}, {"3D", {shot.title, shot.camera, shot.light}}, {"the render", {shot.render}},
        {"deep samples", {shot.deep}}, {"deep to picture", {shot.deep, shot.flat}}, {"a merge", {shot.over}}, {"the end", {shot.over, shot.glow}}};
    for (const auto& [name, nodes] : groups) {
        EffectStack grouped = shot.stack;
        const int index = grouped.group(nodes);
        require(index >= 0, QStringLiteral("%1 can be grouped").arg(QLatin1String(name)));
        check(chainOf(grouped, Frame) == before, QStringLiteral("%1 in a container: the same passes").arg(QLatin1String(name)));
        const int container = idAt(grouped, index);
        check(grouped.nodesIn(container).size() == nodes.size() + 2 && grouped.isRendered(index), QStringLiteral("%1 lies inside, with two ends").arg(QLatin1String(name)));
        check(EffectStack::fromJson(grouped.toJson()) == grouped, QStringLiteral("%1 is saved with its container").arg(QLatin1String(name)));
        EffectStack twice = grouped;
        const int outer = twice.group({container});
        check(outer >= 0 && chainOf(twice, Frame) == before && EffectStack::fromJson(twice.toJson()) == twice, QStringLiteral("%1, a container in a container").arg(QLatin1String(name)));
        check(twice.ungroup(outer) && chainOf(twice, Frame) == before && grouped.ungroup(grouped.indexOfNode(container)) && !grouped.hasContainers() &&
                  grouped.size() == shot.stack.size() && chainOf(grouped, Frame) == before, QStringLiteral("%1 comes out again").arg(QLatin1String(name)));
    }
    EffectStack stack = shot.stack;
    const int before3 = stack.size();
    check(stack.group({shot.key, shot.move}) < 0 && stack.size() == before3 && stack == shot.stack, "a node between two others: no loop is made, nothing changes");
    check(stack.group({EffectStack::MediaIn, EffectStack::MediaOut}) < 0 && stack.group({}) < 0, "the pools are no group");

    // Every kind of data keeps its kind at the border.
    const int index = stack.group({shot.over, shot.flat});
    require(index >= 0, "the compositing is grouped");
    const std::vector<SubnetGraph::Port> inputs = SubnetGraph::inputsOf(stack, idAt(stack, index));
    check(inputs.size() == 2 && inputs[0].slot == 0 && inputs[0].stream == EffectStream::Image && nodeOf(stack, idAt(stack, index)).input == shot.move,
          "the picture on the way to Media Out is the main input");
    check(inputs.size() == 2 && inputs[1].stream == EffectStream::Deep && inputs[1].name == QStringLiteral("Deep From Image"), "the samples come in as samples, named after their source");
    stack.setEnabled(index, false);
    EffectStack bypassed = shot.stack;
    bypassed.connect(shot.move, shot.glow);
    check(chainOf(stack, Frame) == chainOf(bypassed, Frame), "bypassed, its main picture passes");
    check(stack.remove(index) && !stack.hasContainers() && stack.size() == before3 - 2 && chainOf(stack, Frame) == chainOf(bypassed, Frame), "deleted, it goes with what lies in it and is bridged");
}

void testPorts() {
    EffectStack stack;
    const int container = add(stack, "composite.subnet");
    const int input = endOf(stack, container, SubnetGraph::InputId);
    const int output = endOf(stack, container, SubnetGraph::OutputId);
    wire(stack, EffectStack::MediaIn, container);
    wire(stack, container, EffectStack::MediaOut);
    check(stack.isConnected() && chainOf(stack, Frame).isEmpty(), "a new container lets the picture through");
    check(!stack.remove(stack.indexOfNode(input)) && !stack.remove(stack.indexOfNode(output)), "its two ends cannot be deleted");

    struct Kind { const char* node; EffectStream stream; int target; int port; };
    const int glow = add(stack, "stylize.glow");
    const int move = add(stack, "transform.transform");
    const int render = add(stack, "scene3d.render");
    const int cameraTrack = add(stack, "scene3d.camera");
    const int deep = add(stack, "deep.toimage");
    std::size_t ports = 1;
    const auto outside = [&](const char* id, EffectStream stream) {
        const int source = add(stack, id);
        require(stack.connect(source, container, SubnetGraph::AddPort), QStringLiteral("%1 goes into +").arg(QLatin1String(id)));
        const std::vector<SubnetGraph::Port> declared = SubnetGraph::inputsOf(stack, container);
        const auto made = std::find_if(declared.begin(), declared.end(), [&](const SubnetGraph::Port& p) { return nodeOf(stack, container).inputAt(SubnetGraph::portOf(p.slot)) == source; });
        check(declared.size() == ++ports && made != declared.end() && made->stream == stream && stack.streamOf(EffectStack::endpointOf(input, made->slot)) == stream &&
                  made->name == EffectCatalog::instance().find(QString::fromLatin1(id))->name(), QStringLiteral("%1 makes a port of its kind and name").arg(QLatin1String(id)));
        return EffectStack::endpointOf(input, made->slot);
    };
    const int picture = outside("composite.background", EffectStream::Image);
    outside("mask.ellipse", EffectStream::Mask);
    const int samples = outside("deep.fromimage", EffectStream::Deep);
    const int shapes = outside("scene3d.text", EffectStream::Scene);
    outside("scene3d.camera", EffectStream::Scene);
    outside("transform.tracker", EffectStream::Transform);
    outside("mask.math", EffectStream::Curve);
    check(!stack.canConnect(shapes, output, EffectPorts::Main) && stack.canConnect(shapes, output, SubnetGraph::AddPort), "3D does not go into the port of a picture, but makes one");
    check(!stack.canConnect(picture, glow), "nothing inside is wired to the graph outside");
    check(!stack.canConnect(plusOf(stack, container), output, SubnetGraph::AddPort), "+ to + has no kind");
    require(stack.connect(samples, output, SubnetGraph::AddPort), "the samples leave");
    const std::vector<EffectStack::Output> outputs = stack.outputsOf(container);
    check(outputs.size() == 2 && outputs[1].stream == EffectStream::Deep && stack.canConnect(outputs[1].endpoint, deep),
          "outside the port has the kind of what arrives");
    check(stack.connect(outputs[1].endpoint, deep) && stack.disconnect(deep) && stack.outputsOf(container).size() == 2, "a port stays while it is wired inside");
    check(stack.disconnect(output, SubnetGraph::portOf(EffectStack::outputOfEndpoint(outputs[1].endpoint))) && stack.outputsOf(container).size() == 1, "and goes with its last wire");
    (void)move; (void)render; (void)cameraTrack;

    // From the "+" of the Subnet Input to a port inside.
    EffectInstance inner = EffectStack::instanceOf(QStringLiteral("composite.merge"));
    inner.container = container;
    const int merge = idAt(stack, stack.addUnconnected(std::move(inner)));
    check(stack.connect(plusOf(stack, container), merge, EffectPorts::Mask), "+ to a mask port");
    const int made = stack.sourceOf(merge, EffectPorts::Mask);
    check(EffectStack::nodeOfEndpoint(made) == input && stack.streamOf(made) == EffectStream::Mask && stack.portsOf(container).back().label == QStringLiteral("+"), "makes a mask port outside");
    const std::vector<SubnetGraph::Port> now = SubnetGraph::inputsOf(stack, container);
    check(stack.remove(stack.indexOfNode(merge)) && SubnetGraph::inputsOf(stack, container).size() == now.size() - 1, "which goes with the node");

    // A damaged file never hangs.
    QJsonArray file = stack.toJson();
    QJsonObject broken = file[0].toObject();
    broken.insert(QStringLiteral("container"), container);
    file[0] = broken; // the container lies in itself
    const EffectStack read = EffectStack::fromJson(file);
    check(!read.hasContainers() && !read.isConnected(), "a container inside itself is dropped");
}

void testView() {
    EffectsPanel panel;
    panel.resize(1400, 800);
    ClipTargets targets;
    targets.currentClipId = 1;
    panel.setTargets(targets);
    const Shot shot;
    panel.setStack(shot.stack);
    int changes = 0;
    panel.setChangedHandler([&changes](const EffectStack&) { ++changes; });
    panel.show();
    QApplication::processEvents();
    EffectNodeGraph& graph = *panel.graph();
    graph.setFocus();
    const auto press = [&](int key, Qt::KeyboardModifiers modifiers) {
        QKeyEvent event(QEvent::KeyPress, key, modifiers);
        QApplication::sendEvent(&graph, &event);
    };
    panel.selectNode(panel.stack().indexOfNode(shot.blur));
    press(Qt::Key_G, Qt::ControlModifier);
    require(panel.stack().hasContainers() && changes == 1, "Ctrl+G groups the marked nodes in one step");
    const int container = idAt(panel.stack(), graph.selectedIndex());
    check(SubnetGraph::isContainer(panel.stack(), container), "the container is selected");
    const std::vector<QRectF> texts = graph.textAreas(container);
    bool apart = true;
    for (std::size_t i = 0; i < texts.size(); ++i) {
        for (std::size_t k = i + 1; k < texts.size(); ++k) {
            apart = apart && !texts[i].intersects(texts[k]);
        }
        apart = apart && graph.nodeBody(container).contains(texts[i]);
    }
    check(apart, "no text of it touches another");

    graph.openContainer(container);
    auto* leave = panel.findChild<QPushButton*>(QStringLiteral("effectLeaveContainer"));
    check(graph.nodeCount() == 3 && leave->isVisible() && graph.nodeBody(EffectStack::MediaIn).isNull() && graph.nodeBody(EffectStack::MediaOut).isNull(),
          "inside: the node between the two ends, no pools");
    check(panel.addModule(SubnetGraph::InputId, {}) < 0, "a second Subnet Input is refused");
    // A wire from the "+" dropped on a node.
    int endpoint = 0;
    int port = -1;
    const int merge = idAt(panel.stack(), panel.addModule(QStringLiteral("composite.merge"), {900, 500}));
    check(graph.snapTarget(plusOf(panel.stack(), container), true, SubnetGraph::AddSlot, graph.nodeCentre(merge), &endpoint, &port) && endpoint == merge, "+ snaps into a node");
    const int nested = idAt(panel.stack(), panel.addModule(SubnetGraph::ContainerId, {300, 700}));
    graph.openContainer(nested);
    check(graph.container() == nested && graph.nodeCount() == 2, "a container in it is entered");
    leave->click();
    check(graph.container() == container && idAt(panel.stack(), graph.selectedIndex()) == nested && leave->isVisible(), "the button leads one level up");
    leave->click();
    check(graph.container() == 0 && !leave->isVisible(), "and to the graph of the clip");
    check(panel.runNodeAction(panel.stack().indexOfNode(container), EffectNodeGraph::NodeAction::Ungroup) && !SubnetGraph::isContainer(panel.stack(), container), "dissolved, its nodes stand outside");
}

// --- bakes ----------------------------------------------------------------------

struct Desk { // a clip of a still, as the application holds it
    QTemporaryDir directory;
    VideoExportRequest project;
    int clip = -1;

    explicit Desk(const EffectStack& stack, int frames = 6) {
        const QString still = QStringLiteral("plate.png");
        QImage plate(Frame, QImage::Format_RGBA8888);
        for (int y = 0; y < plate.height(); ++y) {
            for (int x = 0; x < plate.width(); ++x) {
                plate.setPixelColor(x, y, QColor((x * 7 + y * 3) % 256, (x * 2 + y * 5) % 256, (x * y) % 256, 255 - (x / 4) % 200));
            }
        }
        project.stillMedia.insert(still, plate);
        project.mediaTypes.insert(still, QStringLiteral("image"));
        PictureShape shape;
        project.frameRate = FrameRate(25, 1);
        project.timelineSize = Frame;
        project.effectsOnCanvas = true;
        TimelineClip entry;
        entry.id = clip = 1;
        entry.trackId = FirstVideoTrack;
        entry.sourcePath = still.toStdString();
        entry.startFrame = 3;
        entry.sourceStartFrame = 10;
        entry.durationFrames = frames;
        entry.sourceRate = project.frameRate;
        entry.effects = std::make_shared<const EffectStack>(stack);
        project.timeline = TimelineModel::of({entry});
        project.totalFrames = 3 + frames;
        SimulationStore::configureShared(directory.path());
    }
    ~Desk() { ContainerBakes::use(nullptr); }
    const TimelineClip& entry() const { return *project.timeline.clipById(clip); }
    void set(const EffectStack& stack) { project.timeline.setClipEffects(clip, std::make_shared<const EffectStack>(stack)); }
    TimelineComposer::Format format() const {
        TimelineComposer::Format format;
        format.rate = project.frameRate;
        format.timelineSize = project.timelineSize;
        format.effectsOnCanvas = project.effectsOnCanvas;
        format.working = ColorManagement::instance().working(project.color).identity;
        return format;
    }
    SimulationBaker::State state(int node) const { return SimulationBaker::stateOf(entry(), node, format(), SimulationStore::shared()); }
    void bake(int node) const {
        const std::atomic<bool> cancel{false};
        int most = 0;
        const QString error = SimulationBaker::bake(project, {clip, node}, QStringLiteral("test|%1").arg(node), SimulationStore::shared(), cancel, [&most](int done, int) { most = std::max(most, done); });
        require(error.isEmpty(), QStringLiteral("the bake: %1").arg(error));
        check(most > 0 && state(node).bake, "the bake is whole and reports its progress");
    }
    // Frame `frame` of the timeline as an EXR has it.
    std::vector<float> render(ExportExr::Layers layers = ExportExr::Layers::Picture, const std::string& layer = {}, int frame = 5) const {
        QTemporaryDir out;
        VideoExportRequest request = project;
        request.format.codec = ExportCodec::OpenExr;
        request.format.container = QStringLiteral("exr");
        request.format.bitDepth = 32;
        request.format.alpha = true;
        request.format.resolution = Frame;
        request.format.exr.layers = layers;
        std::atomic<bool> finished{false};
        const auto pipeline = makeVideoExport(request, out.filePath(QStringLiteral("a.exr")), {[](const QString&) {}, [&finished] { finished = true; }});
        require(pipeline != nullptr, "there is something to export");
        pipeline->start();
        while (!finished) {
            QApplication::processEvents(QEventLoop::AllEvents, 5);
        }
        require(pipeline->result().succeeded, pipeline->result().error);
        const std::string file = out.filePath(QStringLiteral("a.%1.exr").arg(1001 + frame)).toStdString();
        std::string error;
        if (layers == ExportExr::Layers::Deep) {
            ExrInfo info;
            DeepImage image;
            require(ExrFile::info(file, &info, &error) && ExrFile::readDeep(file, info, &image, &error), QString::fromStdString(error));
            std::vector<float> samples;
            for (const auto& sample : image.samples) {
                samples.insert(samples.end(), {static_cast<float>(qFromUnaligned<qfloat16>(sample.rgba)), static_cast<float>(qFromUnaligned<qfloat16>(sample.rgba + 1)), static_cast<float>(qFromUnaligned<qfloat16>(sample.rgba + 2)), static_cast<float>(qFromUnaligned<qfloat16>(sample.rgba + 3)), sample.front, sample.back});
            }
            return samples;
        }
        std::vector<float> pixels(static_cast<std::size_t>(Frame.width() * Frame.height()) * 4);
        require(ExrFile::read(file, layer, pixels.data(), static_cast<std::size_t>(Frame.width()) * 4, &error), QString::fromStdString(error));
        return pixels;
    }
};

float farthest(const std::vector<float>& a, const std::vector<float>& b) {
    float most = a.size() == b.size() ? 0.0F : 1.0e9F;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        most = std::max(most, std::abs(a[i] - b[i]));
    }
    return most;
}
bool readsBake(const Desk& desk) {
    EffectContext context = TimelineComposer::clipContext(desk.entry(), 5, Frame, desk.project.frameRate, desk.project.timelineSize);
    context.pictures = desk.format().pictures();
    const EffectChain chain = desk.entry().effects->chain(context);
    return std::any_of(chain.media().begin(), chain.media().end(), [](const EffectMediaRequest& media) { return MediaAddress::isBaked(media.media); });
}

void testBake() {
    // Over 1, below 0 and transparent colours survive; it moves, so each frame counts.
    EffectStack stack;
    const int gain = add(stack, "blur.gaussian", {{"radius", 5.0F}});
    const int grain = add(stack, "stylize.filmGrain");
    const int glow = add(stack, "stylize.glow");
    wire(stack, EffectStack::MediaIn, gain);
    wire(stack, gain, grain);
    wire(stack, grain, glow);
    wire(stack, glow, EffectStack::MediaOut);
    EffectInstance blur = nodeOf(stack, gain);
    Desk desk(stack);
    const std::vector<float> plain = desk.render();
    const int container = idAt(stack, stack.group({gain, grain}));
    desk.set(stack);
    check(farthest(desk.render(), plain) == 0.0F, "in a container the export is the same, bit by bit");
    check(!desk.state(container).bake && !readsBake(desk), "not baked: rendered");
    desk.bake(container);
    check(readsBake(desk), "baked: read");
    const float apart = farthest(desk.render(), plain);
    check(apart < 1.0e-5F, QStringLiteral("the bake looks the same: %1 apart").arg(static_cast<double>(apart)));

    // Behind the container everything stays free, in it or before it nothing does.
    const std::uint64_t baked = desk.state(container).identity;
    EffectStack edited = stack;
    edited.setValues(edited.indexOfNode(glow), [&] { auto v = nodeOf(edited, glow).values; v[0] *= 0.5F; return v; }());
    edited.setPosition(edited.indexOfNode(gain), 900.0F, 50.0F);
    desk.set(edited);
    check(desk.state(container).identity == baked && readsBake(desk), "an edit behind it and moved nodes keep the bake");
    edited.setValues(edited.indexOfNode(gain), [&] { auto v = nodeOf(edited, gain).values; v[0] += 1.0F; return v; }());
    desk.set(edited);
    check(desk.state(container).identity != baked && !desk.state(container).bake && !readsBake(desk), "an edit inside takes it out of use");
    const std::vector<float> live = desk.render();

    // Frozen: shown whatever changes.
    EffectStack frozen = edited;
    frozen.setText(frozen.indexOfNode(container), SimulationGraph::frozenText(baked));
    desk.set(frozen);
    check(desk.state(container).frozen && readsBake(desk) && farthest(desk.render(), live) > 1.0e-4F, "frozen, it shows the older pictures");
    desk.set(stack);
    VideoExportRequest other = desk.project;
    desk.project.timelineSize = QSize(640, 360);
    check(!desk.state(container).bake, "another timeline format makes it stale");
    desk.project = other;
    desk.project.color.workingColorSpace = QStringLiteral("ACES2065-1");
    check(!desk.state(container).bake, "so does another working space");
    desk.project = other;
    check(static_cast<bool>(desk.state(container).bake), "back again, it fits again");
    // Longer than what was baked: the new frames are rendered.
    desk.project.timeline.trimRight(desk.clip, desk.entry().endFrame() + 4);
    desk.project.totalFrames += 4;
    check(!desk.state(container).bake, "a longer clip wants a new bake");
    check(SimulationBaker::unbaked(desk.project, SimulationStore::shared()).all.empty(), "an export asks for none: it renders the same");
}

void testBakeOfLayersAndSamples() {
    EffectStack stack;
    const int title = add(stack, "scene3d.text");
    const int render = add(stack, "scene3d.render");
    const int deep = add(stack, "deep.fromimage");
    const int crop = add(stack, "deep.colorcorrect");
    wire(stack, title, render, stack.bestPort(title, render));
    wire(stack, render, deep);
    wire(stack, deep, crop);
    wire(stack, render, EffectStack::MediaOut);
    Desk desk(stack, 3);
    const std::vector<float> depth = desk.render(ExportExr::Layers::Parts, "depth", 4);
    const int picture = idAt(stack, stack.group({title, render}));
    desk.set(stack);
    desk.bake(picture);
    const SimulationStore::Bake bake = desk.state(picture).bake;
    check(bake.pictures.size() == 1 && bake.pictures[0].layers.contains(QStringLiteral("depth")) && bake.pictures[0].layers.contains(QStringLiteral("normal")) &&
              bake.pictures[0].layers.contains(QStringLiteral("velocity")), QStringLiteral("the layers of the render are baked: %1").arg(bake.pictures.empty() ? QString() : bake.pictures[0].layers.join(QLatin1Char(' '))));
    check(readsBake(desk) && farthest(desk.render(ExportExr::Layers::Parts, "depth", 4), depth) < 1.0e-4F, "and the depth is read from there");

    wire(stack, crop, EffectStack::MediaOut);
    desk.set(stack);
    const std::vector<float> samples = desk.render(ExportExr::Layers::Deep, {}, 4);
    const int grouped = idAt(stack, stack.group({deep, crop}));
    desk.set(stack);
    desk.bake(grouped);
    check(desk.state(grouped).bake.pictures.size() == 1 && desk.state(grouped).bake.pictures[0].deep, "a deep stream is baked as samples");
    const std::vector<float> read = desk.render(ExportExr::Layers::Deep, {}, 4);
    check(!samples.empty() && farthest(read, samples) < 1.0e-4F, QStringLiteral("%1 values of samples come back").arg(read.size()));
}

// What a heavy container costs to build per frame, live and baked, on the calling thread.
void testCost() {
    EffectStack stack;
    std::vector<int> nodes;
    int last = EffectStack::MediaIn;
    for (int i = 0; i < 40; ++i) {
        const int node = add(stack, i % 2 == 0 ? "stylize.glow" : "blur.gaussian");
        wire(stack, last, node);
        nodes.push_back(last = node);
    }
    wire(stack, last, EffectStack::MediaOut);
    Desk desk(stack, 2);
    const int container = idAt(stack, stack.group(nodes));
    desk.set(stack);
    EffectContext context = TimelineComposer::clipContext(desk.entry(), 4, Frame, desk.project.frameRate, desk.project.timelineSize);
    context.pictures = desk.format().pictures();
    const std::size_t live = stack.chain(context).passes().size();
    desk.bake(container);
    const std::size_t baked = stack.chain(context).passes().size();
    QElapsedTimer timer;
    timer.start();
    for (int i = 0; i < 200; ++i) {
        stack.chain(context);
    }
    const double milliseconds = static_cast<double>(timer.nsecsElapsed()) / 200.0e6;
    check(live >= 40 && baked <= 2, QStringLiteral("%1 passes live, %2 baked").arg(live).arg(baked));
    check(milliseconds < 5.0, QStringLiteral("%1 ms on the calling thread per frame of a baked container").arg(milliseconds, 0, 'f', 3));
    std::printf("container of 40 nodes: %zu passes live, %zu baked, %.3f ms to compile\n", live, baked, milliseconds);
}

} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    testGrouping();
    testPorts();
    testView();
    QString error;
    if (VulkanContext::shared(&error)) {
        testBake();
        testBakeOfLayersAndSamples();
        testCost();
    } else {
        std::printf("no Vulkan device, bakes skipped: %s\n", qPrintable(error));
    }
    return finish("vfx_container_bake_tests");
}
