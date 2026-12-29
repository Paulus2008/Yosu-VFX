#pragma once

#include "VideoExportRequest.h"
#include "backend/Export/Pipeline/ExportPipeline.h"

#include <QObject>

#include <atomic>
#include <memory>

// Writes a request to a file. One that is written in parts does not end with a failure: it
// goes on after its last finished part, on a GPU that is empty again, with smaller parts and
// less RAM for the caches, until it stops VideoExportRequest::mostTries times at the same
// place. After a crash of the graphics driver it waits for the driver; the last tries are
// composed by the CPU. Simulations go on from their states in RAM and on the drive. GUI thread.
class VideoExport final : public QObject {
public:
    // Events: on threads of the pipeline, `finished` once at the very end.
    VideoExport(VideoExportRequest request, QString path, ExportPipeline::Events events);
    ~VideoExport() override;

    void start() { pipeline_->start(); }
    void cancel() noexcept;
    qint64 encodedFrames() const noexcept { return pipeline_->encodedFrames(); }
    qint64 resumedFrames() const noexcept { return pipeline_->resumedFrames(); }
    int restarts() const noexcept { return restarts_; }
    int tries() const noexcept { return tries_; } // that failed at the same place
    // After `finished`: it gave up, what is done stays for the next start.
    bool gaveUp() const noexcept { return gaveUp_; }
    // After `finished`.
    const ExportPipeline::Result& result() const noexcept { return result_; }

private:
    std::unique_ptr<ExportPipeline> pipeline() const;
    void ended(); // on a thread of the pipeline
    void goOn();

    VideoExportRequest request_;
    const QString path_;
    const ExportPipeline::Events events_;
    qint64 reached_ = -1; // the first frame of the last try
    int tries_ = 0;       // from there
    int restarts_ = 0;
    int waits_ = 0;    // for the driver, this time
    bool gaveUp_ = false;
    bool onCpu_ = false; // the GPU has crashed at every try
    std::shared_ptr<SimulationStates::Saved> simulations_;
    ExportPipeline::Result result_;
    std::atomic<bool> cancelled_{false};
    std::unique_ptr<ExportPipeline> pipeline_; // goes first
};

// Not started yet; null: there are no frames. GUI thread, or one that waits for `finished`
// if the request is not written in parts.
std::unique_ptr<VideoExport> makeVideoExport(VideoExportRequest request, const QString& path, ExportPipeline::Events events);
