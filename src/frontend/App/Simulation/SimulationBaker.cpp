#include "SimulationBaker.h"

#include "App/Export/TimelineFrameProducer.h"
#include "App/Export/TimelineLayers.h"
#include "App/Export/VideoExport.h"
#include "backend/Color/ColorManagement.h"
#include "backend/Effects/Stack/SubnetGraph.h"
#include "backend/Effects/Stack/SimulationGraph.h"
#include "backend/Export/Render/ExportPictureRenderer.h"
#include "backend/Export/Encode/ExrSequenceWriter.h"
#include "backend/Files/FileStamps.h"
#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Simulation/SurfaceSequence.h"
#include "backend/Simulation/VolumeFile.h"

#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QObject>

#include <algorithm>
#include <chrono>
#include <future>

namespace {

const TimelineClip* clipOf(const TimelineModel& timeline, int clipId) {
    const auto& clips = timeline.clips();
    const auto found = std::find_if(clips.begin(), clips.end(), [clipId](const TimelineClip& clip) { return clip.id == clipId; });
    return found == clips.end() ? nullptr : &*found;
}

const EffectInstance* containerOf(const TimelineClip& clip, int nodeId) {
    const int index = clip.effects ? clip.effects->indexOfNode(nodeId) : -1;
    return index >= 0 && (SimulationGraph::opOf(*clip.effects, nodeId) == SimulationOp::Subnet || SubnetGraph::isContainer(*clip.effects, nodeId))
               ? &clip.effects->instances()[static_cast<std::size_t>(index)] : nullptr;
}

// Of a frame of the source, also one the clip does not show.
EffectContext contextAt(const TimelineClip& clip, std::int64_t sourceFrame, const QSize& picture, const TimelineComposer::Format& format) {
    EffectContext context = TimelineComposer::clipContext(clip, clip.startFrame, picture, format.rate, format.timelineSize);
    context.frame = sourceFrame - clip.sourceStartFrame;
    context.sourceFrame = sourceFrame;
    context.pictures = format.pictures();
    return context;
}

TimelineComposer::Format formatOf(const VideoExportRequest& request) {
    TimelineComposer::Format format;
    format.rate = request.frameRate;
    format.timelineSize = request.timelineSize;
    format.effectsOnCanvas = request.effectsOnCanvas;
    format.working = ColorManagement::instance().working(request.color).identity;
    return format;
}

// --- VFX containers -------------------------------------------------------------

// The clip alone at the start of a timeline, with output `slot` of its container at
// Media Out: what the export pipeline renders into files.
VideoExportRequest requestFor(const VideoExportRequest& project, const TimelineClip& clip, int nodeId, const SubnetGraph::Port& output) {
    VideoExportRequest request = project;
    TimelineClip alone = clip;
    alone.startFrame = 0;
    alone.disabled = false;
    alone.look.reset();
    alone.grade.reset();
    alone.fadeInFrames = alone.fadeOutFrames = alone.transitionFrames = 0;
    EffectStack graph = *clip.effects;
    // Inside a container Media Out cannot be reached: the graph without its containers.
    EffectStack flat = graph.flattened();
    flat.connect(flat.sourceOf(graph.instances()[static_cast<std::size_t>(SubnetGraph::boundaryOf(graph, nodeId, SubnetGraph::OutputId))].nodeId,
                               SubnetGraph::portOf(output.slot)), EffectStack::MediaOut);
    alone.effects = std::make_shared<const EffectStack>(std::move(flat));
    request.timeline = TimelineModel::of({alone}, project.timeline.tracks());
    request.timeline.setFrameRate(project.frameRate);
    request.totalFrames = clip.durationFrames;
    request.effects = EffectStack();
    request.bakesGraph = true;
    const PictureShape shape = project.pictures.value(QString::fromStdString(clip.sourcePath));
    request.format = ExportFormat();
    request.format.codec = ExportCodec::OpenExr;
    request.format.container = QStringLiteral("exr");
    request.format.bitDepth = 32;
    request.format.alpha = true;
    request.format.resolution = project.effectsOnCanvas || !shape.isKnown() ? project.timelineSize : shape.squareSize();
    request.format.exr.layers = output.stream == EffectStream::Deep ? ExportExr::Layers::Deep : ExportExr::Layers::Parts;
    return request;
}

QString bakePictures(const VideoExportRequest& project, const TimelineClip& clip, int nodeId, const SimulationBaker::State& state, const QString& owner,
                     SimulationStore& store, const std::atomic<bool>& cancel, const SimulationBaker::Progress& progress) {
    QString error;
    if (!store.begin(state.identity, &error)) {
        return error;
    }
    SimulationStore::Bake bake;
    bake.identity = state.identity;
    bake.last = state.last;
    bake.first = state.first;
    bake.owner = owner;
    std::vector<SubnetGraph::Port> outputs = SubnetGraph::outputsOf(*clip.effects, nodeId);
    outputs.erase(std::remove_if(outputs.begin(), outputs.end(), [](const SubnetGraph::Port& port) { return !SubnetGraph::isBaked(port.stream); }), outputs.end());
    const int frames = state.last + 1;
    const int total = frames * static_cast<int>(outputs.size());
    int before = 0;
    for (const SubnetGraph::Port& output : outputs) {
        const VideoExportRequest request = requestFor(project, clip, nodeId, output);
        if (!request.timeline.clips().front().effects->isConnected()) {
            continue; // nothing arrives there
        }
        SimulationStore::Bake::Pictures pictures{output.slot, output.stream == EffectStream::Deep, {}};
        if (!pictures.deep) {
            const TimelineLayers made(request.timeline, request.frameRate);
            for (const ExportLayer& layer : made.layers()) {
                pictures.layers.append(layer.name);
            }
        }
        // Beside the names of the bake, then given the number of its frame.
        const QFileInfo target(store.pictureFile(state.identity, output.slot, 0));
        const QString written = target.dir().filePath(QStringLiteral("rendered_%1.exr").arg(output.slot));
        std::promise<void> ended;
        const std::unique_ptr<VideoExport> pipeline = makeVideoExport(request, written, {[](const QString&) {}, [&ended] { ended.set_value(); }});
        if (!pipeline) {
            return QObject::tr("The container has no frames.");
        }
        std::future<void> end = ended.get_future();
        pipeline->start();
        while (end.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
            if (cancel) {
                pipeline->cancel();
            }
            progress(before + static_cast<int>(pipeline->encodedFrames()), total);
        }
        const ExportPipeline::Result& result = pipeline->result();
        if (cancel || !result.succeeded) {
            store.remove(state.identity);
            return cancel || result.cancelled ? QString() : result.error;
        }
        for (int step = 0; step < frames; ++step) {
            const QString from = target.dir().filePath(QStringLiteral("rendered_%1.%2.exr").arg(output.slot).arg(ExrSequenceWriter::FirstNumber + step, 4, 10, QLatin1Char('0')));
            if (!QFile::rename(from, store.pictureFile(state.identity, output.slot, state.first + step))) {
                store.remove(state.identity);
                return QObject::tr("Cannot write the bake: %1").arg(from);
            }
        }
        bake.pictures.push_back(std::move(pictures));
        before += frames;
        progress(before, total);
    }
    if (bake.pictures.empty()) {
        error = QObject::tr("No picture reaches the Subnet Output.");
    }
    if (!error.isEmpty() || !store.finish(bake, &error)) {
        store.remove(state.identity);
    }
    return error;
}

int wholeValue(const std::vector<float>& values, int index) { return static_cast<int>(std::lround(values[static_cast<std::size_t>(index)])); }

// A container and all that is needed to look at it step by step.
class Subject final {
public:
    Subject(const VideoExportRequest& request, const SimulationBaker::Target& target, SimulationStore& store)
        : target_(target), format_(formatOf(request)), footage_(silent(request), [](const QString&) {}), clip_(footage_.clip(target.clipId)),
          frames_(std::make_unique<ExportPictureRenderer>(VulkanContext::Queue::Graphics, nullptr), VulkanContext::Queue::Graphics, nullptr, store) {
        SceneFrameSource::Settings settings = request.scene3d.sourceSettings(request.timelineSize, false);
        settings.color = request.color;
        frames_.setSettings(settings);
        if (const EffectInstance* container = clip_ ? containerOf(*clip_, target.nodeId) : nullptr) {
            start_ = wholeValue(container->valuesAt(0), SubnetValues::Start);
            const PictureShape shape = request.pictures.value(QString::fromStdString(clip_->sourcePath));
            picture_ = request.effectsOnCanvas || !shape.isKnown() ? request.timelineSize : shape.squareSize();
        }
    }

    struct Moment {
        std::shared_ptr<const SceneRecipe> recipe; // null: an error
        std::size_t node = 0;
        std::shared_ptr<const SceneFootage> media;
    };
    Moment at(std::int32_t step, QString* error) {
        Moment moment;
        if (!clip_) {
            *error = QObject::tr("The simulation is gone.");
            return moment;
        }
        const EffectContext context = contextAt(*clip_, start_ + step, picture_, format_);
        const std::shared_ptr<const SceneRecipe> recipe = clip_->effects->simulationOf(target_.nodeId, context, &moment.node);
        if (!recipe) {
            *error = QObject::tr("The simulation is empty.");
            return moment;
        }
        moment.media = footage_.footageOf(clip_->startFrame + context.frame, *clip_, recipe->pictures, error);
        moment.recipe = moment.media ? recipe : nullptr;
        return moment;
    }
    const TimelineClip* clip() const noexcept { return clip_; }
    SceneFrameSource& frames() noexcept { return frames_; }

private:
    static VideoExportRequest silent(VideoExportRequest request) {
        request.format.codec = ExportCodec::OpenExr; // no sound is opened
        return request;
    }

    const SimulationBaker::Target target_;
    const TimelineComposer::Format format_;
    TimelineFrameProducer footage_;
    const TimelineClip* clip_;
    SceneFrameSource frames_;
    std::int64_t start_ = 0;
    QSize picture_;
};

} // namespace

SimulationBaker::State SimulationBaker::stateOf(const TimelineClip& clip, int nodeId, const TimelineComposer::Format& format, const SimulationStore& store) {
    State state;
    const EffectInstance* node = containerOf(clip, nodeId);
    if (!node) {
        return state;
    }
    if (SubnetGraph::isContainer(*node)) {
        state.pictures = true;
        state.first = clip.sourceStartFrame;
        state.last = std::max(0, clip.durationFrames - 1);
        state.identity = clip.effects->containerIdentity(nodeId, contextAt(clip, clip.sourceStartFrame, {}, format));
        state.frozen = SimulationGraph::frozenBakeOf(*node).has_value();
        state.rebakes = SubnetGraph::rebakes(*node);
        state.bake = SubnetGraph::bakeOf(*node, state.identity, store);
        if (!state.frozen && state.bake && !(state.bake.shows(state.first) && state.bake.shows(state.first + state.last))) {
            state.bake = {}; // the clip was made longer
        }
        return state;
    }
    const std::vector<float> values = node->valuesAt(0);
    state.last = std::max(0, wholeValue(values, SubnetValues::End) - wholeValue(values, SubnetValues::Start));
    state.identity = SimulationGraph::identityOf(*clip.effects, nodeId, contextAt(clip, clip.sourceStartFrame, {}, format));
    const std::optional<std::uint64_t> frozen = SimulationGraph::frozenBakeOf(*node);
    state.frozen = frozen.has_value();
    state.rebakes = SimulationGraph::rebakes(*node);
    state.bake = store.find(frozen.value_or(state.identity));
    return state;
}

SimulationBaker::Unbaked SimulationBaker::unbaked(const VideoExportRequest& request, const SimulationStore& store) {
    Unbaked found;
    for (const TimelineClip& clip : request.timeline.clips()) {
        if (clip.disabled || !clip.effects || !request.timeline.isVideoClip(clip) || !clip.effects->isConnected()) {
            continue;
        }
        for (const int index : clip.effects->renderedNodes()) {
            const EffectInstance& node = clip.effects->instances()[static_cast<std::size_t>(index)];
            if (!node.enabled || SimulationGraph::opOf(*clip.effects, node.nodeId) != SimulationOp::Subnet || // the others look the same without
               
                stateOf(clip, node.nodeId, formatOf(request), store).bake) {
                continue;
            }
            found.all.push_back({clip.id, node.nodeId});
            if (wholeValue(node.valuesAt(0), SubnetValues::Unbaked) == 1) {
                found.automatic.push_back(found.all.back());
            }
        }
    }
    return found;
}

QString SimulationBaker::bake(const VideoExportRequest& request, const Target& target, const QString& owner, SimulationStore& store,
                              const std::atomic<bool>& cancel, const Progress& progress) {
    const TimelineClip* asked = clipOf(request.timeline, target.clipId);
    if (!asked || !containerOf(*asked, target.nodeId)) {
        return QObject::tr("The simulation is gone.");
    }
    const TimelineComposer::Format format = formatOf(request);
    FileStamps::shared().refresh();
    const State state = stateOf(*asked, target.nodeId, format, store);
    if (state.pictures) {
        const QString failed = bakePictures(request, *asked, target.nodeId, state, owner, store, cancel, progress);
        FileStamps::shared().refresh();
        if (failed.isEmpty() && !cancel && stateOf(*asked, target.nodeId, format, store).identity != state.identity) {
            store.remove(state.identity);
            return QObject::tr("A file the container reads changed while it was baked.");
        }
        return failed;
    }
    Subject subject(request, target, store);

    QString error;
    if (!store.begin(state.identity, &error)) {
        return error;
    }
    // One frame is packed and written while the next one is simulated.
    std::future<QString> writing;
    const auto written = [&writing] { return writing.valid() ? writing.get() : QString(); };
    int done = 0;
    bool bodies = false;
    for (std::int32_t step = 0; step <= state.last && error.isEmpty() && !cancel; ++step) {
        const Subject::Moment moment = subject.at(step, &error);
        auto frame = std::make_shared<SimulationFrame>();
        RigidFrameHandle rigid;
        if (!moment.recipe || !subject.frames().simulate(*moment.recipe, moment.node, *moment.media, frame.get(), &rigid, &error)) {
            break;
        }
        bodies = rigid != nullptr;
        error = written();
        writing = std::async(std::launch::async, [&store, identity = state.identity, frame, rigid] {
            QString failed;
            if (store.write(identity, *frame, &failed) && rigid) {
                store.writeBodies(identity, *rigid, &failed);
            }
            return failed;
        });
        if (frame->pages) { // the next step changes them where they lie
            error = written();
        }
        progress(++done, state.last + 1);
    }
    const QString last = written();
    error = error.isEmpty() ? last : error;
    FileStamps::shared().refresh();
    if (error.isEmpty() && !cancel && stateOf(*subject.clip(), target.nodeId, format, store).identity != state.identity) {
        error = QObject::tr("A file the simulation reads changed while it was baked.");
    }
    if (cancel || !error.isEmpty() || !store.finish({state.identity, state.last, owner, false, 0, bodies}, &error)) {
        store.remove(state.identity);
    }
    return error;
}

SimulationBaker::Surfaces SimulationBaker::surfacesOf(const VideoExportRequest& request, const Target& target, SimulationStore& store) {
    return [request = std::make_shared<const VideoExportRequest>(request), target, &store, subject = std::shared_ptr<Subject>()](std::int32_t step, QString* error) mutable {
        subject = subject ? subject : std::make_shared<Subject>(*request, target, store);
        const Subject::Moment moment = subject->at(step, error);
        return moment.recipe ? subject->frames().meshesOf(*moment.recipe, moment.node, *moment.media, error) : nullptr;
    };
}

bool SimulationBaker::isSequence(const QString& path) { return !path.endsWith(QStringLiteral(".abc"), Qt::CaseInsensitive); }

QString SimulationBaker::fileOf(const QString& path, int number) {
    const QFileInfo target(path);
    return target.dir().filePath(QStringLiteral("%1.%2.vdb").arg(target.completeBaseName(), QStringLiteral("%1").arg(number, 4, 10, QLatin1Char('0'))));
}

QString SimulationBaker::exportBake(const SimulationStore& store, const SimulationStore::Bake& bake, const Surfaces& surfaces, const QString& path,
                                    const Numbering& numbering, const std::atomic<bool>& cancel, const Progress& progress) {
    QString error;
    if (!bake) {
        return QObject::tr("The simulation is not baked.");
    }
    SurfaceSequence sequence;
    const bool meshes = !isSequence(path);
    if (meshes && !sequence.begin(path, numbering.framesPerSecond, numbering.first, &error)) {
        return error;
    }
    for (std::int32_t step = 0; step <= bake.last && !cancel; ++step) {
        const std::shared_ptr<const SimulationFrame> frame = meshes ? nullptr : store.load(bake.identity, step, &error);
        const SimulationMeshesHandle seen = meshes || (frame && !frame->liquid.isEmpty()) ? surfaces(step, &error) : nullptr;
        const bool written = meshes ? seen && sequence.add(*seen, &error)
                                    : frame && (seen || frame->liquid.isEmpty()) && writeVolumeFile(fileOf(path, numbering.first + step), *frame, seen ? &seen->liquid : nullptr, &error);
        if (!written) {
            return error;
        }
        progress(step + 1, bake.last + 1);
    }
    return meshes && !cancel && !sequence.finish(&error) ? error : QString();
}
