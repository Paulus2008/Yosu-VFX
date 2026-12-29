#include "TimelineFrameProducer.h"

#include "TimelineAudioMix.h"

#include "backend/Effects/Stack/MatteRequest.h"
#include "backend/Effects/Stack/PlateRequest.h"
#include "backend/Export/Audio/LoudnessNormalizer.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/RenderCore/Frames/VulkanHostFramePool.h"

#include <QFileInfo>
#include <QObject>

#include <algorithm>
#include <utility>

namespace {

constexpr int SampleRate = 48000;
constexpr std::size_t MaximumSessions = 6; // and one per layer
// A session nobody used for this many frames is closed: decoders of large
// pictures hold a lot of memory.
constexpr qint64 SessionIdleFrames = 48;

const QString VideoType = QStringLiteral("video");

QSize sizeOf(const ExportFrameSource& source) {
    return source.video ? source.video->outputSize() : source.image.size();
}

} // namespace

TimelineFrameProducer::TimelineFrameProducer(VideoExportRequest request, std::function<void(const QString&)> status)
    : request_(std::move(request)), linear_(ColorManagement::instance().working(request_.color).linear),
      working_(ColorManagement::instance().working(request_.color).identity), status_(std::move(status)) {
    if (exportCodecSpec(request_.format.codec).imageSequence) {
        return; // no sound beside pictures
    }
    AudioMixPlan audio = timelineAudioMix(request_.timeline, request_.audioMix, request_.frameRate, SampleRate);
    if (audio.clips.empty()) {
        return;
    }
    SpeakerLayout& layout = request_.format.audio.layout;
    if (request_.format.audio.targetLufs) {
        LoudnessNormalizer::prepare(audio);
    }
    audioMix_ = std::make_unique<OfflineMix>(std::move(audio), layout);
    // A layout the project does not have becomes its stereo downmix.
    layout = audioMix_->outputChannels() == speakerCount(layout) ? layout : SpeakerLayout::Stereo;
}

TimelineFrameProducer::~TimelineFrameProducer() = default;

bool TimelineFrameProducer::prepare(std::vector<ExportLayer>* layers, const std::atomic<bool>& cancelled, QString* error) {
    if (audioMix_ && !audioMix_->checkSources(error)) {
        *error = QObject::tr("Audio decode failed: %1").arg(*error);
        return false;
    }
    if (const std::optional<float> target = request_.format.audio.targetLufs; audioMix_ && target) {
        status_(QObject::tr("Measuring the loudness of the mix..."));
        const std::optional<float> trim = LoudnessNormalizer::trimFor(
            audioMix_->plan(), request_.format.audio.layout, OfflineMix::Form::Mix,
            request_.frameRate.timeOfFrame(request_.totalFrames).roundScaled(SampleRate), *target,
            [&cancelled](double) { return !cancelled.load(std::memory_order_acquire); }, error);
        if (!trim) {
            *error = error->isEmpty() ? QObject::tr("Export canceled.")
                                      : QObject::tr("Audio decode failed: %1").arg(*error);
            return false;
        }
        audioMix_->setTrim(*trim);
    }
    const ExportExr::Layers wanted = request_.format.exr.layers;
    if (wanted == ExportExr::Layers::Parts || wanted == ExportExr::Layers::OnePart) {
        layers_ = TimelineLayers(request_.timeline, request_.frameRate);
        layers->insert(layers->end(), layers_.layers().begin(), layers_.layers().end());
    }
    layers->front().data = request_.bakesGraph;
    return true;
}

bool TimelineFrameProducer::produce(qint64 frame, std::size_t layer, const std::shared_ptr<VulkanHostFramePool>& memory,
                                    ExportJob* job, QString* error) {
    frame_ = frame;
    memory_ = memory;
    const TimelineFrameLayers layers = request_.timeline.layersAt(static_cast<int>(frame));
    TimelineComposer::Format format;
    format.rate = request_.frameRate;
    format.picture = [this](const QString& path) { return request_.pictures.value(path); };
    format.effectsOnCanvas = request_.effectsOnCanvas;
    format.timelineSize = request_.timelineSize;
    format.linear = linear_;
    format.working = working_;
    if (layer > 0) {
        return produceLayer(layers, layer - 1, format, job, error);
    }
    const bool samples = request_.format.exr.layers == ExportExr::Layers::Deep;
    if (request_.bakesGraph && !samples) {
        return produceGraph(layers, layers.primary && layers.primary->effects ? layers.primary->effects.get() : nullptr, true, format, job, error);
    }
    if (!(samples ? produceSamples(layers, format, job, error) : producePicture(layers, format, job, error))) {
        return false;
    }
    closeIdleSessions();
    return mixAudio(&job->audio, error);
}

bool TimelineFrameProducer::producePicture(const TimelineFrameLayers& layers, const TimelineComposer::Format& shared,
                                           ExportJob* job, QString* error) {
    ExportComposition& picture = job->picture;
    job->empty = layers.primary == nullptr && layers.caption < 0;
    if (job->empty) {
        return true;
    }
    if (!layers.primary) { // captions over nothing
        picture.primary.image = QImage(16, 16, QImage::Format_RGBA8888);
        picture.primary.image.fill(Qt::transparent);
    }
    if ((layers.primary && !frameSource(*layers.primary, &picture.primary, error)) ||
        (layers.secondary && !frameSource(*layers.secondary, &picture.secondary, error))) {
        return false;
    }
    if (layers.overNothing) {
        picture.secondary = picture.primary; // only its size counts (EffectChain::blank)
    }
    // Clip effects (clip time), dissolve share, timeline effects; the canvas
    // is the output frame.
    TimelineComposer::Format format = shared;
    format.primarySize = sizeOf(picture.primary);
    format.secondarySize = sizeOf(picture.secondary);
    FrameComposition& composition = picture.composition;
    composition = TimelineComposer::compose(layers, static_cast<int>(frame_), request_.totalFrames, request_.effects,
                                            request_.format.resolution, format);
    composition.hasSecondary = composition.hasSecondary && !picture.secondary.isNull();
    if (!mediaSources(composition.primaryMedia(), layers.primary, false, job, error) ||
        (composition.hasSecondary && !mediaSources(composition.secondary.chain().media(), layers.secondary, true, job, error))) {
        *error = QObject::tr("Timeline frame %1, %2").arg(frame_).arg(*error);
        return false;
    }
    return true;
}

bool TimelineFrameProducer::produceSamples(const TimelineFrameLayers& layers, const TimelineComposer::Format& format, ExportJob* job,
                                           QString* error) {
    const TimelineClip* clip = layers.primary;
    job->empty = clip == nullptr;
    if (job->empty) {
        return true;
    }
    const EffectChain chain = TimelineComposer::composeDeep(*clip, static_cast<int>(frame_), request_.format.resolution, format);
    if (chain.media().empty()) {
        *error = QObject::tr("Timeline frame %1: the graph of \"%2\" hands no deep samples to Media Out (a deep node, Deep To Image or "
                             "Render 3D there does).").arg(frame_).arg(QFileInfo(QString::fromStdString(clip->sourcePath)).fileName());
        return false;
    }
    const EffectMediaRequest& request = chain.media().front();
    std::shared_ptr<const SceneFootage> footage = sceneFootage(request.worn(), clip, error);
    if (!footage) {
        *error = QObject::tr("Timeline frame %1, %2").arg(frame_).arg(*error);
        return false;
    }
    job->deep = ExportJob::Scene{false, 0, request, std::move(footage)};
    return true;
}

bool TimelineFrameProducer::produceLayer(const TimelineFrameLayers& layers, std::size_t layer,
                                         const TimelineComposer::Format& shared, ExportJob* job, QString* error) {
    if (!produceGraph(layers, layers.primary ? layers_.graphOf(layers.primary->id, layer) : nullptr, layers_.layers()[layer].data, shared, job, error)) {
        *error = QObject::tr("Layer \"%1\": %2").arg(layers_.layers()[layer].name, *error);
        return false;
    }
    // The next frame wants another picture of a layer: at 8K each is half a
    // gigabyte.
    for (Session& session : sessions_) {
        if (!MediaAddress::parse(session.path).layer.isEmpty()) {
            std::fill(std::begin(session.recent), std::end(session.recent), Session::Decoded());
        }
    }
    return true;
}

bool TimelineFrameProducer::produceGraph(const TimelineFrameLayers& layers, const EffectStack* graph, bool data,
                                         const TimelineComposer::Format& shared, ExportJob* job, QString* error) {
    ExportComposition& picture = job->picture;
    picture.data = data;
    job->empty = graph == nullptr;
    if (job->empty) {
        return true;
    }
    if (!frameSource(*layers.primary, &picture.primary, error)) {
        return false;
    }
    TimelineComposer::Format format = shared;
    format.primarySize = sizeOf(picture.primary);
    picture.composition = TimelineComposer::composeLayer(*layers.primary, *graph, static_cast<int>(frame_),
                                                         request_.format.resolution, format);
    if (!mediaSources(picture.composition.primaryMedia(), layers.primary, false, job, error)) {
        *error = QObject::tr("Timeline frame %1, %2").arg(frame_).arg(*error);
        return false;
    }
    return true;
}

const TimelineClip* TimelineFrameProducer::clip(int id) const {
    const std::vector<TimelineClip>& clips = request_.timeline.clips();
    const auto found = std::find_if(clips.begin(), clips.end(), [id](const TimelineClip& clip) { return clip.id == id; });
    return found == clips.end() ? nullptr : &*found;
}

std::shared_ptr<const SceneFootage> TimelineFrameProducer::footageOf(qint64 frame, const TimelineClip& clip,
                                                                     const std::vector<ScenePictureSource>& pictures, QString* error) {
    frame_ = frame;
    closeIdleSessions();
    return sceneFootage(pictures, &clip, error);
}

void TimelineFrameProducer::closeIdleSessions() {
    sessions_.erase(std::remove_if(sessions_.begin(), sessions_.end(),
                                   [this](const Session& session) { return frame_ - session.lastFrame > SessionIdleFrames; }),
                    sessions_.end());
}

bool TimelineFrameProducer::mixAudio(std::vector<float>* samples, QString* error) {
    if (!audioMix_) {
        return true;
    }
    // The samples up to the start of the next frame, exact at every rate.
    const qint64 first = request_.frameRate.timeOfFrame(frame_).roundScaled(SampleRate);
    const qint64 end = request_.frameRate.timeOfFrame(frame_ + 1).roundScaled(SampleRate);
    const auto channels = static_cast<std::size_t>(audioMix_->outputChannels());
    if (!heard_ && first > 0) {
        // An export that goes on: limiter, filters and rooms have to know what was before.
        std::vector<float> before(static_cast<std::size_t>(OfflineMix::BlockFrames) * channels);
        for (qint64 at = std::max<qint64>(0, first - 10 * SampleRate); at < first; at += OfflineMix::BlockFrames) {
            if (!audioMix_->render(at, static_cast<int>(std::min<qint64>(OfflineMix::BlockFrames, first - at)), before.data())) {
                *error = QObject::tr("Audio decode failed: %1").arg(audioMix_->error());
                return false;
            }
        }
    }
    heard_ = true;
    samples->resize(static_cast<std::size_t>(end - first) * channels);
    for (qint64 at = first; at < end; at += OfflineMix::BlockFrames) {
        const auto count = static_cast<int>(std::min<qint64>(OfflineMix::BlockFrames, end - at));
        if (!audioMix_->render(at, count, samples->data() + static_cast<std::size_t>(at - first) * channels)) {
            *error = QObject::tr("Audio decode failed: %1").arg(audioMix_->error());
            return false;
        }
    }
    return true;
}

bool TimelineFrameProducer::frameSource(const TimelineClip& clip, ExportFrameSource* source, QString* error) {
    const QString path = QString::fromStdString(clip.sourcePath);
    SourceFrameMapping mapping;
    const FrameRate sourceRate = clip.sourceRate.isValid() ? clip.sourceRate : request_.frameRate;
    if (request_.mediaTypes.value(path) == VideoType) {
        // Exact mapping into the clip's own timebase; the conversion rule
        // decides between repeat/drop and frame blending. Dissolve partners
        // may lie outside their clip: before the source start the first frame
        // is held (the length clamp holds the last).
        const RationalTime sourceTime =
            std::max(clip.sourceTimeAt(static_cast<int>(frame_), request_.frameRate), RationalTime());
        mapping = mapToSourceFrame(sourceTime, sourceRate, clip.retime.sampling.value_or(request_.frameRateConversion),
                                   clip.sourceFrameCount);
    }
    if (!pictureAt(path, mapping, sourceRate, source, error)) {
        return false;
    }
    if (source->isNull()) {
        *error = QObject::tr("Could not render timeline frame %1.").arg(frame_);
        return false;
    }
    return true;
}

bool TimelineFrameProducer::mediaSources(const std::vector<EffectMediaRequest>& requests, const TimelineClip* clip,
                                         bool secondary, ExportJob* job, QString* error) {
    std::vector<ExportFrameSource>& sources = secondary ? job->picture.secondaryMedia : job->picture.primaryMedia;
    sources.resize(requests.size());
    for (std::size_t slot = 0; slot < requests.size(); ++slot) {
        const EffectMediaRequest& media = requests[slot];
        if (media.isRendered()) {
            std::shared_ptr<const SceneFootage> footage = sceneFootage(media.worn(), clip, error);
            if (!footage) {
                return false;
            }
            job->scenes.push_back({secondary, slot, media, std::move(footage)});
            continue;
        }
        if (media.isTable()) {
            continue; // the effects bring them along
        }
        if (!mediaSource(media, clip, &sources[slot], error)) {
            return false;
        }
    }
    return true;
}

bool TimelineFrameProducer::isVideo(const QString& path) const {
    return request_.mediaTypes.value(path) == VideoType || MediaAddress::isBaked(path);
}

bool TimelineFrameProducer::mediaSource(const EffectMediaRequest& media, const TimelineClip* clip,
                                        ExportFrameSource* source, QString* error) {
    if (media.isAnalysis()) {
        return analysisPicture(media, clip, source, error);
    }
    SourceFrameMapping mapping;
    FrameRate rate = request_.frameRate;
    const QString file = MediaAddress::sourceOf(media.media);
    if (isVideo(file)) {
        // The timeline's rule for other rates, as for clips and as in the
        // viewer. Unknown time base: the timeline rate, length open.
        const MediaTimebase timebase = request_.mediaTimebases.value(file, MediaTimebase{request_.frameRate, 0});
        mapping = TimelineComposer::mediaFrame(media, request_.frameRate, timebase, request_.frameRateConversion);
        rate = timebase.rate;
    }
    return pictureAt(media.media, mapping, rate, source, error);
}

std::shared_ptr<const SceneFootage> TimelineFrameProducer::sceneFootage(const std::vector<ScenePictureSource>& pictures,
                                                                        const TimelineClip* clip, QString* error) {
    auto footage = std::make_shared<SceneFootage>();
    for (const ScenePictureSource& picture : pictures) {
        std::vector<SceneMedia>& media = footage->pictures.emplace_back();
        for (const EffectMediaRequest& request : picture.chain->media()) {
            SceneMedia& entry = media.emplace_back();
            if (request.isRendered()) {
                entry.scene = sceneFootage(request.worn(), clip, error);
                if (!entry.scene) {
                    return nullptr;
                }
            } else if (!request.isTable()) {
                ExportFrameSource source;
                if (!mediaSource(request, clip, &source, error)) {
                    return nullptr;
                }
                entry.frame = source.video;
                if (!entry.frame && !source.image.isNull()) {
                    // A still is packed once: the same pixels at the same place are
                    // one texture for all frames.
                    std::shared_ptr<const VideoFrameDescriptor>& packed = stillPictures_[request.media];
                    const bool still = request_.stillMedia.contains(request.media) && !request.isAnalysis();
                    if (!packed || !still) {
                        packed = VideoFrameDescriptor::fromImage(source.image);
                    }
                    auto image = std::make_shared<VideoFrameDescriptor>(*packed); // shares the pixels
                    if (source.workingSpace) {
                        image->colorState = VideoFrameDescriptor::ColorState::Working;
                    }
                    entry.frame = std::move(image);
                }
            }
        }
    }
    return footage;
}

bool TimelineFrameProducer::analysisPicture(const EffectMediaRequest& request, const TimelineClip* clip,
                                            ExportFrameSource* source, QString* error) {
    QString path = request.matte ? request.matte->footage : request.plate->footage;
    MediaTimebase timebase = request_.mediaTimebases.value(path);
    if (path.isEmpty() && clip) {
        path = QString::fromStdString(clip->sourcePath);
        timebase = {clip->sourceRate, clip->sourceFrameCount};
    }
    if (!analyses_) {
        analyses_ = std::make_unique<FrameAnalyses>(nullptr, [this](bool loading) {
            status_(loading ? QObject::tr("Initializing AI engine…") : QObject::tr("Encoding..."));
        });
    }
    const AnalysisRequest analysis(
        request, AnalysisFootage::of(path, request_.stillMedia.value(path), timebase, request_.frameRate,
                                     request_.frameRateConversion, request_.color));
    source->video = analyses_->compute(analysis, error);
    source->workingSpace = true;
    if (!source->video) {
        // The export stops: never an unkeyed frame.
        *error = QObject::tr("%1: %2").arg(
            request.isMatte() ? QObject::tr("AI Core Matte") : QObject::tr("Clean Plate"), *error);
        return false;
    }
    return true;
}

bool TimelineFrameProducer::pictureAt(const QString& path, const SourceFrameMapping& mapping,
                                      const FrameRate& sourceRate, ExportFrameSource* source, QString* error) {
    const auto still = request_.stillMedia.constFind(path);
    if (still != request_.stillMedia.cend()) {
        source->image = still.value();
        source->workingSpace = source->image.format() == QImage::Format_RGBA32FPx4; // EXR: scene-linear
        return true;
    }
    // A layer of a still is read like a sequence of one picture.
    const QString file = MediaAddress::sourceOf(path);
    if (file == path && !isVideo(path)) {
        return true;
    }
    const Picture first = decode(path, mapping.frameTime.toMicroseconds(), mapping.frame, error);
    if (!first || !mapping.needsBlend() || first->deep) { // samples do not mix
        // Decoded YUV goes to the GPU as is (4:4:4, 10/12 bit and alpha kept).
        source->video = first;
        return first != nullptr;
    }
    // Two source frames mixed in float on the CPU; the result is composed and
    // colour-converted like any other picture.
    const Picture next =
        decode(path, sourceRate.timeOfFrame(mapping.nextFrame).toMicroseconds(), mapping.nextFrame, error);
    if (!next) {
        return false;
    }
    source->workingSpace = first->colorState == VideoFrameDescriptor::ColorState::Working;
    const bool deep = request_.format.bitDepth > 8 || source->workingSpace;
    source->image = CpuVideoFrameRenderer::blendFrames(CpuVideoFrameRenderer::renderVideoFrame(*first, deep),
                                                       CpuVideoFrameRenderer::renderVideoFrame(*next, deep),
                                                       mapping.blend);
    return true;
}

TimelineFrameProducer::Session* TimelineFrameProducer::sessionFor(const QString& path, qint64 positionUs,
                                                                  QString* error) {
    const auto usable = [&](const auto& accepts) -> Session* {
        const auto found = std::find_if(sessions_.begin(), sessions_.end(), [&](const Session& session) {
            return session.path == path && accepts(session);
        });
        return found == sessions_.end() ? nullptr : &*found;
    };
    // Where the picture still is, else where decoding on reaches it, else one
    // that neither this frame nor the one before needs.
    Session* session = usable([&](const Session& entry) {
        return std::any_of(std::begin(entry.recent), std::end(entry.recent), [&](const Session::Decoded& decoded) {
            return decoded.picture && (decoded.positionUs == positionUs || decoded.frame.covers(positionUs));
        });
    });
    if (!session) {
        session = usable([&](const Session& entry) { return entry.decoder->continuesTo(positionUs); });
    }
    if (!session) {
        session = usable([&](const Session& entry) { return entry.lastFrame < frame_ - 1; });
    }
    if (session) {
        return session;
    }
    if (sessions_.size() >= MaximumSessions + layers_.layers().size()) {
        sessions_.erase(std::min_element(sessions_.begin(), sessions_.end(), [](const Session& a, const Session& b) {
            return a.lastFrame < b.lastFrame;
        }));
    }
    Session opened;
    opened.path = path;
    VideoStreamDecoder::Options options;
    options.allocator = memory_;
    opened.decoder = std::make_unique<VideoStreamDecoder>(std::move(options));
    if (!opened.decoder->open(path, error)) {
        return nullptr;
    }
    sessions_.push_back(std::move(opened));
    return &sessions_.back();
}

TimelineFrameProducer::Picture TimelineFrameProducer::decode(const QString& path, qint64 positionUs,
                                                             qint64 sourceFrame, QString* error) {
    positionUs = std::max<qint64>(0, positionUs);
    if (Session* session = sessionFor(path, positionUs, error)) {
        session->lastFrame = frame_;
        for (Session::Decoded& decoded : session->recent) {
            if (decoded.picture && (decoded.positionUs == positionUs || decoded.frame.covers(positionUs))) {
                return decoded.picture;
            }
        }
        Session::Decoded decoded;
        decoded.positionUs = positionUs;
        if (session->decoder->frameAt(positionUs, &decoded.frame, error)) {
            decoded.picture = std::make_shared<const VideoFrameDescriptor>(decoded.frame.picture);
            session->recent[1] = std::move(session->recent[0]);
            session->recent[0] = std::move(decoded);
            return session->recent[0].picture;
        }
    }
    *error = QObject::tr("Could not decode frame %1 from %2. %3")
                 .arg(sourceFrame).arg(MediaAddress::displayName(path), *error).trimmed();
    return nullptr;
}
