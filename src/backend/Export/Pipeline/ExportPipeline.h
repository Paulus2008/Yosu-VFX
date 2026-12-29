#pragma once

#include "backend/Captions/TimedText.h"
#include "backend/Color/ColorManagement.h"
#include "backend/Concurrency/IndexPool.h"
#include "backend/Concurrency/StageQueue.h"
#include "backend/Export/Format/ExportFormat.h"
#include "backend/Export/Format/ExportLayer.h"
#include "backend/Export/Render/VulkanExportRenderer.h"
#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/Time/RationalTime.h"

#include <QImage>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

class CpuExportRenderer;
class MemoryTierManager;
class VideoEncoder;
class VulkanHostFramePool;

// One output frame, or one layer of it, on its way through the stages.
struct ExportJob {
    // A 3D render of the composition: it needs the GPU, so stage 2 fills
    // slot `slot` of primaryMedia (or secondaryMedia).
    struct Scene {
        bool secondary = false;
        std::size_t slot = 0;
        EffectMediaRequest request;
        std::shared_ptr<const SceneFootage> footage; // of the pictures it wears; never null
    };
    qint64 frame = 0;
    bool last = true;   // layer of the frame
    bool empty = false; // no clip here, or it does not have the layer
    ExportComposition picture;
    std::vector<Scene> scenes;
    // Deep export: samples instead of a picture (`empty`: a frame without any).
    std::optional<Scene> deep;
    std::vector<float> audio; // interleaved, the samples of this frame
};

// Stage 1, supplied by the owner of the timeline: decoded pictures, the
// composition and the audio slice of each frame.
class ExportFrameProducer {
public:
    virtual ~ExportFrameProducer() = default;
    // Once, before the file is created: sources that are missing fail here.
    // `layers` holds the picture; what else a frame has is added.
    // `cancelled` ends what takes long.
    virtual bool prepare(std::vector<ExportLayer>* layers, const std::atomic<bool>& cancelled, QString* error) = 0;
    // The frames in order, of each its layers in order (0 = the picture,
    // which brings the audio). Decoders write into `memory` (may be null).
    virtual bool produce(qint64 frame, std::size_t layer, const std::shared_ptr<VulkanHostFramePool>& memory,
                         ExportJob* job, QString* error) = 0;
};

struct ExportPipelineSettings {
    QString path;
    ExportFormat format;
    FrameRate frameRate{24, 1};
    qint64 totalFrames = 0;
    bool audio = false;
    ColorTransformRequest color;
    QString timecode; // ExportDelivery::timecode
    // For a stream or a file beside the export, as ExportFormat::captions says.
    TimedTexts captions;
    QString captionLanguage;
    SceneFrameSource::Settings scenes;
    bool gpu = true; // false: always the CPU renderer
    // Not empty: in parts (PartedVideoEncoder), of a video file. Of everything that is exported.
    QByteArray partsKey;
    int parts = 0; // so many of the same length, 0 = a new one every partSeconds
    double partSeconds = 120.0;
    // Most RAM for states of simulations and cached frames meanwhile, 0 = what the user allows
    // the caches: a film runs forwards and hardly needs them again, pictures and encoder do.
    std::uint64_t mostHostBytes = std::uint64_t(3) << 30;
    // What an export that stopped had simulated (takeSimulations()).
    std::shared_ptr<SimulationStates::Saved> simulations;
};

// Exports a timeline with three threads that work at the same time, each on
// another frame:
//
//   1 decode   ExportFrameProducer: pictures of frame N + 2 into GPU-readable
//              memory, its composition and audio
//   2 render   records and submits frame N + 1 (VulkanExportRenderer, up to
//              three frames in flight), 3D renders
//   3 encode   waits for the GPU, encodes frame N from the memory the GPU
//              wrote (NVENC: from VRAM), writes the file
//
// Between them are lock-free rings of fixed size (StageQueue), so memory
// does not grow with the timeline and the slowest stage sets the pace. The
// layers of a frame (EXR) go through one after the other, so it does not grow
// with their number either. The
// calling thread never waits: it polls progress() and gets `finished`.
class ExportPipeline final {
public:
    struct Result {
        bool succeeded = false;
        bool cancelled = false;
        QString error;
        qint64 gpuFrames = 0;
        qint64 cpuFrames = 0;
        bool usedEffects = false;
        bool deviceMemory = false; // NVENC read the frames from VRAM
        QString colorPath;
        bool driverCrashed = false; // that is why it failed
    };
    // Called on threads of the pipeline: a line for the user, and once at
    // the end, when the file is closed (or removed after a failure).
    struct Events {
        std::function<void(const QString&)> status;
        std::function<void()> finished;
    };

    ExportPipeline(ExportPipelineSettings settings, std::unique_ptr<ExportFrameProducer> producer, Events events);
    // Cancels and waits for the threads.
    ~ExportPipeline();
    ExportPipeline(const ExportPipeline&) = delete;
    ExportPipeline& operator=(const ExportPipeline&) = delete;

    // After start(): frames an export that stopped had finished.
    qint64 resumedFrames() const noexcept { return resumed_.load(std::memory_order_relaxed); }
    // On the GUI thread, once (the first use of Vulkan needs it).
    void start();
    // Returns at once; `finished` follows. No file is left.
    void cancel() noexcept;
    qint64 encodedFrames() const noexcept { return encoded_.load(std::memory_order_relaxed); }
    // After `finished`.
    const Result& result() const noexcept { return result_; }
    // After `finished`: for the next one, see ExportPipelineSettings::simulations.
    std::shared_ptr<SimulationStates::Saved> takeSimulations() { return scenes_ ? scenes_->takeSimulations() : simulated_; }

private:
    // A rendered frame: on the GPU (ticket) or from the CPU (image).
    struct Rendered {
        qint64 frame = 0;
        bool last = true;
        VulkanExportRenderer::Ticket ticket;
        QImage image;
        std::shared_ptr<const DeepImage> deep;
        std::vector<float> audio;
    };
    // What the encoder told the renderer.
    struct Encoder {
        std::optional<ExportPixelLayout> layout;
        bool deviceMemory = false;
        int heldFrames = 0;
    };

    void decode();
    void render();
    void encode();
    bool openEncoder(QString* error);
    bool encodeFrame(Rendered& frame, QString* error);
    bool writeCaptionFile(QString* error) const;
    std::shared_ptr<const DeepImage> samplesOf(const ExportJob& job, QString* error);
    SceneFrameSource& scenes();
    // The 3D renderer lets go of everything, the caches of half: false if that was tried for
    // this frame, and it ends here.
    bool startOver(qint64 frame, const QString& why);
    bool configureRenderer(const Encoder& encoder);
    void fail(const QString& error);
    void stop() noexcept;

    const ExportPipelineSettings settings_;
    const std::unique_ptr<ExportFrameProducer> producer_;
    const Events events_;
    std::shared_ptr<VulkanContext> context_;
    std::shared_ptr<VulkanHostFramePool> memory_;
    std::shared_ptr<SimulationStates::Saved> simulated_; // for the next of scenes_
    std::unique_ptr<CpuExportRenderer> cpu_;
    const int stallListener_;
    // Before the encoder: its frames give their memory back to the renderer.
    std::unique_ptr<VulkanExportRenderer> gpu_;
    std::unique_ptr<SceneFrameSource> scenes_; // stage 2
    qint64 again_ = -1; // the frame that was tried again last, stage 2
    std::uint64_t held_ = 0; // holdBack(), stage 2 after start()
    std::unique_ptr<VideoEncoder> encoder_;

    StageQueue<std::size_t> prepared_{1}; // layers of a frame
    StageQueue<Encoder> opened_{1};
    StageQueue<ExportJob> decoded_{2};
    StageQueue<Rendered> rendered_{VulkanExportRenderer::FramesInFlight};

    qint64 first_ = 0; // frame; written before prepared_ has something
    std::shared_ptr<MemoryTierManager> caches_; // held back while this is there

    std::atomic<qint64> encoded_{0};
    std::atomic<qint64> resumed_{0};
    std::atomic<bool> stopping_{false};
    std::atomic<bool> cancelled_{false};
    std::mutex errorMutex_;
    QString error_; // the first failure
    Result result_; // gpuFrames, cpuFrames ...: written by stage 2, read after it ended
    std::thread decodeThread_;
    std::thread renderThread_;
    std::thread encodeThread_;
};
