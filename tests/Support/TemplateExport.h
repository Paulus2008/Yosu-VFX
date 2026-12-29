#pragma once

// Clips of one still with graphs of their own, through the real export into a file.

#include "App/Export/TimelineFrameProducer.h"
#include "Support/StartingTracks.h"
#include "Support/TestCheck.h"
#include "backend/Export/Pipeline/ExportPipeline.h"
#include "backend/Scene3D/Graph/SceneHost.h"
#include "backend/Scene3D/Import/SceneAssetCache.h"

#include <QElapsedTimer>
#include <QTest>

#include <atomic>
#include <memory>
#include <vector>

namespace fxtest {

// Every graph for `length` frames, one after the other. Returns the seconds it took.
inline double exportGraphs(const QString& path, const QImage& below, const std::vector<EffectStack>& graphs, int length, const FrameRate& rate) {
    // As the window does: a lens flare asks where the 3D lights are.
    auto host = std::make_shared<SceneHost>();
    host->evaluate = [assets = std::make_shared<SceneAssetCache>()](const SceneRecipe& recipe) { return evaluateRecipe(recipe, *assets, SceneImportOptions()); };
    SceneHost::setShared(std::move(host));
    const QString still = QStringLiteral("below.png");
    std::vector<TimelineClip> clips;
    for (std::size_t i = 0; i < graphs.size(); ++i) {
        TimelineClip clip;
        clip.id = static_cast<int>(i) + 1;
        clip.trackId = FirstVideoTrack;
        clip.sourcePath = still.toStdString();
        clip.startFrame = static_cast<int>(i) * length;
        clip.durationFrames = length;
        clip.sourceRate = rate;
        clip.effects = std::make_shared<const EffectStack>(graphs[i]);
        clips.push_back(std::move(clip));
    }
    VideoExportRequest request;
    request.stillMedia.insert(still, below);
    request.mediaTypes.insert(still, QStringLiteral("image"));
    request.timeline = TimelineModel::of(std::move(clips));
    request.totalFrames = static_cast<int>(graphs.size()) * length;
    request.frameRate = rate;
    request.timelineSize = below.size();
    request.format.codec = ExportCodec::ProRes422HQ;
    request.format.bitDepth = 10;
    request.format.resolution = below.size();
    request.format = request.format.normalized();

    ExportPipelineSettings settings;
    settings.path = path;
    settings.format = request.format;
    settings.frameRate = request.frameRate;
    settings.totalFrames = request.totalFrames;
    settings.color = request.color;
    std::atomic<bool> finished{false};
    ExportPipeline::Events events;
    events.status = [](const QString&) {};
    events.finished = [&] { finished = true; };
    QElapsedTimer timer;
    timer.start();
    ExportPipeline pipeline(settings, std::make_unique<TimelineFrameProducer>(request, events.status), events);
    pipeline.start();
    require(QTest::qWaitFor([&] { return finished.load(); }, 300000), QStringLiteral("the export does not end"));
    require(pipeline.result().succeeded, pipeline.result().error);
    return static_cast<double>(timer.elapsed()) / 1000.0;
}

} // namespace fxtest
