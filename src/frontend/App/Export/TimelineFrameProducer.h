#pragma once

#include "TimelineLayers.h"
#include "VideoExportRequest.h"
#include "backend/Audio/Stream/OfflineMix.h"
#include "backend/Export/Pipeline/ExportPipeline.h"
#include "backend/FrameAnalysis/FrameAnalyses.h"
#include "backend/Viewer/Decode/VideoStreamDecoder.h"

#include <functional>
#include <memory>
#include <vector>

// Stage 1 of the video export: the frames of the timeline. Per frame the
// decoded pictures of the clips and media nodes, what is analysed for them
// (AI mattes, clean plates), the composition (TimelineComposer) and the
// samples of the mix. Used by one thread at a time.
class TimelineFrameProducer final : public ExportFrameProducer {
public:
    // `status`: a line for the user, from the producing thread.
    TimelineFrameProducer(VideoExportRequest request, std::function<void(const QString&)> status);
    ~TimelineFrameProducer() override;

    // As exported: the audio layout may become the stereo downmix.
    const ExportFormat& format() const noexcept { return request_.format; }
    const ColorTransformRequest& color() const noexcept { return request_.color; }
    bool hasAudio() const noexcept { return audioMix_ != nullptr; }

    bool prepare(std::vector<ExportLayer>* layers, const std::atomic<bool>& cancelled, QString* error) override;
    bool produce(qint64 frame, std::size_t layer, const std::shared_ptr<VulkanHostFramePool>& memory,
                 ExportJob* job, QString* error) override;

    // For a bake (Simulation/SimulationBaker.h): a clip of the request, and what the
    // surfaces and masks of a scene of it show at timeline frame `frame`.
    const TimelineClip* clip(int id) const;
    std::shared_ptr<const SceneFootage> footageOf(qint64 frame, const TimelineClip& clip, const std::vector<ScenePictureSource>& pictures,
                                                  QString* error);

private:
    using Picture = std::shared_ptr<const VideoFrameDescriptor>;
    // An open file at one place. A second place of the same file (dissolve,
    // media node) gets a session of its own, so neither seeks per frame.
    struct Session {
        QString path;
        std::unique_ptr<VideoStreamDecoder> decoder;
        qint64 lastFrame = -1; // timeline frame that used it last
        // The last two pictures: frame repeats and blending need no decode.
        struct Decoded {
            qint64 positionUs = -1;
            DecodedFrame frame;
            Picture picture;
        };
        Decoded recent[2];
    };

    bool producePicture(const TimelineFrameLayers& layers, const TimelineComposer::Format& format, ExportJob* job,
                        QString* error);
    // The samples of the topmost clip at Media Out.
    bool produceSamples(const TimelineFrameLayers& layers, const TimelineComposer::Format& format, ExportJob* job, QString* error);
    // One of layers_, of the primary clip.
    bool produceLayer(const TimelineFrameLayers& layers, std::size_t layer, const TimelineComposer::Format& format,
                      ExportJob* job, QString* error);
    // What `graph` puts out for the primary clip and nothing after it; `data`: as it is
    // in the working space.
    bool produceGraph(const TimelineFrameLayers& layers, const EffectStack* graph, bool data, const TimelineComposer::Format& format,
                      ExportJob* job, QString* error);
    bool isVideo(const QString& path) const;
    void closeIdleSessions();
    bool frameSource(const TimelineClip& clip, ExportFrameSource* source, QString* error);
    // Everything the pictures of a 3D scene are made from, scenes in them included.
    std::shared_ptr<const SceneFootage> sceneFootage(const std::vector<ScenePictureSource>& pictures, const TimelineClip* clip, QString* error);
    // A picture of the footage (not a scene, no table).
    bool mediaSource(const EffectMediaRequest& media, const TimelineClip* clip, ExportFrameSource* source, QString* error);
    bool mediaSources(const std::vector<EffectMediaRequest>& requests, const TimelineClip* clip, bool secondary,
                      ExportJob* job, QString* error);
    bool analysisPicture(const EffectMediaRequest& request, const TimelineClip* clip, ExportFrameSource* source,
                         QString* error);
    // Still or video `path` at `mapping` (frames of `sourceRate`), blended
    // when the mapping asks for it.
    bool pictureAt(const QString& path, const SourceFrameMapping& mapping, const FrameRate& sourceRate,
                   ExportFrameSource* source, QString* error);
    Picture decode(const QString& path, qint64 positionUs, qint64 sourceFrame, QString* error);
    Session* sessionFor(const QString& path, qint64 positionUs, QString* error);
    bool mixAudio(std::vector<float>* samples, QString* error);

    VideoExportRequest request_;
    bool linear_ = true; // the working space (TimelineComposer::Format::linear)
    std::uint64_t working_ = 0;
    std::function<void(const QString&)> status_;
    // The timeline mix in the file's layout (or its stereo downmix), read
    // from the files block by block; null without audio clips.
    std::unique_ptr<OfflineMix> audioMix_;
    bool heard_ = false; // something of it
    std::unique_ptr<FrameAnalyses> analyses_;
    std::vector<Session> sessions_;
    TimelineLayers layers_; // beside the picture (EXR)
    std::shared_ptr<VulkanHostFramePool> memory_;
    qint64 frame_ = 0; // being produced
    // The pictures of 3D surfaces, by media.
    QHash<QString, std::shared_ptr<const VideoFrameDescriptor>> stillPictures_;
};
