#include "MainWindow.h"

#include "backend/RenderCore/Device/DriverGuard.h"
#include "backend/RenderCore/Device/GpuWatch.h"

#include "About/AboutDialog.h"
#include "Audio/AudioMixerPanel.h"
#include "Audio/ProcessingPanel.h"
#include "Audio/RecordController.h"
#include "Audio/SoundBrowser.h"
#include "Audio/SpatialPanel.h"
#include "Color/ColorPanel.h"
#include "Color/GradeTools.h"
#include "Captions/CaptionPanel.h"
#include "Color/Scopes/ScopesPanel.h"
#include "Export/ExportCheckDialog.h"
#include "Effects/EffectNodeGraph.h"
#include "Effects/EffectsPanel.h"
#include "Effects/NodeViewerPanel.h"
#include "Effects/TimelineEffectsLibrary.h"
#include "Effects/CompositionWindow.h"
#include "Export/AudioExportDialog.h"
#include "Export/VideoExportDialog.h"
#include "Scripting/RenderJobs.h"
#include "Export/VideoExportOptionsDialog.h"
#include "App/Transport/TimelineAudioClock.h"
#include "backend/Audio/Stream/AudioPeakCache.h"
#include "About/CrashReportsDialog.h"
#include "Multicam/MulticamPanel.h"
#include "Project/Autosave.h"
#include "Project/TimelineTabs.h"
#include "Effects/Cryptomatte/ObjectPicker.h"
#include "Effects/FocusPicker.h"
#include "Effects/Roto/RotoEditor.h"
#include "Effects/Roto/RotoPanel.h"
#include "backend/Effects/Channels/CryptoOutput.h"
#include "backend/Effects/Defocus/DefocusParameters.h"
#include "Settings/SavingSettingsPage.h"
#include "Settings/SettingsDialog.h"
#include "Shortcuts/ShortcutManager.h"
#include "App/Theme/UiMetrics.h"
#include "App/SourceMonitor/SourceMonitor.h"
#include "App/Viewer/TrimPictures.h"
#include "Timeline/TimelineWidget.h"
#include "Viewer/FrameGrabber.h"
#include "Viewer/ImageViewer.h"
#include "Inspector/ClipInspector.h"
#include "Inspector/EdgeEffectPanel.h"
#include "ControlSurfaces/ControlSurfaces.h"
#include "VideoOutput/VideoOutputDialog.h"
#include "Viewer/ViewerTools.h"
#include "Viewer/MaskOverlay.h"
#include "Viewer/MediaFrameSources.h"
#include "Viewer/PartnerFrameSource.h"
#include "Viewer/VideoPreview.h"
#include "Media/ProxyMedia.h"
#include "Media/SequenceDialog.h"
#include "Tracking/CameraTrackOverlay.h"
#include "backend/Effects/Stack/AlphaState.h"
#include "backend/Effects/Stack/SimulationGraph.h"
#include "backend/Effects/Stack/SubnetGraph.h"
#include "backend/Effects/Stack/MatteRequest.h"
#include "backend/Effects/Stack/PlateRequest.h"
#include "backend/Tracking/Camera/CameraTrackerParameters.h"
#include "Tracking/CameraTrackResults.h"
#include "Tracking/CameraTrackerPanel.h"
#include "Tracking/CameraTrackingController.h"
#include "Effects/EffectNodeLayout.h"
#include "Simulation/SimulationController.h"
#include "Simulation/SimulationPanel.h"
#include "Tracking/PlanarTrackerPanel.h"
#include "Tracking/PlanarTrackingController.h"
#include "Tracking/TrackerOverlay.h"
#include "Tracking/TrackerPanel.h"
#include "Tracking/TrackerResults.h"
#include "Tracking/TrackingController.h"
#include "Viewer/CornersOverlay.h"
#include "Viewer/WarpGridOverlay.h"
#include "backend/Effects/Warp/WarpParameters.h"
#include "backend/Tracking/Model/TrackerParameters.h"
#include "Workspace/LeftPanel.h"
#include "Workspace/PageBar.h"
#include "Workspace/PopoutTabs.h"
#include "Workspace/ScrollPanel.h"
#include "Workspace/WorkspaceArea.h"
#include "backend/Profiling/PerfProbe.h"
#include "backend/Audio/Decode/AudioFileDecoder.h"
#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/Color/ColorManagement.h"
#include "backend/RenderCore/Frames/VideoFrameProcessing.h"
#include "backend/Scene3D/Graph/SceneHost.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "Viewer/SceneViewport.h"
#include "backend/Export/Render/ExportPictureRenderer.h"
#include "Viewer/ViewportModeBar.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"
#include "backend/RenderCore/Frames/VulkanHostFramePool.h"
#include "backend/RenderCore/Display/VulkanVideoSettings.h"
#include "backend/Files/ProgramFiles.h"
#include "backend/ImageIO/ImageSequence.h"
#include "backend/ImageIO/MediaKind.h"
#include "backend/Proxy/ProxyFile.h"
#include "backend/Viewer/Decode/SequenceStream.h"
#include "backend/Viewer/Decode/FFmpegVideoDecoder.h"
#include "backend/Viewer/Decode/VideoProbe.h"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QAction>
#include <QActionGroup>
#include <QAbstractItemView>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QStandardPaths>
#include <QDesktopServices>
#include <QDir>
#include <QDrag>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QFileDialog>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QSplitter>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QMediaDevices>
#include <QAudioDevice>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QMessageBox>
#include <QKeySequence>
#include <QStatusBar>
#include <QPlainTextEdit>
#include <QSettings>
#include <QStandardItemModel>
#include <QStackedWidget>
#include <QTextEdit>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <functional>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#endif

namespace {

// The video clip `id` of `clips`, or null (defined further down).
constexpr DecodeResolutionPolicy AutoViewerResolution = DecodeResolution::Auto | DecodeResolution::HoldFullOnPause;

DecodeResolutionPolicy savedViewerResolution() {
    const auto saved = DecodeResolutionPolicy::fromInt(QSettings().value(QStringLiteral("viewer/resolution")).toInt());
    const bool known = saved == forcedResolution(1) || saved == forcedResolution(2) || saved == forcedResolution(4);
    return known ? saved : AutoViewerResolution;
}

const TimelineClip* videoClipById(const std::vector<TimelineClip>& clips, int id);

class MediaBinWidget final : public QListWidget {
public:
    using QListWidget::QListWidget;

protected:
    void startDrag(Qt::DropActions) override {
        QListWidgetItem* item = currentItem();
        if (!item) {
            return;
        }
        const QString path = item->data(Qt::UserRole).toString();
        if (path.isEmpty()) {
            return;
        }

        auto* drag = new QDrag(this);
        auto* mimeData = new QMimeData;
        mimeData->setUrls({QUrl::fromLocalFile(path)}); // timeline
        // Effects graph: a media node referencing this bin item.
        mimeData->setData(QLatin1String(EffectNodeGraph::MediaMimeType),
                          EffectNodeGraph::encodeMedia(
                              path, item->data(Qt::UserRole + 1).toString()));
        drag->setMimeData(mimeData);
        drag->exec(Qt::CopyAction);
    }
};

class DetachedViewerWindow final : public QMainWindow {
public:
    DetachedViewerWindow(QWidget* parent, std::function<void()> closeHandler)
        : QMainWindow(parent, Qt::Window), closeHandler_(std::move(closeHandler)) {}

protected:
    void closeEvent(QCloseEvent* event) override {
        closeHandler_();
        event->ignore();
    }

private:
    std::function<void()> closeHandler_;
};

QDockWidget* createDock(const QString& title, const QString& name, QWidget* content,
                        QMainWindow* window, Qt::DockWidgetArea area) {
    auto* dock = new QDockWidget(title, window);
    dock->setObjectName(name);
    dock->setWidget(content);
    window->addDockWidget(area, dock);
    return dock;
}

QString mediaFileFilter() {
    QStringList patterns;
    // Stills: Qt's formats plus EXR (the same list the import reads).
    for (const QString& extension : StillImageReader::extensions()) {
        patterns.append(QStringLiteral("*.") + extension);
    }
    patterns.append(QStringLiteral("*.dpx"));
    for (const QString& extension : MediaKind::films() + MediaKind::sounds()) {
        patterns.append(QStringLiteral("*.") + extension);
    }
    patterns.sort(Qt::CaseInsensitive);
    return QObject::tr("Media (%1);;All files (*)").arg(patterns.join(QLatin1Char(' ')));
}

#ifdef Q_OS_WIN
void applyDarkTitleBar(QWidget* window) {
    const HWND handle = reinterpret_cast<HWND>(window->winId());
    const BOOL enabled = TRUE;
    constexpr DWORD darkTitleBarAttribute = 20;
    constexpr DWORD legacyDarkTitleBarAttribute = 19;
    if (FAILED(DwmSetWindowAttribute(handle, darkTitleBarAttribute, &enabled,
                                     sizeof(enabled)))) {
        DwmSetWindowAttribute(handle, legacyDarkTitleBarAttribute, &enabled,
                              sizeof(enabled));
    }
}
#endif

} // namespace

namespace {

const TimelineClip* videoClipById(const TimelineModel& timeline, int id) {
    const TimelineClip* clip = timeline.clipById(id);
    return clip && timeline.isVideoClip(*clip) ? clip : nullptr;
}

// The viewer under the pointer, else the one with the focus, or null.
ImageViewer* viewerInUse() {
    for (QWidget* widget : {QApplication::widgetAt(QCursor::pos()), QApplication::focusWidget()}) {
        for (; widget; widget = widget->parentWidget()) {
            if (auto* viewer = dynamic_cast<ImageViewer*>(widget)) {
                return viewer;
            }
        }
    }
    return nullptr;
}

QString clipTargetLabel(const TimelineModel& timeline, const TimelineClip& clip) {
    return QObject::tr("V%1 · %2")
        .arg(timeline.trackPosition(clip.trackId) + 1)
        .arg(TimelineWidget::clipName(clip));
}

} // namespace

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent),
      imageViewer_(new ImageViewer(this)),
      timelineWidget_(new TimelineWidget(this)),
      timelineMixer_(new AudioMixer(this)),
      timelineClock_(std::make_unique<TimelineAudioClock>(timelineMixer_)),
      peakCache_(new AudioPeakCache(this)),
      assetList_(new MediaBinWidget(this)),
      fileNameValue_(new QLabel(tr("—"), this)),
      resolutionValue_(new QLabel(tr("—"), this)),
      formatValue_(new QLabel(tr("—"), this)) {
    assetList_->setObjectName(QStringLiteral("projectMediaBin"));
    // Decoded frames land in GPU-readable memory (zero-copy upload).
    QString vulkanError;
    frameUploader_ = VulkanFrameUploader::shared(&vulkanError);
    const std::shared_ptr<FrameBufferAllocator> frameMemory =
        frameUploader_ ? frameUploader_->hostFramePool() : nullptr;
    applyMemorySettings(MemorySettings::load(QSettings())); // before the first cache
    watchDriver();
    createVideoPreview(frameMemory);
    createProxyMedia();
    partnerFrames_ = new PartnerFrameSource(frameMemory, this);
    partnerFrames_->setReadyHandler([this] {
        // A new partner frame: compose the shown frame again, if it is still
        // inside a transition.
        if (timelineWidget_->timeline().layersAt(currentTimelineFrame_).secondary) {
            refreshViewersAfterPipelineChange();
        }
    });
    mediaFrames_ = new MediaFrameSources(frameMemory, this);
    mediaFrames_->setReadyHandler([this] {
        // The pictures of the other layers are there: compose again.
        refreshViewersAfterPipelineChange();
    });
    heldPicture_.setSingleShot(true);
    heldPicture_.setInterval(FrameHold::MaximumMs);
    connect(&heldPicture_, &QTimer::timeout, this, [this] { refreshViewersAfterPipelineChange(); });
    analyses_ = std::make_unique<FrameAnalyses>([this](bool wanted) {
        // From a worker: compose the shown frame again on this thread.
        QMetaObject::invokeMethod(this, [this, wanted] {
            if (wanted) {
                refreshViewersAfterPipelineChange();
            }
            updateAnalysisWait();
        }, Qt::QueuedConnection);
    }, [this](bool loading) {
        QMetaObject::invokeMethod(this, [this, loading] {
            engineLoading_ = loading;
            if (loading) {
                engineNotice_.start();
            } else {
                engineNotice_.stop();
            }
            updateEngineNotice();
        }, Qt::QueuedConnection);
    });
    // A warm start takes a few tenths of a second: no flash of the notice.
    engineNotice_.setSingleShot(true);
    engineNotice_.setInterval(700);
    connect(&engineNotice_, &QTimer::timeout, this, [this] { updateEngineNotice(); });
    // On the queue of the uploader, which reads the renders.
    sceneFrames_ = std::make_unique<SceneFrameSource>(
        std::make_unique<ExportPictureRenderer>(VulkanContext::Queue::Upload,
                                                frameUploader_ ? frameUploader_->hostFramePool() : nullptr),
        VulkanContext::Queue::Upload);
    sceneFrames_->setPicturesReady([this] { QMetaObject::invokeMethod(this, [this] { refreshViewersAfterPipelineChange(); }, Qt::QueuedConnection); });
    fileNameValue_->setObjectName(QStringLiteral("inspectorFileName"));
    resolutionValue_->setObjectName(QStringLiteral("inspectorResolution"));
    formatValue_->setObjectName(QStringLiteral("inspectorFormat"));
    setWindowTitle(projectTitle());
    setWindowIcon(QIcon(QStringLiteral(":/brand/yosu-vfx-logo.svg")));
#ifdef Q_OS_WIN
    applyDarkTitleBar(this);
#endif
    adaptiveResolution_.setPolicy(savedViewerResolution());
    viewerTime_.start();
    previewScale_ = decodeScale(adaptiveResolution_.next({}));
    applyResolution(forcedResolution(previewScale_), false);
    resize(1440, 900);
    mainViewerPanel_ = createViewerPanel(
        imageViewer_, QStringLiteral("mainViewportMode"));
    // The render output, and on the Effects page the Node Viewer beside it.
    viewerArea_ = new QSplitter(Qt::Horizontal, this);
    viewerArea_->setObjectName(QStringLiteral("viewerArea"));
    createSourceMonitor(frameMemory);
    createTrimPictures(frameMemory);
    viewerArea_->addWidget(sourceMonitor_);
    viewerArea_->addWidget(mainViewerPanel_);
    nodeViewer_ = new NodeViewerPanel(viewerArea_);
    nodeViewer_->scene()->setSimulations(&sceneFrames_->simulations());
    viewerArea_->addWidget(nodeViewer_);
    viewerArea_->setStretchFactor(0, 1);
    viewerArea_->setStretchFactor(1, 1);
    viewerArea_->setStretchFactor(2, 1);
    nodeViewer_->hide();
    nodeViewer_->setNodeHandler([this](int endpoint) { setNodeViewerNode(endpoint); });
    // The info lines are optional; the choice is kept between sessions.
    nodeViewer_->setInfoVisible(QSettings().value(QStringLiteral("nodeViewer/showInfo"), true).toBool());
    nodeViewer_->setInfoHandler([](bool shown) { QSettings().setValue(QStringLiteral("nodeViewer/showInfo"), shown); });
    nodeViewer_->viewer()->setStatusHandler([this](const QString& message) {
        statusBar()->showMessage(message, 8000);
    });
    nodeViewer_->viewer()->setCpuFrameTransform([this](const QImage& image) { return cpuVideoFrameColor(image); });
    nodeViewer_->scene()->setBrushHandler([this](int nodeId, const std::string& strokes) { return applyFieldStrokes(nodeId, strokes); });
    nodeViewer_->scene()->setEditHandler([this](int nodeId, const std::vector<std::pair<int, float>>& edits) {
        return applySceneGizmoEdit(nodeId, edits);
    });
    setCentralWidget(viewerArea_);
    viewportViewers_.append(imageViewer_);
    imageViewer_->setObjectName(QStringLiteral("mainViewer")); // the render output
    imageViewer_->setStatusHandler([this](const QString& message) {
        statusBar()->showMessage(message, 8000);
    });
    imageViewer_->setCpuFrameTransform(
        [this](const QImage& image) { return cpuVideoFrameColor(image); });
    createActions();
    createPanels();
    restoreWorkspace();
    createMulticamDock();
    timelineWidget_->setFrameChangedHandler(
        [this](const QImage& image, int frame, bool isVideo) {
            currentTimelineFrame_ = frame;
            showTimecode(frame);
            if (!shownAnalyses_.empty() && !timelineWidget_->timeline().layersAt(frame).primary) {
                shownAnalyses_.clear(); // moved into a gap: nothing to wait for
                aheadAnalyses_.clear();
                updateEngineNotice();
                QMetaObject::invokeMethod(this, [this] { updateAnalysisWait(); }, Qt::QueuedConnection);
            }
            updateViewerEffects(false);
            refreshEffectPanels(); // targets and keyframe time follow the playhead
            refreshClipInspector(true);
            spatialPanel_->setPlayhead(frame);
            mixerPanel_->setPlayhead(frame);
            refreshMulticam();
            if (!isVideo) {
                setViewerImage(image);
            }
            if (image.isNull()) {
                statusBar()->showMessage(tr("Frame %1").arg(frame));
            } else {
                statusBar()->showMessage(
                    tr("Frame %1 | %2 × %3 pixels")
                        .arg(frame).arg(image.width()).arg(image.height()));
            }
        });
    timelineWidget_->setStatusHandler([this](const QString& message) {
        statusBar()->showMessage(message, 4000);
    });
    // Audio is the master clock: the mixer's played samples drive the
    // playhead; without an audio device it falls back to a wall clock.
    timelineWidget_->setPlaybackClock(timelineClock_.get());
    timelineWidget_->setPeakCache(peakCache_);
    applyTimelineSettings(TimelineSettings::lastAccepted());
    applyScene3DSettings(Scene3DSettings::lastAccepted());
    timelineWidget_->setVideoPlaybackHandler(
        [this](const QString& path, const TimelineWidget::SourceFrameRequest& request,
               double speed) {
            if (speed != 0.0) {
                routeAudioTo(false);
            }
            previewVideoAt(path, request, speed);
        });
    timelineWidget_->setProjectChangedHandler([this] {
        layerPrefetch_.reset();
        if (!loadingProject_) {
            setProjectDirty(true);
        }
        refreshEdgeEffectPanel(); // trims and moves change the room of an effect
        refreshClipInspector();
        // Fades and transitions changed: show them at once (a paused video
        // frame is not decoded again, so compose it again here).
        if (!timelineWidget_->isPlaying()) {
            refreshViewersAfterPipelineChange();
        }
        // Clips moved, split or deleted: the clip at the playhead may differ.
        if (effectsPanel_ && currentEffectTargets() != effectTargets_) {
            refreshEffectPanels();
        }
    });
    timelineWidget_->setClipEditedHandler([this](const std::vector<int>& clipIds, TimelineWidget::ClipPart part) {
        using Part = TimelineWidget::ClipPart;
        if (!loadingProject_) {
            setProjectDirty(true);
        }
        if (part == Part::Graph || part == Part::Grade) {
            refreshEffectPanels();
        } else if (part == Part::Fades) {
            refreshEdgeEffectPanel();
        }
        const TimelineModel& timeline = timelineWidget_->timeline();
        if (part != Part::Grade && std::any_of(clipIds.begin(), clipIds.end(), [&](int id) { return timeline.isSelected(id); })) {
            refreshClipInspector();
        }
        if (std::any_of(clipIds.begin(), clipIds.end(), [&](int id) { return videoClipById(timeline, id) != nullptr; })) {
            refreshViewersAfterPipelineChange();
        }
    });
    // A clicked video clip is the one Color and Effects edit (the viewer
    // shows it, the click moved the playhead into it).
    // A shot dragged in from the file manager: imported like File > Import
    // (bin entry, exact timebase and length from the container), then placed.
    timelineWidget_->setMediaImportHandler([this](const QString& path) {
        return ImageSequence::isOnDisk(path) ? importMediaPaths({path}) : QString();
    });
    timelineWidget_->setClipActivatedHandler([this](int clipId) {
        if (videoClipById(timelineWidget_->timeline(), clipId) && clipId != pinnedClipId_) {
            setEffectTarget(clipId);
        }
    });
    timelineMixer_->setStatusHandler([this](const QString& message) {
        statusBar()->showMessage(message, 5000);
    });

    shortcutManager_ = new ShortcutManager(
        this, ProgramFiles::resource(QStringLiteral("shortcuts.json")));
    shortcutManager_->bind(QStringLiteral("newProject"), tr("New Project"),
                           QKeySequence(QStringLiteral("Ctrl+N")),
                           [this] { newProject(); });
    shortcutManager_->bind(QStringLiteral("openProject"), tr("Open Project"),
                           QKeySequence(QStringLiteral("Ctrl+O")),
                           [this] { openProject(); });
    shortcutManager_->bind(QStringLiteral("saveProject"), tr("Save Project"),
                           QKeySequence(QStringLiteral("Ctrl+S")),
                           [this] { saveProject(); });
    shortcutManager_->bind(QStringLiteral("saveProjectAs"), tr("Save Project As"),
                           QKeySequence(QStringLiteral("Ctrl+Shift+S")),
                           [this] { saveProjectAs(); });
    shortcutManager_->bind(QStringLiteral("importMedia"), tr("Import Media"),
                           QKeySequence(QStringLiteral("Ctrl+I")),
                           [this] { importMediaAction_->trigger(); });
    shortcutManager_->bind(QStringLiteral("exportVideo"), tr("Export Video"),
                           QKeySequence(QStringLiteral("Ctrl+Shift+E")),
                           [this] { exportVideo(); });
    shortcutManager_->bind(QStringLiteral("exportAudio"), tr("Export Audio"),
                           QKeySequence(QStringLiteral("Ctrl+Alt+E")),
                           [this] { exportAudio(); });
    shortcutManager_->bind(QStringLiteral("quit"), tr("Quit"),
                           QKeySequence(QStringLiteral("Ctrl+Q")),
                           [this] { close(); });
    shortcutManager_->bind(QStringLiteral("previousFrame"), tr("Previous Frame"),
                           QKeySequence(Qt::Key_Left),
                           [this] { transport_->target().step(-1); });
    shortcutManager_->bind(QStringLiteral("nextFrame"), tr("Next Frame"),
                           QKeySequence(Qt::Key_Right),
                           [this] { transport_->target().step(1); });
    shortcutManager_->bind(QStringLiteral("removeClip"), tr("Remove Selected Clips or Transition"),
                           QKeySequence(Qt::Key_Backspace),
                           [this] { timelineWidget_->removeSelection(); });
    shortcutManager_->bind(QStringLiteral("disableClip"), tr("Enable / Disable Selected Clip"),
                           QKeySequence(QStringLiteral("Shift+D")),
                           [this] { timelineWidget_->toggleSelectionDisabled(); });
    const auto onClips = [this](const char* id, const QString& name, const char* key, auto command) {
        shortcutManager_->bind(QLatin1String(id), name, QKeySequence(QLatin1String(key)),
                               [this, command] { command(*timelineWidget_); },
                               [this] { return timelineWidget_->isVisible() && !activeGraph()->isVisible(); });
    };
    onClips("cutClips", tr("Cut Selected Clips"), "Ctrl+X", [](TimelineWidget& timeline) { timeline.cutSelection(); });
    onClips("copyClips", tr("Copy Selected Clips"), "Ctrl+C", [](TimelineWidget& timeline) { timeline.copySelection(); });
    onClips("pasteClips", tr("Paste Clips"), "Ctrl+V", [](TimelineWidget& timeline) { timeline.pasteClips(SourceEdit::Overwrite); });
    onClips("pasteInsertClips", tr("Paste Insert Clips"), "Ctrl+Alt+V", [](TimelineWidget& timeline) { timeline.pasteClips(SourceEdit::Insert); });
    onClips("pasteAttributes", tr("Paste Attributes"), "Alt+V", [](TimelineWidget& timeline) { timeline.askPasteAttributes(); });
    onClips("duplicateClips", tr("Duplicate Selected Clips"), "Ctrl+Alt+D", [](TimelineWidget& timeline) { timeline.duplicateSelection(); });
    onClips("selectForward", tr("Select Every Clip from Here On"), "Y", [](TimelineWidget& timeline) { timeline.selectForward(); });
    onClips("packClips", tr("Pack Selected Clips Sequentially"), "Ctrl+Shift+P", [](TimelineWidget& timeline) { timeline.packSelection(); });
    for (int angle = 0; angle < 9; ++angle) {
        shortcutManager_->bind(
            QStringLiteral("multicamAngle%1").arg(angle + 1), tr("Multicam: Cut to Angle %1").arg(angle + 1),
            QKeySequence(Qt::Key_1 + angle), [this, angle] { switchAngle(angle, false); },
            [this] { return multicamPanel_->isVisible() && timelineWidget_->multicamClipAtPlayhead(multicams_).clip != nullptr; });
    }
    shortcutManager_->bind(QStringLiteral("removeMedia"), tr("Remove Selected Media, Clips or Transition"),
                           QKeySequence(Qt::Key_Delete), [this] {
        if (assetList_->hasFocus()) {
            removeSelectedMedia();
        } else if (timelineWidget_->isVisible() && !activeGraph()->isVisible()) {
            timelineWidget_->removeSelection();
        }
    });
    shortcutManager_->bind(QStringLiteral("cutClip"), tr("Toggle Cut Tool"),
                           QKeySequence(Qt::Key_C),
                           [this] { timelineWidget_->toggleCutTool(); });
    shortcutManager_->bind(QStringLiteral("playPause"), tr("Play / Pause"),
                           QKeySequence(Qt::Key_Space),
                           [this] { transport_->target().toggle(); });
    shortcutManager_->bind(QStringLiteral("stop"), tr("Stop Playback"),
                           QKeySequence(Qt::SHIFT | Qt::Key_Space),
                           [this] { timelineWidget_->stopAndReset(); });
    createTransport();
    // Pages of the bottom area (ids kept from the former docks).
    shortcutManager_->bind(QStringLiteral("showTimeline"), tr("Edit Page (Timeline)"),
                           QKeySequence(QStringLiteral("Ctrl+T")),
                           [this] { showWorkspacePage(WorkspacePage::Edit); });
    shortcutManager_->bind(QStringLiteral("showColor"), tr("Color Page"),
                           QKeySequence(QStringLiteral("Ctrl+Shift+C")),
                           [this] { showWorkspacePage(WorkspacePage::Color); });
    shortcutManager_->bind(QStringLiteral("showEffects"), tr("Effects Page"),
                           QKeySequence(QStringLiteral("Ctrl+E")),
                           [this] { showWorkspacePage(WorkspacePage::Effects); });
    shortcutManager_->bind(QStringLiteral("showMusicEditor"), tr("Audio Page"),
                           QKeySequence(QStringLiteral("Ctrl+M")),
                           [this] { showWorkspacePage(WorkspacePage::Audio); });
    shortcutManager_->bind(QStringLiteral("crossDissolve"), tr("Cross Dissolve at Nearest Cut"),
                           QKeySequence(QStringLiteral("Ctrl+D")),
                           [this] { addCrossDissolveAtPlayhead(); });
    shortcutManager_->bind(QStringLiteral("newViewport"), tr("Open New Viewport"),
                           QKeySequence(QStringLiteral("Ctrl+Shift+N")),
                           [this] { createViewport(); });
    shortcutManager_->bind(QStringLiteral("saveWorkspace"), tr("Save Workspace Layout"),
                           QKeySequence(QStringLiteral("Ctrl+Shift+W")),
                           [this] {
        saveWorkspace();
        statusBar()->showMessage(tr("Workspace layout saved."), 4000);
    });
    shortcutManager_->bind(QStringLiteral("toggleDetachedViewer"),
                           tr("Toggle Separate Main Viewer Window"),
                           QKeySequence(QStringLiteral("Ctrl+Shift+V")),
                           [this] {
        setMainViewerDetached(detachedViewerWindow_ == nullptr);
    });
    shortcutManager_->bind(QStringLiteral("openSettings"), tr("Open Settings"),
                           QKeySequence(QStringLiteral("Ctrl+Alt+S")),
                           [this] { showSettingsDialog(); });
    // Text fields keep their own undo while they have the focus.
    shortcutManager_->bind(QStringLiteral("undo"), tr("Undo"),
                           QKeySequence(QStringLiteral("Ctrl+Z")), [this] { stepHistory(false); });
    shortcutManager_->bind(QStringLiteral("redo"), tr("Redo"),
                           QKeySequence(QStringLiteral("Ctrl+Y")), [this] { stepHistory(true); });
    shortcutManager_->bind(QStringLiteral("redoAlternative"), tr("Redo (second key)"),
                           QKeySequence(QStringLiteral("Ctrl+Shift+Z")), [this] { stepHistory(true); });
    // Node graph (Effects page): selection and navigation. They act only
    // while the graph is on screen; the mouse does the same (drag on the
    // canvas = selection rectangle, middle button = pan, wheel = zoom).
    const auto onGraph = [this](void (EffectNodeGraph::*command)()) {
        return [this, command] {
            EffectNodeGraph* graph = activeGraph();
            if (graph->isVisible()) {
                (graph->*command)();
            }
        };
    };
    const auto panGraph = [this](int dx, int dy) {
        return [this, dx, dy] {
            EffectNodeGraph* graph = activeGraph();
            if (graph->isVisible()) {
                graph->panStep(dx, dy);
            }
        };
    };
    // Only where a graph is on screen and no text field is edited: Tab keeps
    // moving the focus everywhere else.
    shortcutManager_->bind(
        QStringLiteral("nodeSearch"), tr("Node Graph: Search and Add Node"), QKeySequence(Qt::Key_Tab),
        [this] { activeEffectsPanel()->openNodeSearch(); },
        [this] {
            const QWidget* focus = QApplication::focusWidget();
            const bool typing = qobject_cast<const QLineEdit*>(focus) || qobject_cast<const QAbstractSpinBox*>(focus) ||
                                qobject_cast<const QTextEdit*>(focus) || qobject_cast<const QPlainTextEdit*>(focus);
            return !typing && activeGraph()->isVisible();
        });
    shortcutManager_->bind(QStringLiteral("graphSelectAll"), tr("Select All Clips or Nodes"),
                           QKeySequence(QStringLiteral("Ctrl+A")), [this] {
        if (activeGraph()->isVisible()) {
            activeGraph()->selectAll();
        } else if (timelineWidget_->isVisible()) {
            timelineWidget_->selectAllClips();
        }
    });
    shortcutManager_->bind(QStringLiteral("graphClearSelection"),
                           tr("Node Graph: Clear Selection"),
                           QKeySequence(QStringLiteral("Ctrl+Shift+A")),
                           onGraph(&EffectNodeGraph::clearSelection));
    shortcutManager_->bind(QStringLiteral("graphZoomIn"), tr("Node Graph: Zoom In"),
                           QKeySequence(QStringLiteral("Ctrl++")),
                           onGraph(&EffectNodeGraph::zoomIn));
    shortcutManager_->bind(QStringLiteral("graphZoomOut"), tr("Node Graph: Zoom Out"),
                           QKeySequence(QStringLiteral("Ctrl+-")),
                           onGraph(&EffectNodeGraph::zoomOut));
    shortcutManager_->bind(QStringLiteral("graphZoomReset"), tr("Node Graph: Zoom 100 %"),
                           QKeySequence(QStringLiteral("Ctrl+0")),
                           onGraph(&EffectNodeGraph::resetZoom));
    shortcutManager_->bind(QStringLiteral("graphFrameAll"), tr("Node Graph: Frame All Nodes"),
                           QKeySequence(Qt::Key_F), onGraph(&EffectNodeGraph::frameAll));
    shortcutManager_->bind(QStringLiteral("graphPanLeft"), tr("Node Graph: Pan Left"),
                           QKeySequence(QStringLiteral("Alt+Left")), panGraph(-1, 0));
    shortcutManager_->bind(QStringLiteral("graphPanRight"), tr("Node Graph: Pan Right"),
                           QKeySequence(QStringLiteral("Alt+Right")), panGraph(1, 0));
    shortcutManager_->bind(QStringLiteral("graphPanUp"), tr("Node Graph: Pan Up"),
                           QKeySequence(QStringLiteral("Alt+Up")), panGraph(0, -1));
    shortcutManager_->bind(QStringLiteral("graphPanDown"), tr("Node Graph: Pan Down"),
                           QKeySequence(QStringLiteral("Alt+Down")), panGraph(0, 1));
    // Only over or in a viewer; elsewhere the key stays free.
    shortcutManager_->bind(QStringLiteral("viewerFit"), tr("Viewer: Fit the Picture"), QKeySequence(QStringLiteral("H")),
                           [] { viewerInUse()->setViewTransform({}); }, [] { return viewerInUse() != nullptr; });
    statusBar()->showMessage(tr("Ready"));
}

MainWindow::~MainWindow() {
    DriverGuard::instance().leave(driverListener_);
    GpuWatch::instance().leave(stallListener_);
    autosave_.reset(); // a normal end
    // The dialog refers to the output.
    delete videoOutputDialog_;
    delete surfaces_; // asks for the state of what goes now
    videoOutput_.reset();
    // The timeline (a child widget) outlives the clock (a member).
    timelineWidget_->setPlaybackClock(nullptr);
}

void MainWindow::createTransport() {
    timelineTransport_ = {[this](int direction) { timelineWidget_->shuttle(direction); },
                          [this] { timelineWidget_->pausePlayback(); },
                          [this](int frames) { timelineWidget_->stepFrames(frames); },
                          [this] { timelineWidget_->togglePlayback(); },
                          [this] { timelineWidget_->setInPoint(); },
                          [this] { timelineWidget_->setOutPoint(); },
                          [this](const QString& text) { timelineWidget_->showTimecodeEntry(text); },
                          [this](const QString& text, bool move) { timelineWidget_->enterTimecode(text, move); }};
    transport_ = new TransportControl(
        [this]() -> const TransportControl::Target& {
            const QWidget* focus = QApplication::focusWidget();
            const bool source = focus && (focus == sourceMonitor_ || sourceMonitor_->isAncestorOf(focus));
            return source ? sourceMonitor_->transportTarget() : timelineTransport_;
        },
        this);
    const auto bind = [this](const char* id, const QString& label, const char* keys, std::function<void()> action) {
        shortcutManager_->bind(QString::fromLatin1(id), label, QKeySequence(QString::fromLatin1(keys)), std::move(action));
    };
    // Clicking into a player hands it the output.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* now) {
        const auto in = [now](const QWidget* area) { return now && (now == area || area->isAncestorOf(now)); };
        if (in(sourceMonitor_)) {
            routeAudioTo(true);
        } else if (in(timelineWidget_) || in(mainViewerPanel_)) {
            routeAudioTo(false);
        }
    });
    bind("shuttleReverse", tr("Shuttle Backward (again: faster)"), "J", [this] { transport_->shuttle(-1); });
    bind("shuttlePause", tr("Shuttle Stop (hold: J/L step, wheel or drag jogs)"), "K", [this] { transport_->pause(); });
    bind("shuttleForward", tr("Shuttle Forward (again: faster)"), "L", [this] { transport_->shuttle(1); });
    bind("record", tr("Record onto the Armed Track (Start / Stop)"), "Shift+R", [this] { toggleRecording(); });
    bind("audioScrubbing", tr("Toggle Audio Scrubbing"), "Shift+S", [this] {
        const bool enabled = !timelineWidget_->audioScrubbing();
        timelineWidget_->setAudioScrubbing(enabled);
        sourceMonitor_->setAudioScrubbing(enabled);
        QSettings().setValue(QStringLiteral("timeline/audioScrubbing"), enabled);
        statusBar()->showMessage(enabled ? tr("Audio scrubbing on") : tr("Audio scrubbing off"), 3000);
    });
    const bool scrubbing = QSettings().value(QStringLiteral("timeline/audioScrubbing"), true).toBool();
    timelineWidget_->setAudioScrubbing(scrubbing);
    sourceMonitor_->setAudioScrubbing(scrubbing);
    bind("markIn", tr("Mark In"), "I", [this] { transport_->target().markIn(); });
    bind("markOut", tr("Mark Out"), "O", [this] { transport_->target().markOut(); });
    bind("trimTool", tr("Trim Tool: Ripple, Roll, Slip, Slide"), "T", [this] { timelineWidget_->cycleTrimTool(); });
    bind("snapping", tr("Toggle Snapping"), "N", [this] { timelineWidget_->toggleSnapping(); });
    bind("insertSource", tr("Insert Source at the Playhead"), "F9", [this] { editFromSource(SourceEdit::Insert); });
    bind("overwriteSource", tr("Overwrite with Source"), "F10", [this] { editFromSource(SourceEdit::Overwrite); });
    bind("replaceSource", tr("Replace Clip with Source"), "F11", [this] { editFromSource(SourceEdit::Replace); });
    bind("addMarker", tr("Add Timeline Marker"), "M", [this] { timelineWidget_->addMarker(false); });
    bind("addClipMarker", tr("Add Marker to the Selected Clip"), "Alt+M", [this] { timelineWidget_->addMarker(true); });
    bind("editMarker", tr("Edit Marker at the Playhead"), "Shift+M", [this] { timelineWidget_->editMarker(); });
    bind("nextMarker", tr("Next Marker"), "Ctrl+Right", [this] { timelineWidget_->jumpToMarker(1); });
    bind("previousMarker", tr("Previous Marker"), "Ctrl+Left", [this] { timelineWidget_->jumpToMarker(-1); });
}

void MainWindow::toggleRecording() {
    if (soundBrowser_) {
        soundBrowser_->stopPreview();
    }
    routeAudioTo(false); // the timeline is heard
    recording_->toggle();
}

void MainWindow::createSourceMonitor(std::shared_ptr<FrameBufferAllocator> frameMemory) {
    SourceMonitor::Handlers handlers;
    handlers.edit = [this](SourceEdit edit) { editFromSource(edit); };
    handlers.soundWanted = [this] { routeAudioTo(true); };
    handlers.closed = [this] {
        sourceMonitor_->clear();
        updateSourceMonitorVisibility();
    };
    handlers.status = [this](const QString& message) { statusBar()->showMessage(message, 6000); };
    handlers.prepare = [this](std::shared_ptr<const VideoFrameDescriptor> picture) {
        return atViewerResolution(std::move(picture));
    };
    sourceMonitor_ = new SourceMonitor(std::move(frameMemory), std::move(handlers), viewerArea_);
    sourceMonitor_->viewer()->setCpuFrameTransform([this](const QImage& image) { return cpuVideoFrameColor(image); });
    sourceMonitor_->hide();
}

void MainWindow::routeAudioTo(bool source) {
    if (source) {
        timelineWidget_->pausePlayback();
        timelineMixer_->stop();
    } else {
        sourceMonitor_->releaseOutput();
    }
}

void MainWindow::setMonitoring(const AudioMixer::Monitoring& monitoring) {
    timelineMixer_->setMonitoring(monitoring);
    sourceMonitor_->setMonitoring(monitoring);
    spatialPanel_->setHeadphones(monitoring.mode == AudioMixer::MonitorMode::Binaural);
}

void MainWindow::updateSourceMonitorVisibility() {
    const bool shown = !sourceMonitor_->path().isEmpty() && pageBar_ && pageBar_->currentPage() == WorkspacePage::Edit;
    sourceMonitor_->setVisible(shown);
    // Room for the other controls of the narrower main viewer.
    if (QComboBox* mode = viewportModes_.value(imageViewer_)) {
        mode->setVisible(!shown || mode->currentIndex() != 0);
    }
}

void MainWindow::openInSourceMonitor(const QString& path) {
    const std::optional<TimelineWidget::MediaInfo> info = timelineWidget_->mediaInfo(path);
    if (!info) {
        return;
    }
    SourceMonitor::Media media;
    media.path = path;
    media.decodePath = proxies_->decodePath(path);
    media.video = info->video;
    media.audioChannels = info->audio ? std::max(1, mediaFacts_.value(path).channels) : 0;
    media.still = info->still;
    // Sound and files without an exact rate count in timeline frames.
    constexpr double HighestPictureRate = 480.0;
    const bool ownRate = info->video && info->rate.isValid() && info->rate.framesPerSecond() <= HighestPictureRate;
    media.rate = ownRate ? info->rate : timelineWidget_->frameRate();
    media.frames = info->frameCount <= 0 || !info->rate.isValid()
        ? TimelineModel::DefaultClipSeconds * media.rate.nominalFramesPerSecond()
        : ownRate ? static_cast<int>(info->frameCount)
                  : static_cast<int>(info->rate.rescaleFrames(info->frameCount, media.rate));
    sourceMonitor_->open(std::move(media));
    showWorkspacePage(WorkspacePage::Edit);
    sourceMonitor_->setFocus();
}

void MainWindow::editFromSource(SourceEdit edit) {
    if (const std::optional<SourceSelection> selection = sourceMonitor_->selection()) {
        sourceMonitor_->pause();
        timelineWidget_->placeSource(edit, *selection);
    } else {
        statusBar()->showMessage(tr("Open a clip in the source monitor first (double-click it in the media bin)."), 5000);
    }
}

void MainWindow::createTrimPictures(std::shared_ptr<FrameBufferAllocator> frameMemory) {
    TrimPictures::Handlers handlers;
    handlers.still = [this](const QString& path) { return stillPicture(path); };
    handlers.video = [this](const TimelineClip& clip, int frame) {
        return std::pair{proxies_->decodePath(QString::fromStdString(clip.sourcePath)),
                         qint64{timelineWidget_->sourceFrameRequest(clip, frame).mapping.frameTime.toMicroseconds()}};
    };
    handlers.compose = [this](std::shared_ptr<const VideoFrameDescriptor> raw, const TimelineClip& clip, int frame) {
        raw = atViewerResolution(std::move(raw));
        TimelineFrameLayers layers;
        layers.primary = &clip;
        auto processing = std::make_shared<VideoFrameProcessing>();
        processing->composition = TimelineComposer::composeForViewer(
            layers, frame, timelineWidget_->totalFrames(), processing_.effects, raw->outputSize(), {},
            viewerSimplified(), composerFormat());
        processing->primaryMedia = mediaPictures(processing->composition.primaryMedia(), &clip);
        return VideoFrameProcessing::attach(*raw, std::move(processing));
    };
    trimPictures_ = new TrimPictures(imageViewer_, std::move(frameMemory), std::move(handlers), this);
    timelineWidget_->setTrimPreviewHandler([this](const TimelineWidget::TrimPreview* preview) {
        if (preview) {
            mediaFrames_->beginFrame(); // its pictures together
            const auto isPicture = [this](const TimelineWidget::TrimPreview::Picture& picture) {
                return !picture.clip || timelineWidget_->timeline().isVideoClip(*picture.clip);
            };
            if (isPicture(preview->outgoing) && isPicture(preview->incoming)) {
                trimPictures_->show(*preview, timelineWidget_->frameRate());
            }
        } else if (trimPictures_->isActive()) {
            trimPictures_->finish();
            applyCurrentFrameToViewer(imageViewer_);
        }
    });
}

void MainWindow::createActions() {
    setStyleSheet(QStringLiteral(
        "QMenuBar { background-color: #2b2b2b; color: #f0f0f0; }"
        "QMenuBar::item:selected { background-color: #454b54; }"
        "QMenu { background-color: #30343a; color: #f0f0f0; "
        "border: 1px solid #555b64; }"
        "QMenu::item:selected { background-color: #426b8a; }"
        "QMenu::item:disabled { color: #9298a1; }"
        // Side panels: dock title bars and the tabs to switch between them.
        "QDockWidget { color: #e3e7ec; }"
        "QDockWidget::title { background-color: #252a32; padding: 0.31em 0.5em;"
        " border-bottom: 2px solid #3d7fc4; }"
        "QMainWindow::separator { background-color: #16191d; width: 3px; height: 3px; }"
        "QMainWindow > QTabBar { background-color: #1d2126; }"
        "QMainWindow > QTabBar::tab { background-color: #2a2f37; color: #aab2bd;"
        " padding: 0.31em 0.88em; border: 1px solid #16191d; }"
        "QMainWindow > QTabBar::tab:selected { background-color: #2f4b69; color: #ffffff;"
        " border-bottom: 2px solid #5aa9e6; }"
        "QMainWindow > QTabBar::tab:hover:!selected { background-color: #353c46; color: #e3e7ec; }"
        // Bottom page bar and the panels of the pages.
        "QToolBar#pageToolBar { background-color: #1d2126; border-top: 1px solid #363c45;"
        " spacing: 0px; padding: 0px; }"
        "#pageBar QToolButton { color: #aab2bd; padding: 0.25em 0.75em; border-radius: 4px; }"
        "#pageBar QToolButton:hover { background-color: #2f353e; color: #e3e7ec; }"
        "#pageBar QToolButton:checked { background-color: #2f4b69; color: #ffffff; }"
        "QLabel#panelTitle { color: #cfd5dc; font-weight: 600; }"
        // Color page: clip context and the titles of the tone columns.
        "QLabel#colorScope { color: #9aa3ad; }"
        "QLabel#gradeColumnTitle { color: #cfd5dc; font-weight: 600; }"
        "QWidget#mixerMaster, QWidget[objectName^=\"mixerStrip\"] {"
        " background-color: #252a32; border-radius: 4px; }"
        "QToolButton#mixerMute:checked { background-color: #c0504d; color: #ffffff; }"
        "QToolButton#mixerSolo:checked { background-color: #d9a93a; color: #1b1b1b; }"));
    newProjectAction_ = new QAction(tr("&New Project"), this);
    openProjectAction_ = new QAction(tr("&Open Project..."), this);
    saveProjectAction_ = new QAction(tr("&Save Project"), this);
    saveProjectAsAction_ = new QAction(tr("Save Project &As..."), this);
    importMediaAction_ = new QAction(tr("&Import Media..."), this);
    exportAction_ = new QAction(tr("Export &Video..."), this);
    exportAudioAction_ = new QAction(tr("Export &Audio..."), this);
    newProjectAction_->setObjectName(QStringLiteral("newProjectAction"));
    openProjectAction_->setObjectName(QStringLiteral("openProjectAction"));
    saveProjectAction_->setObjectName(QStringLiteral("saveProjectAction"));
    saveProjectAsAction_->setObjectName(QStringLiteral("saveProjectAsAction"));
    importMediaAction_->setObjectName(QStringLiteral("importMediaAction"));
    exportAction_->setObjectName(QStringLiteral("exportVideoAction"));
    exportAudioAction_->setObjectName(QStringLiteral("exportAudioAction"));
    connect(newProjectAction_, &QAction::triggered, this, [this] { newProject(); });
    connect(openProjectAction_, &QAction::triggered, this, [this] { openProject(); });
    connect(saveProjectAction_, &QAction::triggered, this, [this] { saveProject(); });
    connect(saveProjectAsAction_, &QAction::triggered, this, [this] { saveProjectAs(); });
    connect(importMediaAction_, &QAction::triggered, this, [this] {
        const QStringList paths = QFileDialog::getOpenFileNames(
            this, tr("Import Media"), QString(), mediaFileFilter());
        importMediaPaths(paths);
    });
    connect(exportAction_, &QAction::triggered, this, [this] { exportVideo(); });
    connect(exportAudioAction_, &QAction::triggered, this, [this] { exportAudio(); });

    auto* quitAction = new QAction(tr("&Quit"), this);
    connect(quitAction, &QAction::triggered, this, &QWidget::close);

    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));
    fileMenu->addAction(newProjectAction_);
    fileMenu->addAction(openProjectAction_);
    fileMenu->addSeparator();
    fileMenu->addAction(saveProjectAction_);
    fileMenu->addAction(saveProjectAsAction_);
    fileMenu->addMenu(createVersionMenu(fileMenu));
    fileMenu->addSeparator();
    fileMenu->addAction(importMediaAction_);
    fileMenu->addAction(tr("Find Missing Media..."), this, [this] { showMissingMedia(); })
        ->setObjectName(QStringLiteral("findMissingMediaAction"));
    fileMenu->addSeparator();
    addExchangeActions(fileMenu);
    fileMenu->addSeparator();
    QMenu* exportMenu = fileMenu->addMenu(tr("&Export"));
    exportMenu->addAction(exportAction_);
    exportMenu->addAction(exportAudioAction_);
    fileMenu->addSeparator();
    fileMenu->addAction(quitAction);

    auto* brandLogo = new QLabel(menuBar());
    brandLogo->setObjectName(QStringLiteral("yosuVfxLogo"));
    brandLogo->setPixmap(QIcon(QStringLiteral(":/brand/yosu-vfx-logo.svg"))
                             .pixmap(QSize(24, 24)));
    brandLogo->setContentsMargins(8, 0, 8, 0);
    brandLogo->setStyleSheet(QStringLiteral("background-color: #2b2b2b;"));
    menuBar()->setCornerWidget(brandLogo, Qt::TopLeftCorner);

    auto* editMenu = menuBar()->addMenu(tr("&Edit"));
    settingsAction_ = new QAction(tr("&Settings..."), this);
    settingsAction_->setObjectName(QStringLiteral("settingsAction"));
    connect(settingsAction_, &QAction::triggered,
            this, [this] { showSettingsDialog(); });
    // The labels name the step; the keys belong to the ShortcutManager.
    QAction* undoAction = editMenu->addAction(tr("Undo"));
    QAction* redoAction = editMenu->addAction(tr("Redo"));
    undoAction->setObjectName(QStringLiteral("undoAction"));
    redoAction->setObjectName(QStringLiteral("redoAction"));
    connect(undoAction, &QAction::triggered, this, [this] { stepHistory(false); });
    connect(redoAction, &QAction::triggered, this, [this] { stepHistory(true); });
    connect(editMenu, &QMenu::aboutToShow, this, [this, undoAction, redoAction] {
        const QString* undo = timelineWidget_->history().undoLabel();
        const QString* redo = timelineWidget_->history().redoLabel();
        undoAction->setEnabled(undo != nullptr);
        redoAction->setEnabled(redo != nullptr);
        undoAction->setText(undo ? tr("Undo %1").arg(*undo) : tr("Undo"));
        redoAction->setText(redo ? tr("Redo %1").arg(*redo) : tr("Redo"));
    });
    editMenu->addSeparator();
    editMenu->addAction(settingsAction_);

    // View -> Channels: display-only, applies to every viewport (GPU shader
    // and CPU viewer follow the same rules, see ChannelView).
    QMenu* viewMenu = menuBar()->addMenu(tr("&View"));
    QMenu* channelMenu = viewMenu->addMenu(tr("Channels"));
    channelMenu->menuAction()->setObjectName(QStringLiteral("channelMenu"));
    auto* channelGroup = new QActionGroup(this);
    const struct {
        ViewerChannel channel;
        QString label;
        QString id;
        QString shortcut;
    } channels[] = {
        {ViewerChannel::Rgb, tr("RGB"), QStringLiteral("rgb"), QStringLiteral("Alt+1")},
        {ViewerChannel::Alpha, tr("Alpha"), QStringLiteral("alpha"), QStringLiteral("Alt+2")},
        {ViewerChannel::Red, tr("Red"), QStringLiteral("red"), QStringLiteral("Alt+3")},
        {ViewerChannel::Green, tr("Green"), QStringLiteral("green"), QStringLiteral("Alt+4")},
        {ViewerChannel::Blue, tr("Blue"), QStringLiteral("blue"), QStringLiteral("Alt+5")},
    };
    for (const auto& entry : channels) {
        QAction* action = channelMenu->addAction(entry.label);
        action->setObjectName(QStringLiteral("channel_%1").arg(entry.id));
        action->setCheckable(true);
        action->setChecked(entry.channel == channelView_.channel);
        action->setShortcut(QKeySequence(entry.shortcut));
        channelGroup->addAction(action);
        const ViewerChannel channel = entry.channel;
        connect(action, &QAction::triggered, this, [this, channel] {
            ChannelView view = channelView_;
            view.channel = channel;
            applyChannelView(view);
        });
    }
    channelMenu->addSeparator();
    QAction* checkerAction = channelMenu->addAction(tr("Transparency Checkerboard"));
    checkerAction->setObjectName(QStringLiteral("channel_checkerboard"));
    checkerAction->setCheckable(true);
    checkerAction->setChecked(channelView_.checkerboard);
    connect(checkerAction, &QAction::toggled, this, [this](bool checked) {
        ChannelView view = channelView_;
        view.checkerboard = checked;
        applyChannelView(view);
    });

    // View -> Viewer Precision: the images between the passes of the viewer.
    // The export always computes in 32 bit float.
    QMenu* precisionMenu = viewMenu->addMenu(tr("Viewer Precision"));
    precisionMenu->menuAction()->setObjectName(QStringLiteral("precisionMenu"));
    auto* precisionGroup = new QActionGroup(this);
    const struct {
        std::optional<VulkanWorkingPrecision> precision;
        QString label;
        QString id;
    } precisions[] = {
        {std::nullopt, tr("Automatic (Timeline Bit Depth)"), QStringLiteral("auto")},
        {VulkanWorkingPrecision::Rgba16F, tr("16 bit float (RGBA16F)"), QStringLiteral("16f")},
        {VulkanWorkingPrecision::Rgba32F, tr("32 bit float (RGBA32F)"), QStringLiteral("32f")},
    };
    for (const auto& entry : precisions) {
        QAction* action = precisionMenu->addAction(entry.label);
        action->setObjectName(QStringLiteral("precision_%1").arg(entry.id));
        action->setCheckable(true);
        action->setChecked(entry.precision == viewerPrecision_);
        precisionGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, precision = entry.precision] {
            viewerPrecision_ = precision;
            applyViewerPrecision();
            refreshViewersAfterPipelineChange();
        });
    }

    QAction* hdrAction = viewMenu->addAction(tr("HDR on HDR Screens"));
    hdrAction->setObjectName(QStringLiteral("hdrScreenAction"));
    hdrAction->setCheckable(true);
    hdrAction->setToolTip(tr("On: viewers show an HDR display transform (PQ, HLG) in 10 bit HDR when their screen is switched to HDR. "
                             "Otherwise it is rolled off to SDR."));
    hdrAction->setChecked(QSettings().value(QStringLiteral("viewer/hdrScreen"), true).toBool());
    const auto useHdr = [](bool use) { VulkanVideoSettings::setHdrScreen(use ? HdrScreen::Automatic : HdrScreen::Never); };
    useHdr(hdrAction->isChecked());
    connect(hdrAction, &QAction::toggled, this, [this, useHdr](bool use) {
        QSettings().setValue(QStringLiteral("viewer/hdrScreen"), use);
        useHdr(use);
        refreshViewersAfterPipelineChange();
    });

    addVideoOutputAction(viewMenu);
    addPluginAction(viewMenu);
    createControlSurfaces(viewMenu);

    QAction* proxyAction = viewMenu->addAction(tr("Use Proxies"));
    proxyAction->setObjectName(QStringLiteral("useProxiesAction"));
    proxyAction->setCheckable(true);
    proxyAction->setToolTip(tr("Viewers decode the half-resolution proxies (media bin > Generate Proxies). "
                               "The export always reads the originals."));
    proxyAction->setChecked(proxies_->isEnabled());
    connect(proxyAction, &QAction::toggled, this, [this](bool use) {
        QSettings().setValue(QStringLiteral("viewer/useProxies"), use);
        proxies_->setEnabled(use);
    });

    QAction* waitAction = viewMenu->addAction(tr("Wait for AI Matte during Playback"));
    waitAction->setObjectName(QStringLiteral("waitForAnalyses"));
    waitAction->setCheckable(true);
    waitAction->setToolTip(tr("On: playback stops until AI mattes and temporal clean plates are computed. "
                              "Off: it runs on and shows the nearest finished one."));
    waitForAnalyses_ = QSettings().value(QStringLiteral("viewer/waitForAnalyses"), false).toBool();
    waitAction->setChecked(waitForAnalyses_);
    connect(waitAction, &QAction::toggled, this, [this](bool wait) {
        waitForAnalyses_ = wait;
        QSettings().setValue(QStringLiteral("viewer/waitForAnalyses"), wait);
        updateAnalysisWait();
    });

    QMenu* timelineMenu = menuBar()->addMenu(tr("&Timeline"));
    timelineMenu->setObjectName(QStringLiteral("timelineMenu"));
    timelineMenu->addAction(tr("Pack Selected Clips Sequentially"), this, [this] { timelineWidget_->packSelection(); })
        ->setObjectName(QStringLiteral("packClipsAction"));
    timelineMenu->addAction(tr("Duplicate Selected Clips"), this, [this] { timelineWidget_->duplicateSelection(); });
    timelineMenu->addAction(tr("Enable / Disable Selected Clips"), this, [this] { timelineWidget_->toggleSelectionDisabled(); });
    timelineMenu->addAction(tr("Delete Selected Clips or Transition"), this, [this] { timelineWidget_->removeSelection(); });
    timelineMenu->addSeparator();
    timelineMenu->addAction(tr("Cross Dissolve at Nearest Cut"), this, [this] { addCrossDissolveAtPlayhead(); });
    createScripting(menuBar()->addMenu(tr("&Scripts")));
    QMenu* windowMenu = menuBar()->addMenu(tr("&Window"));
    QMenu* helpMenu = menuBar()->addMenu(tr("&Help"));
    const auto page = [this, helpMenu](const QString& label, const char* name, const QString& file) {
        QAction* const action = helpMenu->addAction(label);
        action->setObjectName(QLatin1String(name));
        connect(action, &QAction::triggered, this, [this, file] {
            if (!QDesktopServices::openUrl(QUrl::fromLocalFile(ProgramFiles::document(file)))) {
                statusBar()->showMessage(tr("Nothing opens %1.").arg(file), 5000);
            }
        });
    };
    page(tr("User Guide"), "userGuideAction", QStringLiteral("UserGuide.html"));
    page(tr("Keyboard Shortcuts"), "shortcutsPageAction", QStringLiteral("Shortcuts.html"));
    helpMenu->addSeparator();
    helpMenu->addAction(tr("Play Studio Demo"), this, [this] { playStudioDemo(); })->setObjectName(QStringLiteral("studioDemoAction"));
    helpMenu->addSeparator();
    helpMenu->addAction(tr("Crash Reports..."), this, [this] { CrashReportsDialog(CrashReporter::defaultDirectory(), this).exec(); })
        ->setObjectName(QStringLiteral("crashReportsAction"));
    QAction* aboutAction = helpMenu->addAction(tr("About && Licenses"));
    aboutAction->setObjectName(QStringLiteral("aboutAction"));
    aboutAction->setMenuRole(QAction::AboutRole);
    connect(aboutAction, &QAction::triggered, this, [this] { AboutDialog(this).exec(); });
    viewportMenu_ = new QMenu(tr("Viewport"), this);
    viewportMenu_->menuAction()->setObjectName(QStringLiteral("viewportAction"));

    auto* toolBar = addToolBar(tr("Main"));
    toolBar->setObjectName(QStringLiteral("mainToolBar"));
    toolBar->setMovable(false);
    toolBar->addAction(importMediaAction_);
    toolBar->addAction(exportAction_);
    toolBar->addAction(proxyAction);

    connect(windowMenu, &QMenu::aboutToShow, this, [this, windowMenu] {
        windowMenu->clear();
        for (QDockWidget* dock : findChildren<QDockWidget*>()) {
            if (!dock->objectName().startsWith(QStringLiteral("viewportDock"))) {
                windowMenu->addAction(dock->toggleViewAction());
            }
        }
        windowMenu->addSeparator();
        windowMenu->addMenu(viewportMenu_);

        viewportMenu_->clear();
        QAction* newViewportAction = viewportMenu_->addAction(tr("New Viewport"));
        newViewportAction->setObjectName(QStringLiteral("newViewportAction"));
        connect(newViewportAction, &QAction::triggered,
                this, [this] { createViewport(); });
        QAction* saveWorkspaceAction = viewportMenu_->addAction(tr("Save Workspace Layout"));
        connect(saveWorkspaceAction, &QAction::triggered, this, [this] {
            saveWorkspace();
            statusBar()->showMessage(tr("Workspace layout saved."), 4000);
        });
        QAction* separateViewerAction =
            viewportMenu_->addAction(tr("Main Viewer in Separate Window"));
        separateViewerAction->setCheckable(true);
        separateViewerAction->setChecked(detachedViewerWindow_ != nullptr);
        connect(separateViewerAction, &QAction::toggled,
                this, [this](bool detached) { setMainViewerDetached(detached); });
        if (!viewportDocks_.isEmpty()) {
            viewportMenu_->addSeparator();
            for (QDockWidget* dock : viewportDocks_) {
                viewportMenu_->addAction(dock->toggleViewAction());
            }
        }
    });
}

void MainWindow::applyResolution(DecodeResolutionPolicy resolution, bool playing) {
    previewScale_ = decodeScale(resolution);
    viewerPace_.reset(); // measured again at the new size
    videoPreview_->setResolution(resolution, playing);
    partnerFrames_->setResolution(resolution, playing);
    mediaFrames_->setResolution(resolution, playing);
    // The shown frame until the decoders deliver; only pictures they scale
    // are decoded again.
    currentRawVideoFrame_ = atViewerResolution(std::move(currentRawVideoFrame_));
}

void MainWindow::followLoad(double speed) {
    if (speed == 0.0) {
        viewerPace_.reset();
        viewerFrameNs_ = 0;
    }
    viewerLoad_.playing = speed != 0.0;
    viewerLoad_.magnified = imageViewer_->viewTransform().zoom > 1.0;
    viewerLoad_.memory = memory_->hostLoad();
    viewerLoad_.frameTime = viewerPace_.share();
    const DecodeResolutionPolicy resolution = adaptiveResolution_.next(viewerLoad_);
    if (decodeScale(resolution) == previewScale_) {
        return;
    }
    applyResolution(resolution, speed > 0.0);
    showViewerResolution();
    if (speed == 0.0) {
        refreshViewersAfterPipelineChange();
    }
}

int MainWindow::effectivePreviewScale() const {
    return std::max(previewScale_, proxies_->inUse() ? ProxyFile::Scale : 1);
}

void MainWindow::createProxyMedia() {
    proxyProgress_ = new QToolButton(this);
    proxyProgress_->setObjectName(QStringLiteral("proxyProgress"));
    proxyProgress_->setAutoRaise(true);
    proxyProgress_->setToolTip(tr("Click to cancel the generation of proxies."));
    proxyProgress_->hide();
    statusBar()->addPermanentWidget(proxyProgress_);
    connect(proxyProgress_, &QToolButton::clicked, this, [this] { proxies_->cancel(); });

    ProxyMedia::Handlers handlers;
    handlers.changed = [this] {
        // Other files and another scale: the frame at the playhead again.
        preparedCutFrame_ = -1;
        if (multicamPanel_) {
            multicamPanel_->mediaChanged();
        }
        if (sourceMonitor_) {
            sourceMonitor_->setDecodePath(proxies_->decodePath(sourceMonitor_->path()));
        }
        currentRawVideoFrame_ = atViewerResolution(std::move(currentRawVideoFrame_));
        timelineWidget_->requestCurrentFrame();
        refreshViewersAfterPipelineChange();
    };
    handlers.progress = [this](const QString& file, double share, int waiting) {
        proxyProgress_->setVisible(!file.isEmpty());
        proxyProgress_->setText(waiting > 0 ? tr("Proxy %1: %2 % (%3 waiting)").arg(file).arg(qRound(share * 100.0)).arg(waiting)
                                            : tr("Proxy %1: %2 %").arg(file).arg(qRound(share * 100.0)));
    };
    handlers.failed = [this](const QString& message) { statusBar()->showMessage(message, 8000); };
    proxies_ = new ProxyMedia(std::move(handlers), this);
    if (QSettings().value(QStringLiteral("viewer/useProxies"), false).toBool()) {
        proxies_->setEnabled(true);
    }
}

void MainWindow::showMediaBinMenu(const QPoint& position) {
    QStringList videos;
    QStringList sequences;
    for (const QListWidgetItem* item : assetList_->selectedItems()) {
        const QString path = item->data(Qt::UserRole).toString();
        if (SequenceStream::handles(path)) {
            sequences.append(path); // scene-linear, and kept by the scratch drive: no proxies
        } else if (mediaTypes_.value(path) == QStringLiteral("video") && !proxies_->hasProxy(path)) {
            videos.append(path);
        }
    }
    QMenu menu(this);
    if (sequences.size() == 1) {
        menu.addAction(tr("Picture Sequence..."), this, [this, path = sequences.constFirst()] { editSequence(path); });
        menu.addAction(tr("Import Its First Picture"), this, [this, path = sequences.constFirst()] {
            const ImageSequence files = ImageSequence::find(MediaAddress::parse(path).path);
            importMediaPath(files.fileOf(files.first()));
        });
        menu.addSeparator();
    }
    const auto add = [&](const QString& label, ProxyCodec codec) {
        QAction* action = menu.addAction(label);
        action->setEnabled(!videos.isEmpty());
        connect(action, &QAction::triggered, this, [this, videos, codec] { proxies_->generate(videos, codec); });
    };
    add(tr("Generate Proxies (ProRes 422 Proxy)"), ProxyCodec::ProRes422Proxy);
    add(tr("Generate Proxies (DNxHR LB)"), ProxyCodec::DnxhrLb);
    if (proxies_->isGenerating()) {
        menu.addAction(tr("Cancel Proxy Generation"), this, [this] { proxies_->cancel(); });
    }
    QStringList recordings;
    for (int row = 0; row < assetList_->count(); ++row) { // in the order of the bin
        const QString path = assetPaths_.at(row);
        if (assetList_->item(row)->isSelected() && mediaTypes_.value(path) != QStringLiteral("image")) {
            recordings.append(path);
        }
    }
    menu.addSeparator();
    menu.addAction(tr("Create Multicam..."), this, [this, recordings] { createMulticam(recordings); })
        ->setEnabled(recordings.size() > 1 && recordings.size() <= MulticamGroup::MaximumAngles);
    menu.exec(assetList_->viewport()->mapToGlobal(position));
}

void MainWindow::createVideoPreview(std::shared_ptr<FrameBufferAllocator> frameMemory) {
    VideoPreview::Handlers handlers;
    handlers.present = [this](const VideoFrameDescriptor& frame) {
        QString notice;
        const bool shown = setViewerVideoFrame(frame, &notice);
        if (shown && viewerFrameNs_ > 0 && timelineWidget_->isPlaying()) {
            // Pictures of the old size say nothing about the new one.
            if (videoPreview_->decoder().statistics().switching) {
                viewerPace_.reset();
            } else {
                viewerPace_.shown(viewerTime_.nsecsElapsed(), viewerFrameNs_);
            }
        }
        if (!notice.isEmpty()) {
            statusBar()->showMessage(notice, 8000);
        }
        return shown;
    };
    handlers.loading = [this](bool loading) { setViewersLoading(loading); };
    handlers.ready = [this] { timelineWidget_->setVideoPlaybackReady(true); };
    handlers.failed = [this](const QString& message) {
        timelineWidget_->setVideoPlaybackReady(false);
        statusBar()->showMessage(tr("Video playback failed: %1").arg(message), 6000);
    };
    handlers.clockUs = [this] { return timelineWidget_->videoSourceClockUs(); };
    videoPreview_ = new VideoPreview(std::move(frameMemory), std::move(handlers), this);
}

QWidget* MainWindow::createViewerPanel(ImageViewer* viewer,
                                       const QString& modeObjectName) {
    auto* panel = new QWidget(this);
    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);
    // Top: 2D / 3D (Simplified View, Final Render), then the frame mode.
    auto* bar = new ViewportModeBar(panel);
    bar->setObjectName(modeObjectName + QStringLiteral("Dimension"));
    // Resolution the viewers decode and compute at; the export is always full.
    auto* resolution = new QComboBox(panel);
    resolution->setObjectName(modeObjectName + QStringLiteral("Resolution"));
    for (const auto& [name, policy] :
         {std::pair(tr("Auto"), AutoViewerResolution), std::pair(tr("Full"), forcedResolution(1)),
          std::pair(tr("Half"), forcedResolution(2)), std::pair(tr("Quarter"), forcedResolution(4))}) {
        resolution->addItem(name, policy.toInt());
    }
    resolution->setCurrentIndex(resolution->findData(adaptiveResolution_.policy().toInt()));
    resolution->setToolTip(tr("Playback resolution: Half and Quarter decode and compute 1/4 and 1/16 of the pixels.\n"
                              "Auto takes them while the load is too high for Full; a paused or magnified picture\n"
                              "is always complete. The export is always full resolution."));
    connect(resolution, &QComboBox::currentIndexChanged, this,
            [this, resolution] { setViewerResolution(DecodeResolutionPolicy::fromInt(resolution->currentData().toInt())); });
    viewerResolutionBoxes_.append(resolution);
    if (!viewerTools_) {
        viewerTools_ = new ViewerTools(this);
        connect(viewerTools_, &ViewerTools::changed, this, [this] { updateMaskOverlay(); });
    }
    auto* timecode = new QLabel(panel);
    timecode->setObjectName(modeObjectName + QStringLiteral("Timecode"));
    timecode->setToolTip(tr("SMPTE timecode at the playhead (start and drop-frame: Settings, Timeline)"));
    timecode->setText(QStringLiteral("00:00:00:00"));
    UiMetrics::applyMinWidth(*timecode, QStringLiteral("00:00:00;00"));
    viewportTimecodes_.append(timecode);
    bar->addControl(timecode);
    bar->addControl(viewerTools_->makeBar(bar));
    bar->addControl(resolution);
    auto* mode = new QComboBox(panel);
    mode->setObjectName(modeObjectName);
    mode->addItems({tr("Follow Current Frame"), tr("Hold Current Frame"),
                    tr("Tool Preview (no render output)")});
    if (auto* model = qobject_cast<QStandardItemModel*>(mode->model())) {
        model->item(2)->setEnabled(false);
    }
    mode->setToolTip(tr("View mode. Tool previews become available when a tool provides rendered frames."));
    bar->addControl(mode);
    layout->addWidget(bar);
    auto* stack = new QStackedWidget(panel);
    stack->addWidget(viewer);
    auto* scene = new SceneViewport(stack);
    scene->setOverlay(scene3dSettings_.overlay);
    scene->setSimulations(sceneFrames_ ? &sceneFrames_->simulations() : nullptr);
    scene->setBrushHandler([this](int nodeId, const std::string& strokes) { return applyFieldStrokes(nodeId, strokes); });
    scene->setEditHandler([this](int nodeId, const std::vector<std::pair<int, float>>& edits) {
        return applySceneGizmoEdit(nodeId, edits);
    });
    stack->addWidget(scene);
    layout->addWidget(stack, 1);
    viewportModes_.insert(viewer, mode);
    viewportFollowsCurrent_.insert(viewer, true);
    viewportBars_.insert(viewer, bar);
    viewportScenes_.insert(viewer, scene);
    viewportStacks_.insert(viewer, stack);
    bar->setSceneAvailable(sceneAtOutput_ != nullptr);
    connect(bar, &ViewportModeBar::modeChanged, this, [this, viewer] { applyViewportMode(viewer); });
    connect(mode, &QComboBox::currentIndexChanged, this,
            [this, viewer](int index) {
        const bool followsCurrent = index == 0;
        viewportFollowsCurrent_.insert(viewer, followsCurrent);
        updateMaskOverlay(); // handles only where the current frame is shown
        if (followsCurrent) {
            applyCurrentFrameToViewer(viewer);
        }
    });
    return panel;
}

void MainWindow::applyViewportMode(ImageViewer* viewer) {
    ViewportModeBar* bar = viewportBars_.value(viewer);
    QStackedWidget* stack = viewportStacks_.value(viewer);
    SceneViewport* scene = viewportScenes_.value(viewer);
    if (!bar || !stack || !scene) {
        return;
    }
    const bool simplified = bar->renderType() == ViewportModeBar::RenderType::Simplified;
    if (bar->view() == ViewportModeBar::View::View3D) {
        // The scene in space, shaded by the render type.
        scene->setShading(simplified ? Render3DOptions::Shading::Primitive : Render3DOptions::Shading::Final);
        scene->setDisplay(static_cast<Render3DOptions::Display>(bar->display()));
        scene->setRecipe(sceneAtOutput_, scenePictures(sceneAtOutput_.get(), scopedClip()));
        stack->setCurrentWidget(scene);
        return;
    }
    // 2D: the picture of the pipeline; Final as it is exported, Simplified
    // with primitive sampling and 3D shading (composeForViewer).
    stack->setCurrentWidget(viewer);
    if (viewerSimplified() != composedSimplified_) {
        refreshViewersAfterPipelineChange(); // composes the frame again
    } else if (viewportFollowsCurrent_.value(viewer, true)) {
        applyCurrentFrameToViewer(viewer);
    }
}

void MainWindow::setNodeViewerNode(int endpoint) {
    const TimelineClip* clip = scopedClip();
    nodeViewerNode_ = clip ? endpoint : EffectStack::Unconnected;
    nodeViewerClip_ = clip && endpoint != EffectStack::Unconnected ? clip->id : -1;
    if (clip && clip->effects && effectsPanel_) {
        // Its parameters, tracker panel and tool UI follow the viewed node.
        effectsPanel_->selectNode(clip->effects->indexOfNode(endpoint));
    }
    updateNodeViewer();
    updateMaskOverlay();
}

bool MainWindow::nodeViewerShowsSelected() const {
    if (!nodeViewer_ || !nodeViewer_->isVisible() || !nodeViewer_->showsPicture() || !effectsPanel_) {
        return false;
    }
    const int index = effectsPanel_->selectedIndex();
    const EffectStack& stack = effectsPanel_->stack();
    return index >= 0 && index < stack.size() &&
           stack.instances()[static_cast<std::size_t>(index)].nodeId == nodeViewerNode_;
}

void MainWindow::updateNodeViewer() {
    if (!nodeViewer_ || !nodeViewer_->isVisible()) {
        return; // off the Effects page: nothing is composed for it
    }
    const TimelineClip* clip = scopedClip();
    if (nodeViewerNode_ == EffectStack::Unconnected || !clip || clip->id != nodeViewerClip_) {
        // Nothing viewed, or another clip is edited now (its graph has other
        // nodes): the viewer starts empty again.
        nodeViewerNode_ = EffectStack::Unconnected;
        nodeViewerClip_ = -1;
        nodeViewer_->showEmpty();
        return;
    }
    const EffectStack stack = clip->effects ? *clip->effects : EffectStack();
    const bool pool = nodeViewerNode_ == EffectStack::MediaIn || nodeViewerNode_ == EffectStack::MediaOut;
    if (!pool && stack.indexOfNode(nodeViewerNode_) < 0) {
        nodeViewerNode_ = EffectStack::Unconnected; // the node was deleted
        nodeViewer_->showEmpty();
        return;
    }
    const int timelineFrame = currentRawVideoFrame_ && !currentFrameIsStill_ ? timelineFrameOf(*currentRawVideoFrame_)
                                                                             : currentTimelineFrame_;
    const QSize picture = clipRaster_.isEmpty() ? timelineSettings_.resolution : clipRaster_;
    EffectContext context = TimelineComposer::clipContext(*clip, timelineFrame, picture, composerFormat().rate, timelineSettings_.resolution);
    context.draft = true;
    const NodeView view = viewNode(stack, nodeViewerNode_);
    const QString title = endpointName(stack, nodeViewerNode_);
    nodeViewer_->setInfo(nodeInfo(stack, nodeViewerNode_, context, footageAlpha(clip)));
    switch (view.content) {
    case NodeView::Content::Scene: {
        std::shared_ptr<const SceneRecipe> recipe = stack.sceneOfNode(context, nodeViewerNode_);
        nodeViewer_->scene()->setShading(viewerSimplified() ? Render3DOptions::Shading::Primitive
                                                            : Render3DOptions::Shading::Final);
        nodeViewer_->scene()->setOverlay(scene3dSettings_.overlay);
        // The view itself finds out whether the scene or a picture is new.
        ScenePictures pictures = scenePictures(recipe.get(), clip);
        nodeViewer_->showScene(title, view.note, std::move(recipe), std::move(pictures));
        return;
    }
    case NodeView::Content::Nothing:
        nodeViewer_->showNothing(title, view.note);
        return;
    case NodeView::Content::Picture:
        break;
    }
    const TimelineFrameLayers layers = timelineWidget_->timeline().layersAt(timelineFrame);
    if (!layers.primary || layers.primary->id != clip->id) {
        nodeViewer_->showNothing(title, tr("The edited clip is not the picture at the playhead: move the playhead "
                                           "onto it to see the node."));
        return;
    }
    if (!currentRawVideoFrame_) {
        nodeViewer_->showNothing(title, tr("The Node Viewer needs the GPU (Vulkan) viewer path."));
        return;
    }
    // The shown frame once more, composed with Media Out on the node: the
    // same pipeline as the render output, only the graph differs.
    auto processing = std::make_shared<VideoFrameProcessing>();
    processing->composition = TimelineComposer::composeNodeView(*clip, view.graph, timelineFrame,
                                                                currentRawVideoFrame_->outputSize(), viewerSimplified(),
                                                                composerFormat());
    processing->primaryMedia =
        mediaPictures(processing->composition.primaryMedia(), clip);
    QString note = view.note;
    if (view.pictureOf == EffectStack::MediaIn && TimelineWidget::isComposition(clip->sourcePath)) {
        note = tr("Media In of a Composition clip is an empty picture: wire the shot (a Media node from the bin) "
                  "into the node.");
    }
    nodeViewer_->showPicture(title, note);
    // A mask is its coverage; over black it would be multiplied by itself.
    const bool mask = stack.streamOf(view.pictureOf) == EffectStream::Mask;
    nodeViewer_->viewer()->setChannelView(mask && channelView_.isDefault() ? ChannelView{ViewerChannel::Alpha, false} : channelView_);
    QString notice;
    nodeViewer_->viewer()->setVideoFrame(VideoFrameProcessing::attach(*currentRawVideoFrame_, std::move(processing)),
                                         &notice);
    nodeViewer_->viewer()->setLoading(false);
}

void MainWindow::effectNodeSelected(const EffectsPanel& panel) {
    updateMaskOverlay();
    const std::vector<EffectInstance>& nodes = panel.stack().instances();
    const int index = panel.selectedIndex();
    if (index < 0 || static_cast<std::size_t>(index) >= nodes.size()) {
        return;
    }
    const int nodeId = nodes[static_cast<std::size_t>(index)].nodeId;
    for (SceneViewport* scene : std::as_const(viewportScenes_)) {
        scene->selectGraphNode(nodeId);
    }
    if (nodeViewer_) {
        nodeViewer_->scene()->selectGraphNode(nodeId);
    }
}

void MainWindow::updateFieldBrush() {
    std::optional<FieldBrush::Setup> setup;
    const int index = effectsPanel_->selectedIndex();
    const EffectStack& stack = effectsPanel_->stack();
    if (index >= 0 && index < stack.size() && scopedClip()) {
        const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
        if (SimulationGraph::opOf(stack, node.nodeId) == SimulationOp::PaintField) {
            using namespace PaintFieldValues;
            const std::vector<float> values = node.valuesAt(effectsPanel_->time());
            const auto vectorAt = [&values](int i) { return Vec3{values[static_cast<std::size_t>(i)], values[static_cast<std::size_t>(i) + 1], values[static_cast<std::size_t>(i) + 2]}; };
            setup.emplace();
            setup->node = node.nodeId;
            setup->container = node.container;
            setup->text = node.text.toStdString();
            setup->brush.radius = values[Radius];
            setup->brush.strength = values[Strength];
            setup->brush.softness = values[Softness];
            setup->brush.erases = values[Erase] > 0.5F;
            setup->centre = vectorAt(Centre);
            setup->size = vectorAt(Size);
            setup->vectors = values[Paints] > 0.5F;
        }
    }
    for (SceneViewport* scene : std::as_const(viewportScenes_)) {
        scene->setBrush(setup);
    }
    if (nodeViewer_) {
        nodeViewer_->scene()->setBrush(setup);
    }
}

bool MainWindow::applyFieldStrokes(int nodeId, const std::string& strokes) {
    const int index = effectsPanel_ ? effectsPanel_->stack().indexOfNode(nodeId) : -1;
    if (index < 0) {
        return false;
    }
    timelineWidget_->endEdit();
    const bool edited = effectsPanel_->editText(index, QString::fromStdString(strokes));
    timelineWidget_->endEdit(); // one stroke, one step
    updateFieldBrush();
    return edited;
}

bool MainWindow::applySceneGizmoEdit(int nodeId, const std::vector<std::pair<int, float>>& edits) {
    // The Effects page holds the scoped clip's graph (the one the recipe
    // came from): the edit goes through it like a parameter edit, so the
    // clip, the keys, the undo step and both views follow.
    const int index = effectsPanel_ ? effectsPanel_->stack().indexOfNode(nodeId) : -1;
    if (index < 0) {
        return false;
    }
    if (CameraTrackResults::trackDrivesPose(effectsPanel_->stack(), nodeId, effectsPanel_->time())) {
        // Follow: the solved track replaces the pose, the move would vanish.
        statusBar()->showMessage(
            tr("This camera follows its Camera Tracker (3D): switch Track Mode to Track + Offset to move it."), 5000);
        return false;
    }
    timelineWidget_->endEdit(); // a value turned just before stays its own step
    const bool edited = effectsPanel_->editValues(index, edits);
    timelineWidget_->endEdit(); // one drag, one step
    if (!edited) {
        statusBar()->showMessage(
            tr("The transform is animated: set a keyframe here or turn on Auto-Key."), 5000);
        return false;
    }
    return true;
}

void MainWindow::updateSceneViews(bool force) {
    if (!timelineWidget_) {
        return;
    }
    // Called per shown frame and per edit: the same inputs give the same
    // recipe, so the graph is not compiled again.
    const TimelineClip* keyed = scopedClip();
    SceneViewKey key;
    if (keyed) {
        key.clip = keyed->id;
        key.graph = keyed->effects.get();
        key.startFrame = keyed->startFrame;
        key.sourceStartFrame = keyed->sourceStartFrame;
        key.durationFrames = keyed->durationFrames;
    }
    key.playhead = timelineWidget_->playheadFrame();
    key.picture = clipRaster_.isEmpty() ? timelineSettings_.resolution : clipRaster_;
    if (!force && sceneViewKey_ && *sceneViewKey_ == key) {
        showSceneViews(); // a picture of it may have been decoded
        return;
    }
    sceneViewKey_ = key;
    ScopedProbe probe(Probe::SceneViews);
    // The clip whose graph the Effects page and the Composition window edit
    // (pinned, else the top clip at the playhead): its scene is the one the
    // user builds, so the switch follows exactly that graph.
    const TimelineClip* clip = scopedClip();
    std::shared_ptr<const SceneRecipe> recipe;
    QString reason;
    if (!clip) {
        reason = tr("No 3D: no video clip at the playhead.");
    } else if (!clip->effects) {
        reason = tr("No 3D: the clip has no node graph yet.");
    } else {
        const QSize picture = clipRaster_.isEmpty() ? timelineSettings_.resolution : clipRaster_;
        EffectContext context = TimelineComposer::clipContext(
            *clip, timelineWidget_->playheadFrame(), picture, composerFormat().rate, timelineSettings_.resolution);
        context.draft = true;
        const EffectStack& graph = *clip->effects;
        {
            ScopedProbe compile(Probe::GraphCompile);
            recipe = graph.sceneAtOutput(context);
        }
        if (!recipe) {
            reason = graph.isConnected()
                         ? tr("No 3D: no Render 3D with a scene on the path into Media Out.")
                         : tr("No 3D: Media Out is not connected.");
        }
    }
    // A wrong alpha state of the shown graph (Stack/AlphaState.h).
    const std::vector<AlphaWarning> alpha =
        clip && clip->effects ? alphaWarnings(*clip->effects, footageAlpha(clip)) : std::vector<AlphaWarning>();
    const QString warning = alpha.empty() ? QString() : tr("Alpha: %1").arg(alpha.front().text);
    sceneAtOutput_ = std::move(recipe);
    for (auto it = viewportBars_.cbegin(); it != viewportBars_.cend(); ++it) {
        it.value()->setSceneAvailable(sceneAtOutput_ != nullptr, reason);
        it.value()->setWarning(warning);
    }
    showSceneViews();
}

void MainWindow::showSceneViews() {
    for (auto it = viewportBars_.cbegin(); it != viewportBars_.cend(); ++it) {
        SceneViewport* scene = viewportScenes_.value(it.key());
        if (scene && it.value()->view() == ViewportModeBar::View::View3D) {
            scene->setRecipe(sceneAtOutput_, scenePictures(sceneAtOutput_.get(), scopedClip()));
        }
    }
}

ScenePictures MainWindow::scenePictures(const SceneRecipe* recipe, const TimelineClip* clip) {
    return recipe && sceneFrames_
               ? sceneFrames_->pictures(*recipe, sceneFootage(recipe->pictures, clip)) : ScenePictures();
}

void MainWindow::setMainViewerDetached(bool detached) {
    if (detached == (detachedViewerWindow_ != nullptr)) {
        return;
    }
    if (detached) {
        QWidget* panel = takeCentralWidget();
        if (!panel) {
            panel = mainViewerPanel_;
        }
        auto* placeholder = new QLabel(
            tr("The main viewer is open in a separate window."), this);
        placeholder->setWordWrap(true);
        placeholder->setAlignment(Qt::AlignCenter);
        setCentralWidget(placeholder);

        auto* window = new DetachedViewerWindow(
            this, [this] { setMainViewerDetached(false); });
        window->setObjectName(QStringLiteral("detachedMainViewerWindow"));
        window->setWindowTitle(tr("Main Viewer"));
        window->resize(1000, 700);
        window->setCentralWidget(panel);
        detachedViewerWindow_ = window;
        QSettings settings;
        const QByteArray geometry = settings.value(
            QStringLiteral("workspace/detachedViewerGeometry")).toByteArray();
        if (!geometry.isEmpty()) {
            window->restoreGeometry(geometry);
        }
        window->show();
        if (viewportFollowsCurrent_.value(imageViewer_, true)) {
            applyCurrentFrameToViewer(imageViewer_);
        }
        return;
    }

    QWidget* panel = detachedViewerWindow_->takeCentralWidget();
    detachedViewerWindow_->hide();
    detachedViewerWindow_->deleteLater();
    detachedViewerWindow_ = nullptr;
    QWidget* placeholder = takeCentralWidget();
    delete placeholder;
    setCentralWidget(panel);
    if (viewportFollowsCurrent_.value(imageViewer_, true)) {
        applyCurrentFrameToViewer(imageViewer_);
    }
}

void MainWindow::applyCurrentFrameToViewer(ImageViewer* viewer) {
    // Video frames and GPU stills both have a descriptor.
    if (currentVideoFrame_) {
        QString notice;
        viewer->setVideoFrame(currentVideoFrame_, &notice);
        if (!notice.isEmpty()) {
            statusBar()->showMessage(notice, 8000);
        }
    } else {
        viewer->setImage(currentViewerImage_);
    }
    viewer->setLoading(currentViewerLoading_);
}

void MainWindow::createViewport(int viewportId) {
    if (viewportId <= 0) {
        viewportId = nextViewportId_++;
    } else {
        nextViewportId_ = std::max(nextViewportId_, viewportId + 1);
    }

    auto* viewer = new ImageViewer(this);
    viewer->setChannelView(channelView_);
    viewer->setStatusHandler([this](const QString& message) {
        statusBar()->showMessage(message, 8000);
    });
    viewer->setCpuFrameTransform(
        [this](const QImage& image) { return cpuVideoFrameColor(image); });
    QWidget* panel = createViewerPanel(
        viewer, QStringLiteral("viewportMode_%1").arg(viewportId));
    auto* dock = createDock(tr("Viewport %1").arg(viewportId),
                            QStringLiteral("viewportDock_%1").arg(viewportId),
                            panel, this, Qt::RightDockWidgetArea);
    dock->setAllowedAreas(Qt::AllDockWidgetAreas);
    dock->setFeatures(QDockWidget::DockWidgetMovable |
                      QDockWidget::DockWidgetFloatable |
                      QDockWidget::DockWidgetClosable);
    viewportDocks_.append(dock);
    viewportViewers_.append(viewer);
    connect(dock, &QDockWidget::visibilityChanged, this,
            [this, viewer](bool visible) {
        if (visible && viewportFollowsCurrent_.value(viewer, true)) {
            applyCurrentFrameToViewer(viewer);
        }
    });
    dock->show();
    dock->raise();
}

void MainWindow::restoreWorkspace() {
    QSettings settings;
    if (settings.value(QStringLiteral("workspace/detachedViewer"), false).toBool()) {
        setMainViewerDetached(true);
    }
    const int viewportCount = std::max(0, settings.value(
        QStringLiteral("workspace/viewportCount"), 0).toInt());
    for (int id = 1; id <= viewportCount; ++id) {
        createViewport(id);
    }

    const QByteArray geometry = settings.value(
        QStringLiteral("workspace/windowGeometry")).toByteArray();
    if (!geometry.isEmpty()) {
        restoreGeometry(geometry);
    }
    const QByteArray state = settings.value(
        QStringLiteral("workspace/windowState")).toByteArray();
    if (!state.isEmpty() && !restoreState(state, 1)) {
        statusBar()->showMessage(tr("The saved workspace layout could not be restored."), 8000);
    }
}

void MainWindow::saveWorkspace() {
    QSettings settings;
    settings.setValue(QStringLiteral("workspace/windowGeometry"), saveGeometry());
    settings.setValue(QStringLiteral("workspace/windowState"), saveState(1));
    settings.setValue(QStringLiteral("workspace/viewportCount"), viewportDocks_.size());
    settings.setValue(QStringLiteral("workspace/detachedViewer"),
                       detachedViewerWindow_ != nullptr);
    if (detachedViewerWindow_) {
        settings.setValue(QStringLiteral("workspace/detachedViewerGeometry"),
                          detachedViewerWindow_->saveGeometry());
    }
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        statusBar()->showMessage(tr("Could not save the workspace layout."), 8000);
    }
}

void MainWindow::showSettingsDialog() {
    SettingsDialog dialog(shortcutManager_, timelineSettings_, this);
    dialog.setScene3DSettings(scene3dSettings_);
    const MemorySettings memory = MemorySettings::load(QSettings());
    dialog.setMemorySettings(memory);
    dialog.setAutosaveMinutes(SavingSettingsPage::loadMinutes(QSettings()));
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const TimelineSettings settings = dialog.timelineSettings();
    const Scene3DSettings scene3d = dialog.scene3DSettings();
    // The last accepted settings become the default for new projects.
    QSettings userSettings;
    userSettings.setValue(QStringLiteral("timeline/defaultSettings"),
                          QJsonDocument(settings.toJson()).toJson(QJsonDocument::Compact));
    userSettings.setValue(QStringLiteral("scene3d/defaultSettings"),
                          QJsonDocument(scene3d.toJson()).toJson(QJsonDocument::Compact));
    SavingSettingsPage::saveMinutes(userSettings, dialog.autosaveMinutes());
    if (autosave_) {
        autosave_->setMinutes(dialog.autosaveMinutes());
    }
    if (dialog.memorySettings() != memory) {
        dialog.memorySettings().save(userSettings);
        applyMemorySettings(dialog.memorySettings());
    }
    if (settings != timelineSettings_) {
        applyTimelineSettings(settings);
        setProjectDirty(true);
        statusBar()->showMessage(
            tr("Timeline settings: %1").arg(timelineSettingsSummary(settings)), 6000);
    }
    if (scene3d != scene3dSettings_) {
        applyScene3DSettings(scene3d);
        setProjectDirty(true);
        refreshViewersAfterPipelineChange();
    }
}

void MainWindow::setSignalLimit(SignalLimit limit) {
    if (limit != timelineSettings_.signalLimit) {
        TimelineSettings settings = timelineSettings_;
        settings.signalLimit = limit;
        applyTimelineSettings(settings);
        setProjectDirty(true);
    }
}

void MainWindow::showTimecode(int frame) {
    const QString text = timelineWidget_->timeline().timecode().at(frame);
    for (QLabel* label : std::as_const(viewportTimecodes_)) {
        label->setText(text);
    }
}

void MainWindow::applyMemorySettings(const MemorySettings& settings) {
    MemoryTierManager::configureShared(settings.tiers());
    SimulationStore::configureShared(settings.scratchDirectory);
    if (frameUploader_) {
        // The caches keep to their own budget; the pool must not stop them.
        frameUploader_->hostFramePool()->setBudget(MemoryTierManager::shared()->hostBudget());
    }
    memory_ = MemoryTierManager::shared();
}

void MainWindow::applyScene3DSettings(const Scene3DSettings& settings) {
    scene3dSettings_ = settings;
    if (sceneFrames_) {
        // Viewer renders: the timeline format, with the 3D helpers.
        SceneFrameSource::Settings source = settings.sourceSettings(timelineSettings_.resolution, true);
        source.color = colorTransformRequest();
        sceneFrames_->setSettings(source);
    }
    for (SceneViewport* scene : std::as_const(viewportScenes_)) {
        scene->setOverlay(settings.overlay);
    }
    // The effect graph and the 3D views see the scene through the same assets
    // and import options as the renders (viewer and export alike).
    auto host = std::make_shared<SceneHost>();
    host->defaultCamera = settings.defaultCamera;
    const std::shared_ptr<SceneAssetCache> assets =
        sceneFrames_ ? sceneFrames_->sharedAssets() : std::make_shared<SceneAssetCache>();
    const SceneImportOptions import = settings.sourceSettings(timelineSettings_.resolution, false).import;
    host->evaluate = [assets, import](const SceneRecipe& recipe) {
        return evaluateRecipe(recipe, *assets, import);
    };
    SceneHost::setShared(std::move(host));
}

void MainWindow::applyChannelView(const ChannelView& view) {
    channelView_ = view;
    for (ImageViewer* viewer : viewportViewers_) {
        viewer->setChannelView(view);
    }
    if (nodeViewer_) {
        nodeViewer_->viewer()->setChannelView(view);
        updateNodeViewer();
    }
    sourceMonitor_->viewer()->setChannelView(view);
}

void MainWindow::applyTimelineSettings(const TimelineSettings& settings) {
    timelineSettings_ = settings;
    const FrameRate previousRate = timelineWidget_->frameRate();
    timelineWidget_->setFrameRate(settings.frameRate);
    timelineWidget_->setTimecode(settings.dropFrame, settings.startTimecode);
    showTimecode(timelineWidget_->playheadFrame());
    if (previousRate != settings.frameRate && !loadingProject_) {
        // Like the keys of the clips: positions of the mix keep their time.
        TimelineProcessing processing = processing_;
        processing.audioMix.rescaleKeys(previousRate, settings.frameRate);
        setTimelineProcessing(processing, false);
        timelineWidget_->clearHistory(); // its frames are those of the old rate
    }
    // Composition clips work in a transparent picture of the format.
    partnerStills_.remove(QLatin1String(TimelineWidget::CompositionSource));
    timelineWidget_->setCompositionSize(settings.resolution);
    timelineWidget_->setFrameRateConversion(settings.frameRateConversion);
    applyViewerPrecision();
    if (scopesPanel_) {
        scopesPanel_->setLimit(settings.signalLimit);
    }
    colorCacheSourceKey_ = -1;
    colorCacheImage_ = {};
    // GPU video: the same OCIO pipeline as two shaped 3D LUTs (input ->
    // working, working -> display/view) that the viewer's fragment shader
    // applies around the working-space effects; identity stages are skipped.
    QString lutError;
    VulkanVideoSettings::setColorPipeline(
        ColorManagement::instance().bakePipeline(colorTransformRequest(),
                                                 ColorLut3D::DefaultSize, &lutError));
    if (!lutError.isEmpty() && ColorManagement::instance().isOcioAvailable()) {
        statusBar()->showMessage(tr("Color management failed: %1").arg(lutError), 8000);
    }
    // 3D renders follow the timeline format.
    applyScene3DSettings(scene3dSettings_);
    refreshViewersAfterPipelineChange();
    // Frames, pixels and shares they show are those of the format.
    refreshClipInspector();
    refreshEffectPanels();
    timelineWidget_->setFormatSummary(timelineSettingsSummary(settings));
}

void MainWindow::applyViewerPrecision() {
    const int bits = TimelineSettings::intermediateBitsPerChannel(timelineSettings_.bitDepth);
    VulkanVideoSettings::setWorkingPrecision(viewerPrecision_.value_or(
        bits == 32 ? VulkanWorkingPrecision::Rgba32F
                   : bits == 16 ? VulkanWorkingPrecision::Rgba16F : VulkanWorkingPrecision::Rgba8));
}

TimelineComposer::Format MainWindow::composerFormat() const {
    TimelineComposer::Format format;
    const FrameRate& rate = timelineWidget_->frameRate();
    format.rate = rate;
    format.picture = [this](const QString& path) { return mediaFacts_.value(path).picture; };
    format.effectsOnCanvas = timelineSettings_.effectsOnCanvas;
    format.timelineSize = timelineSettings_.resolution;
    format.previewScale = effectivePreviewScale();
    const ColorManagement::Working working = ColorManagement::instance().working(colorTransformRequest());
    format.linear = working.linear;
    format.working = working.identity;
    std::tie(format.keyClip, format.keyStage) = shownKey();
    return format;
}

void MainWindow::refreshViewersAfterPipelineChange() {
    colorCacheSourceKey_ = -1;
    colorCacheImage_ = {};
    // Graph edits, settings, new media node pictures: the 2D / 3D switch
    // and the Simplified Views follow at once (also with nothing shown).
    updateSceneViews(true);
    if (!currentVideoFrame_ && !currentViewerSourceImage_.isNull()) {
        setViewerImage(currentViewerSourceImage_);
    } else if (currentVideoFrame_) {
        composeShownFrame();
    }
}

// The shown picture with fresh processing (LUT, effects, looks): a new
// descriptor of the same planes, nothing is decoded.
void MainWindow::composeShownFrame() {
    if (timelineWidget_->isPlaying() && !hasPictureOfPlayhead()) {
        return; // a cut: the next clip's picture is on its way, this one does not carry its graph
    }
    if (currentRawVideoFrame_) {
        if (!adoptComposed(withTimelineProcessing(*currentRawVideoFrame_, currentFrameIsStill_))) {
            return;
        }
    } else {
        currentVideoFrame_ = std::make_shared<const VideoFrameDescriptor>(*currentVideoFrame_);
    }
    for (ImageViewer* viewer : viewportViewers_) {
        if (viewportFollowsCurrent_.value(viewer, true)) {
            applyCurrentFrameToViewer(viewer);
        }
    }
    updateNodeViewer();
}

bool MainWindow::hasPictureOfPlayhead() const {
    const TimelineClip* clip = timelineWidget_->timeline().shownVideoClipAt(currentTimelineFrame_);
    if (!clip) {
        return true;
    }
    const QString path = QString::fromStdString(clip->sourcePath);
    return mediaTypes_.value(path) == QStringLiteral("video") ? !currentFrameIsStill_ && currentRawSource_ == proxies_->decodePath(path)
                                                              : currentFrameIsStill_;
}

bool MainWindow::adoptComposed(std::shared_ptr<const VideoFrameDescriptor> composed) {
    if (currentVideoFrame_ && frameHold_.keeps(!composedLacksLayer_)) {
        if (!heldPicture_.isActive()) {
            heldPicture_.start();
        }
        return false;
    }
    if (!composedLacksLayer_) {
        heldPicture_.stop();
    }
    currentVideoFrame_ = std::move(composed);
    return true;
}

void MainWindow::setTimelineProcessing(const TimelineProcessing& processing, bool updatePanels) {
    const bool effectsChanged = updatePanels || processing.effects != processing_.effects;
    const bool mixChanged = updatePanels || processing.audioMix != processing_.audioMix;
    const bool changed = !(processing == processing_);
    processing_ = processing;
    if (mixChanged) {
        // Heard first; then mixer and room, which edit the same mix, show what
        // the other did.
        timelineMixer_->setMix(processing_.audioMix);
        mixerPanel_->setMix(processing_.audioMix);
        spatialPanel_->setMix(processing_.audioMix);
        processingPanel_->setMix(processing_.audioMix);
        refreshClipInspector();
        timelineWidget_->setAudioMix(processing_.audioMix, !updatePanels && !loadingProject_);
    }
    if (effectsChanged) {
        workingEffects_ = processing_.effects;
        // In place: the panel that made the change keeps its controls.
        refreshEffectPanels();
        updateViewerEffects(true);
        refreshViewersAfterPipelineChange();
    }
    if (changed && !updatePanels && !loadingProject_) {
        setProjectDirty(true);
    }
}

void MainWindow::updateViewerEffects(bool force) {
    if (!force && !workingEffects_.isTimeDependent()) {
        return;
    }
    // GPU frames carry their own composition (withTimelineProcessing); the
    // global chain stays empty. The CPU fallback builds the chain in
    // applyColorPipeline().
    VulkanVideoSettings::setWorkingEffects({});
    colorCacheSourceKey_ = -1;
}

namespace {

// `frame` is the picture `request` asks for.
bool showsAt(const VideoFrameDescriptor& frame, const TimelineWidget::SourceFrameRequest& request) {
    return frame.ptsUs >= 0 && request.sourceRate.isValid() &&
           std::abs(frame.ptsUs - request.mapping.frameTime.toMicroseconds()) <
               request.sourceRate.frameDuration().toMicroseconds() / 2;
}

} // namespace

int MainWindow::timelineFrameOf(const VideoFrameDescriptor& frame) const {
    const TimelineFrameLayers layers =
        timelineWidget_->timeline().layersAt(currentTimelineFrame_);
    const TimelineClip* clip = layers.primary;
    if (!clip || frame.ptsUs < 0 || 
        proxies_->decodePath(QString::fromUtf8(clip->sourcePath.c_str())) != videoPreview_->path()) {
        return currentTimelineFrame_;
    }
    // One picture may show for several frames (slow clips, sources of a lower
    // rate); keys go on under it, so it belongs to the one at the playhead.
    const TimelineWidget::SourceFrameRequest now = timelineWidget_->sourceFrameRequest(*clip, currentTimelineFrame_);
    if (showsAt(frame, now)) {
        return currentTimelineFrame_;
    }
    // Source time -> timeline frame of this clip (nearest frame start).
    const FrameRate& rate = timelineWidget_->frameRate();
    const qint64 halfFrameUs = rate.frameDuration().toMicroseconds() / 2;
    const std::int64_t sourceFrame =
        rate.frameAt(RationalTime::fromMicroseconds(frame.ptsUs + halfFrameUs));
    std::int64_t timelineFrame = sourceFrame - clip->sourceStartFrame + clip->startFrame;
    if (!clip->retime.isNeutral()) {
        const RationalTime at = clip->retime.retimedTime(rate.timeOfFrame(sourceFrame), rate.frameDuration(), clip->sourceLength());
        timelineFrame = rate.nearestFrame(at) - clip->sourceStartFrame + clip->startFrame;
    }
    return static_cast<int>(std::clamp<std::int64_t>(timelineFrame, clip->startFrame,
                                                     clip->endFrame() - 1));
}

std::shared_ptr<const VideoFrameDescriptor> MainWindow::withTimelineProcessing(
    const VideoFrameDescriptor& frame, bool still) {
    if (!showsPictures_) {
        return std::make_shared<const VideoFrameDescriptor>(frame);
    }
    const ScopedProbe probe(Probe::FrameCompose);
    const int timelineFrame = still ? currentTimelineFrame_ : timelineFrameOf(frame);
    const TimelineFrameLayers layers =
        timelineWidget_->timeline().layersAt(timelineFrame);
    composedFrame_ = timelineFrame;
    composedLacksLayer_ = false;
    mediaFrames_->beginFrame();
    auto processing = std::make_shared<VideoFrameProcessing>();
    composedSimplified_ = viewerSimplified();
    composedKey_ = shownKey();
    TimelineComposer::Format format = composerFormat();
    std::shared_ptr<const VideoFrameDescriptor> partner;
    if (layers.secondary) {
        // The second picture of the transition: a still from the media
        // registry, a video from the partner decoder (it may lag a frame
        // while playing and composes again when the frame arrives).
        const QString path = QString::fromUtf8(layers.secondary->sourcePath.c_str());
        partner = stillPicture(path);
        if (!partner) {
            if (partnerFrames_) {
                const TimelineWidget::SourceFrameRequest request =
                    timelineWidget_->sourceFrameRequest(*layers.secondary, timelineFrame);
                partner = partnerFrames_->frame(proxies_->decodePath(path), request.mapping.frameTime.toMicroseconds());
                composedLacksLayer_ = !partner;
            }
        }
        partner = atViewerResolution(std::move(partner));
        format.secondarySize = partner ? partner->outputSize() : QSize();
    } else if (layers.overNothing) {
        partner = std::make_shared<const VideoFrameDescriptor>(frame); // only its size counts
    }
    // The picture keeps its own format (canvas = this frame) or is fitted
    // into the timeline's (effects canvas); the partner is fitted into it.
    processing->composition = TimelineComposer::composeForViewer(
        layers, timelineFrame, timelineWidget_->totalFrames(), processing_.effects,
        frame.outputSize(), viewerGradeCompare(), composedSimplified_, format);
    processing->secondary = partner;
    processing->composition.hasSecondary = partner != nullptr;
    // What had to be decoded for this frame, at full size.
    viewerLoad_.pixels = 0;
    viewerLoad_.streams4K = 0;
    if (!still) {
        viewerLoad_.add(frame.pictureSize());
    }
    if (layers.secondary && partner && mediaTypes_.value(QString::fromStdString(layers.secondary->sourcePath)) == QStringLiteral("video")) {
        viewerLoad_.add(partner->pictureSize());
    }
    // Media nodes of the graph: their pictures by slot, as the export does.
    processing->primaryMedia = mediaPictures(processing->composition.primaryMedia(), layers.primary);
    shownAnalyses_ = analysesOf(processing->composition.primaryMedia(), layers.primary);
    if (processing->composition.hasSecondary) {
        processing->secondaryMedia =
            mediaPictures(processing->composition.secondary.chain().media(), layers.secondary);
        for (AnalysisRequest& request :
             analysesOf(processing->composition.secondary.chain().media(), layers.secondary)) {
            shownAnalyses_.push_back(std::move(request));
        }
    }
    prefetchAnalyses(timelineFrame, frame.outputSize());
    updateEngineNotice();
    if (waitForAnalyses_) { // not from within the delivery of a frame
        QMetaObject::invokeMethod(this, [this] { updateAnalysisWait(); }, Qt::QueuedConnection);
    }
    // The 3D view follows the shown frame (playhead, clip, aspect).
    const auto shown = VideoFrameProcessing::attach(frame, std::move(processing));
    clipRaster_ = VideoFrameProcessing::clipRaster(*shown).size;
    updateSceneViews();
    return shown;
}

std::shared_ptr<const VideoFrameDescriptor> MainWindow::atViewerResolution(
    std::shared_ptr<const VideoFrameDescriptor> picture) const {
    if (!picture) {
        return picture;
    }
    // Decoded smaller than that: as it is, until the larger one arrives.
    const int scale = std::max(effectivePreviewScale(), picture->storedScale);
    if (picture->previewScale == scale) {
        return picture;
    }
    auto scaled = std::make_shared<VideoFrameDescriptor>(*picture); // shares the planes
    scaled->previewScale = scale;
    return scaled;
}

void MainWindow::setViewerResolution(DecodeResolutionPolicy policy) {
    if (policy == adaptiveResolution_.policy()) {
        return;
    }
    adaptiveResolution_.setPolicy(policy);
    QSettings().setValue(QStringLiteral("viewer/resolution"), policy.toInt());
    applyResolution(adaptiveResolution_.next(viewerLoad_), timelineWidget_->playbackSpeed() > 0.0);
    showViewerResolution();
    refreshViewersAfterPipelineChange();
}

void MainWindow::showViewerResolution() {
    const QString automatic = previewScale_ == 1 ? tr("Auto") : previewScale_ == 2 ? tr("Auto (Half)") : tr("Auto (Quarter)");
    const int policy = adaptiveResolution_.policy().toInt();
    for (const QPointer<QComboBox>& box : std::as_const(viewerResolutionBoxes_)) {
        if (!box) {
            continue; // its viewport is gone
        }
        const QSignalBlocker blocker(box.data());
        box->setCurrentIndex(box->findData(policy));
        const bool isAuto = adaptiveResolution_.policy().testFlag(DecodeResolution::Auto);
        box->setItemText(box->findData(AutoViewerResolution.toInt()), isAuto ? automatic : tr("Auto"));
    }
}

std::shared_ptr<const VideoFrameDescriptor> MainWindow::stillPicture(const QString& path) {
    auto still = partnerStills_.value(path);
    if (!still) {
        const QImage image = timelineWidget_->stillMedia().value(path);
        if (!image.isNull()) {
            still = VideoFrameDescriptor::fromImage(image);
            partnerStills_.insert(path, still);
        }
    }
    return still;
}

std::vector<std::shared_ptr<const VideoFrameDescriptor>> MainWindow::mediaPictures(
    const std::vector<EffectMediaRequest>& requests, const TimelineClip* clip) {
    std::vector<std::shared_ptr<const VideoFrameDescriptor>> pictures(requests.size());
    if (requests.empty()) {
        return pictures;
    }
    const FrameRate& rate = timelineWidget_->frameRate();
    const QHash<QString, MediaTimebase> timebases = timelineWidget_->mediaTimebases();
    // From the top down (a chain lists what lies lowest first): should the
    // decoders not reach, the lowest layer goes without.
    for (std::size_t slot = requests.size(); slot-- > 0;) {
        const EffectMediaRequest& request = requests[slot];
        std::shared_ptr<const VideoFrameDescriptor> picture;
        if (request.isAnalysis()) {
            // From the cache, else the worker starts on it; a neighbouring
            // frame stands in for it until then.
            for (const AnalysisRequest& analysis : analysesOf({request}, clip)) {
                FrameAnalyses::Picture result = analyses_->frame(analysis);
                picture = std::move(result.frame);
                const QString name = request.isMatte() ? tr("AI Core Matte") : tr("Clean Plate");
                if (result.state == AnalysisSource::State::Failed) {
                    statusBar()->showMessage(tr("%1: %2").arg(name, result.error), 4000);
                } else if (result.state != AnalysisSource::State::Exact && !timelineWidget_->isPlaying()) {
                    statusBar()->showMessage(tr("%1: computing this frame …").arg(name), 4000);
                }
            }
        } else if (request.isRendered()) {
            // Render 3D, a deep graph: a GPU render in the working space (cached by its key).
            picture = sceneFrames_ ? sceneFrames_->frame(request, sceneFootage(request.worn(), clip)) : nullptr;
            if (!picture && sceneFrames_ && !sceneFrames_->lastError().isEmpty()) {
                statusBar()->showMessage(sceneFrames_->lastError(), 6000);
            }
        } else if (const QString file = MediaAddress::sourceOf(request.media),
                   type = MediaAddress::isBaked(file) ? QStringLiteral("video") : mediaTypes_.value(file);
                   type == QStringLiteral("video") || (type == QStringLiteral("image") && file != request.media)) {
            // A layer of a still is read like a sequence of one picture.
            const SourceFrameMapping mapping = TimelineComposer::mediaFrame(
                request, rate, timebases.value(file, MediaTimebase{rate, type == QStringLiteral("image") ? 1 : 0}),
                timelineWidget_->frameRateConversion());
            // Paused: exactly this frame. Playing: the last one of this video
            // as long as it is recent; a decoder behind is not a missing layer.
            constexpr qint64 RecentUs = 250000;
            picture = mediaFrames_->frame(proxies_->decodePath(request.media), mapping.frameTime.toMicroseconds(),
                                          timelineWidget_->isPlaying() ? RecentUs : 0);
            if (picture) {
                viewerLoad_.add(picture->pictureSize());
            } else {
                composedLacksLayer_ = true;
            }
        } else if (type == QStringLiteral("image")) {
            picture = stillPicture(request.media);
        } else if (type.isEmpty() && !request.isTable()) {
            adoptMedia(request.media);
        }
        pictures[slot] = atViewerResolution(std::move(picture));
    }
    return pictures;
}

SceneFootage MainWindow::sceneFootage(const std::vector<ScenePictureSource>& pictures, const TimelineClip* clip) {
    SceneFootage footage;
    footage.pictures.reserve(pictures.size());
    for (const ScenePictureSource& picture : pictures) {
        const std::vector<EffectMediaRequest>& requests = picture.chain->media();
        std::vector<SceneMedia>& media = footage.pictures.emplace_back(requests.size());
        for (std::size_t slot = requests.size(); slot-- > 0;) {
            if (requests[slot].isRendered()) { // rendered where it is needed
                media[slot].scene = std::make_shared<const SceneFootage>(sceneFootage(requests[slot].worn(), clip));
            } else {
                media[slot].frame = std::move(mediaPictures({requests[slot]}, clip).front());
            }
        }
    }
    return footage;
}

void MainWindow::adoptMedia(const QString& path) {
    if (path.isEmpty() || adoptedMedia_.contains(path)) {
        return;
    }
    adoptedMedia_.insert(path);
    QTimer::singleShot(0, this, [this, path] {
        if (mediaTypes_.contains(path) || !ImageSequence::isOnDisk(path)) {
            return;
        }
        if (mediaTypeForPath(path) == QStringLiteral("image")) {
            const StillImageReader::Picture picture = StillImageReader::read(path);
            if (!picture.ok()) {
                statusBar()->showMessage(tr("Could not read %1: %2").arg(path, picture.error), 6000);
                return;
            }
            addMediaBinItem(path, QStringLiteral("image"));
            registerStill(path, picture);
            setProjectDirty(true);
        } else {
            importMediaPath(path);
        }
        refreshViewersAfterPipelineChange();
    });
}

std::vector<AnalysisRequest> MainWindow::analysesOf(const std::vector<EffectMediaRequest>& requests,
                                                    const TimelineClip* clip) const {
    std::vector<AnalysisRequest> analyses;
    for (const EffectMediaRequest& request : requests) {
        for (const ScenePictureSource& picture : request.worn()) {
            for (AnalysisRequest& nested : analysesOf(picture.chain->media(), clip)) {
                analyses.push_back(std::move(nested));
            }
        }
        if (!request.isAnalysis()) {
            continue;
        }
        if (const std::optional<AnalysisFootage> footage =
                analysisFootage(request.matte ? request.matte->footage : request.plate->footage, clip)) {
            analyses.emplace_back(request, *footage);
        }
    }
    return analyses;
}

std::optional<AnalysisFootage> MainWindow::analysisFootage(QString path, const TimelineClip* clip) const {
    const FrameRate& rate = timelineWidget_->frameRate();
    MediaTimebase timebase{rate, 0};
    if (!path.isEmpty()) {
        timebase = timelineWidget_->mediaTimebases().value(path, timebase);
    } else if (clip) {
        path = QString::fromStdString(clip->sourcePath);
        timebase = {clip->sourceRate, clip->sourceFrameCount};
    }
    const bool video = mediaTypes_.value(path) == QStringLiteral("video");
    const QImage still = video ? QImage() : timelineWidget_->stillMedia().value(path);
    if (!video && still.isNull()) {
        return std::nullopt;
    }
    return AnalysisFootage::of(path, still, timebase, rate, timelineWidget_->frameRateConversion(),
                               colorTransformRequest());
}

void MainWindow::prefetchAnalyses(int timelineFrame, const QSize& picture) {
    constexpr int Ahead = 8;
    aheadAnalyses_.clear();
    if (shownAnalyses_.empty()) {
        return;
    }
    for (int i = 1; i <= Ahead && timelineFrame + i < timelineWidget_->totalFrames(); ++i) {
        const TimelineFrameLayers layers = timelineWidget_->timeline().layersAt(timelineFrame + i);
        if (!layers.primary) {
            break;
        }
        const FrameComposition next = TimelineComposer::composeForViewer(
            layers, timelineFrame + i, timelineWidget_->totalFrames(), processing_.effects, picture, {}, false,
            composerFormat());
        for (AnalysisRequest& request : analysesOf(next.primaryMedia(), layers.primary)) {
            aheadAnalyses_.push_back(std::move(request));
        }
    }
    analyses_->prefetch(aheadAnalyses_);
}

void MainWindow::updateEngineNotice() {
    const bool due = engineLoading_ && !engineNotice_.isActive() &&
                     std::any_of(shownAnalyses_.begin(), shownAnalyses_.end(), [this](const AnalysisRequest& request) {
                         return request.media.isMatte() && !analyses_->isSettled(request);
                     });
    const QString text = due ? tr("Initializing AI engine…") : QString();
    for (auto it = viewportBars_.cbegin(); it != viewportBars_.cend(); ++it) {
        it.key()->setNotice(text);
    }
}

void MainWindow::updateAnalysisWait() {
    const auto settled = [this](const std::vector<AnalysisRequest>& requests) {
        return std::all_of(requests.begin(), requests.end(),
                           [this](const AnalysisRequest& request) { return analyses_->isSettled(request); });
    };
    if (timelineWidget_->isPlaybackHeld()) {
        if (!waitForAnalyses_ || (settled(shownAnalyses_) && settled(aheadAnalyses_))) {
            timelineWidget_->setPlaybackHeld(false);
        }
    } else if (waitForAnalyses_ && timelineWidget_->isPlaying() && !settled(shownAnalyses_)) {
        timelineWidget_->setPlaybackHeld(true);
        statusBar()->showMessage(tr("Playback waits for the analysis …"), 4000);
    }
}

FootageAlpha MainWindow::footageAlpha(const TimelineClip* clip) const {
    return [modes = mediaAlpha_, path = clip ? QString::fromStdString(clip->sourcePath) : QString()](
               const QString& media) -> std::optional<AlphaMode> {
        const auto known = modes.constFind(media.isEmpty() ? path : media);
        return known == modes.cend() ? std::nullopt : std::make_optional(*known);
    };
}

QStringList MainWindow::footageLayers(const TimelineClip* clip) const {
    if (!clip) {
        return {};
    }
    QStringList layers = mediaFacts_.value(QString::fromStdString(clip->sourcePath)).layers;
    if (clip->effects) {
        for (const EffectInstance& node : clip->effects->instances()) {
            if (!node.media.isEmpty()) {
                layers.append(mediaFacts_.value(node.media).layers);
            }
        }
    }
    return layers;
}

void MainWindow::refreshEdgeEffectPanel() {
    if (!edgeEffectPanel_) {
        return;
    }
    EdgeEffectPanel::State state;
    if (const auto effect = timelineWidget_->edgeEffectState(timelineWidget_->selectedEdgeEffect())) {
        state.valid = true;
        state.name = effect->effect.name();
        state.transition = effect->effect.kind == TimelineEffect::Kind::Transition;
        state.style = effect->style;
        state.frames = effect->frames;
        state.maximumFrames = effect->maximumFrames;
        const FrameRate& rate = timelineWidget_->frameRate();
        state.framesPerSecond = static_cast<double>(rate.num) / std::max<std::int64_t>(1, rate.den);
    }
    edgeEffectPanel_->setState(state);
}

void MainWindow::refreshClipInspector(bool onlyTime) {
    if (!clipInspector_) {
        return;
    }
    const ScopedProbe probe(Probe::InspectorShow);
    const TimelineModel& timeline = timelineWidget_->timeline();
    const TimelineClip* clip = timeline.selectedClip();
    if (!clip) {
        clipInspector_->setClip(std::nullopt, std::nullopt, 0, std::nullopt);
        return;
    }
    const QString path = QString::fromStdString(clip->sourcePath);
    const auto valuesOf = [](const TimelineClip& each) {
        return ClipInspector::Values{each.id, each.look, each.retime, each.sourceRate.isValid() && each.sourceFrameCount > 0,
                                     each.fadeInFrames, each.fadeOutFrames, each.colour, each.startFrame, each.sourceStartFrame, each.durationFrames};
    };
    ClipInspector::Clip shown;
    static_cast<ClipInspector::Values&>(shown) = valuesOf(*clip);
    shown.picture = timeline.isVideoClip(*clip);
    shown.name = TimelineWidget::clipName(*clip);
    shown.effects = clip->effects;

    shown.rate = timelineWidget_->frameRate();
    shown.timelineSize = timelineSettings_.resolution;
    shown.facts = mediaFacts_.value(path);
    std::vector<ClipInspector::Values> others;
    std::vector<std::pair<int, AudioTrackMix>> strips;
    const bool sameOthers = onlyTime && timelineWidget_->isPlaying();
    if (!sameOthers && timeline.selection().size() > 1) {
        others.reserve(timeline.selection().size() - 1);
        QSet<int> known{clip->trackId};
        for (const int id : timeline.selection()) {
            const TimelineClip& each = *timeline.clipById(id);
            if (id == clip->id || timeline.isVideoClip(each) != shown.picture) {
                continue;
            }
            others.push_back(valuesOf(each));
            if (!shown.picture && !known.contains(each.trackId)) {
                known.insert(each.trackId);
                strips.emplace_back(each.trackId, processing_.audioMix.track(each.trackId));
            }
        }
    }
    std::optional<ClipInspector::Track> track;
    if (!shown.picture) {
        const TimelineTrack* lane = timeline.trackById(clip->trackId);
        track = ClipInspector::Track{clip->trackId, lane ? QString::fromStdString(lane->name) : QString(),
                                     processing_.audioMix.track(clip->trackId), std::move(strips),
                                     processing_.audioMix.layout(),
                                     timelineWidget_->trackChannels(clip->trackId)};
    }
    clipInspector_->setClip(shown, track, timelineWidget_->playheadFrame(), sameOthers ? std::nullopt : std::optional(std::move(others)));
}

void MainWindow::addCrossDissolveAtPlayhead() {
    // The cut nearest the playhead on the video tracks, checked like a drop
    // from the Effects library (TimelineEffectRules).
    const int playhead = currentTimelineFrame_;
    const TimelineClip* best = nullptr;
    const TimelineModel& timeline = timelineWidget_->timeline();
    for (const TimelineClip& clip : timeline.clips()) {
        if (!timeline.isVideoClip(clip) || !timeline.previousAdjacentClip(clip)) {
            continue;
        }
        if (!best || std::abs(clip.startFrame - playhead) < std::abs(best->startFrame - playhead)) {
            best = &clip;
        }
    }
    if (!best) {
        statusBar()->showMessage(tr("No cut between two adjacent clips for a cross dissolve."),
                                 5000);
        return;
    }
    const TimelineEffectDrop drop = timelineWidget_->applyTimelineEffect(
        {TimelineEffect::Kind::Transition, TransitionKind::CrossDissolve}, best->id,
        ClipEdge::Start);
    statusBar()->showMessage(drop.message, 5000);
    if (drop.allowed()) {
        refreshViewersAfterPipelineChange();
    }
}

void MainWindow::createWorkspacePages() {
    // Edit page: the timeline with all tracks.
    editTimelineHost_ = new QWidget(workspaceArea_);
    editTimelineHost_->setObjectName(QStringLiteral("editPage"));
    auto* editLayout = new QVBoxLayout(editTimelineHost_);
    editLayout->setContentsMargins(0, 0, 0, 0);
    editLayout->addWidget(timelineWidget_);
    timelineTabs_ = createTimelineTabs();
    timelineTabs_->show(book_.names(), book_.open());
    timelineWidget_->setHeader(timelineTabs_);
    timelineWidget_->setCompletesSound(false); // here files are read before they are placed
    workspaceArea_->setPageWidget(WorkspacePage::Edit, editTimelineHost_);
    colorPanel_ = new ColorPanel(workspaceArea_);
    workspaceArea_->setPageWidget(WorkspacePage::Color, colorPanel_);
    effectsPanel_ = new EffectsPanel(workspaceArea_);
    workspaceArea_->setPageWidget(WorkspacePage::Effects, effectsPanel_);
    // Audio: mixer strips and the surround room beside the timeline's own
    // audio tracks (the same timeline widget, moved here and filtered; edits
    // are timeline edits).
    auto* audioPage = new QSplitter(Qt::Horizontal, workspaceArea_);
    audioPage->setObjectName(QStringLiteral("audioPage"));
    mixerPanel_ = new AudioMixerPanel;
    audioPage->addWidget(new ScrollPanel(ScrollPanel::Kind::Panel, mixerPanel_, audioPage));
    // Room, processing and sounds share the middle; each can stand in a window
    // of its own.
    auto* audioTabs = new PopoutTabs(audioPage);
    audioTabs->setObjectName(QStringLiteral("audioTabs"));
    spatialPanel_ = new SpatialPanel;
    processingPanel_ = new ProcessingPanel;
    audioTabs->addPage(new ScrollPanel(ScrollPanel::Kind::Panel, spatialPanel_), tr("Surround"));
    audioTabs->addPage(new ScrollPanel(ScrollPanel::Kind::Panel, processingPanel_), tr("EQ && Dynamics"));
    if (soundLibraryInstalled()) {
        soundBrowser_ = new SoundBrowser;
        audioTabs->addPage(new ScrollPanel(ScrollPanel::Kind::Panel, soundBrowser_), tr("Sounds"));
    }
    audioPage->addWidget(audioTabs);
    audioTimelineHost_ = new QWidget(audioPage);
    audioTimelineHost_->setObjectName(QStringLiteral("audioTimelineHost"));
    auto* audioLayout = new QVBoxLayout(audioTimelineHost_);
    audioLayout->setContentsMargins(0, 0, 0, 0);
    audioPage->addWidget(audioTimelineHost_);
    audioPage->setStretchFactor(0, 3);
    audioPage->setStretchFactor(1, 1);
    audioPage->setStretchFactor(2, 3);
    // To begin with; the splitter keeps the sum it is given in proportion.
    audioPage->setSizes({3000, 2200, 2300});
    workspaceArea_->setPageWidget(WorkspacePage::Audio, audioPage);
    timelineWidget_->setTracksChangedHandler([this] {
        std::vector<AudioMixerPanel::Track> tracks;
        std::vector<std::pair<int, QString>> names;
        for (const TimelineTrack& track : timelineWidget_->timeline().tracks()) {
            if (track.type == TimelineTrackType::Audio) {
                tracks.push_back({track.id, QString::fromStdString(track.name)});
                names.emplace_back(track.id, tracks.back().name);
            }
        }
        mixerPanel_->setTracks(tracks);
        processingPanel_->setTracks(names);
        spatialPanel_->setTracks(std::move(names));
    });

    colorPanel_->setChangedHandler([this](const ColorGrade& grade) { applyScopedGrade(grade); });
    colorPanel_->setCompareHandler([this](const GradeCompare& compare) {
        gradeCompare_ = compare;
        refreshViewersAfterPipelineChange();
    });
    colorPanel_->setToolHandler([this] {
        if (shownKey() != composedKey_) {
            refreshViewersAfterPipelineChange();
        }
        updateMaskOverlay();
    });
    colorPanel_->addHeaderAction(scopesDock_->toggleViewAction());
    effectsPanel_->setChangedHandler([this](const EffectStack& stack) { applyScopedStack(stack); });
    colorPanel_->setTargetHandler([this](int clipId) { setEffectTarget(clipId); });
    effectsPanel_->setTargetHandler([this](int clipId) { setEffectTarget(clipId); });
    effectsPanel_->setSelectionHandler([this](int) { effectNodeSelected(*effectsPanel_); });
    rotoEditor_ = std::make_unique<RotoEditor>(*effectsPanel_, *viewerTools_);
    createPictureTools();
    effectsPanel_->setViewHandler([this](int endpoint) { setNodeViewerNode(endpoint); });
    // Camera Tracker (2D): the analysis runs in the background; its result is
    // written into the clip's graph (keys, cache) and markers.
    trackerPanel_ = new TrackerPanel(effectsPanel_);
    trackerPanel_->hide();
    effectsPanel_->addNodeTools(trackerPanel_);
    TrackingController::Host trackingHost;
    trackingHost.clip = [this](int clipId) {
        return videoClipById(timelineWidget_->timeline(), clipId);
    };
    trackingHost.timelineRate = [this] { return timelineWidget_->frameRate(); };
    trackingHost.conversion = [this] { return timelineWidget_->frameRateConversion(); };
    trackingHost.mediaTimebases = [this] { return timelineWidget_->mediaTimebases(); };
    // As FootageReader shows the clip to the tracker itself: retimed.
    const auto maskFootage = [this](int clipId, const QString& path) {
        const TimelineClip* clip = videoClipById(timelineWidget_->timeline(), clipId);
        std::optional<AnalysisFootage> footage = analysisFootage(path, clip);
        if (footage && path.isEmpty() && clip) {
            footage->reader.retime = clip->retime;
        }
        return footage;
    };
    trackingHost.footage = maskFootage;
    trackingHost.setEffects = [this](int clipId, const EffectStack& stack) { setClipGraph(clipId, stack); };
    trackingHost.setMarkers = [this](int clipId, std::vector<ClipMarker> markers) {
        timelineWidget_->setClipMarkers(clipId, std::move(markers));
    };
    trackingHost.status = [this](const QString& message) {
        statusBar()->showMessage(message, 8000);
    };
    trackingHost.previewChanged = [this] { updateMaskOverlay(); };
    trackingController_ = new TrackingController(trackerPanel_, trackingHost, this);
    planarTrackerPanel_ = new PlanarTrackerPanel(effectsPanel_);
    planarTrackerPanel_->hide();
    effectsPanel_->addNodeTools(planarTrackerPanel_);
    planarTrackingController_ = new PlanarTrackingController(planarTrackerPanel_, std::move(trackingHost), this);
    // Camera Tracker (3D): the same pattern (background analysis, results in
    // the graph and the markers), plus the viewer overlay and Bake.
    cameraTrackerPanel_ = new CameraTrackerPanel(effectsPanel_);
    cameraTrackerPanel_->hide();
    effectsPanel_->addNodeTools(cameraTrackerPanel_);
    CameraTrackingController::Host cameraHost;
    cameraHost.clip = [this](int clipId) { return videoClipById(timelineWidget_->timeline(), clipId); };
    cameraHost.timelineRate = [this] { return timelineWidget_->frameRate(); };
    cameraHost.conversion = [this] { return timelineWidget_->frameRateConversion(); };
    cameraHost.mediaTimebases = [this] { return timelineWidget_->mediaTimebases(); };
    cameraHost.footage = maskFootage;
    cameraHost.pictureAspect = [this] {
        const QSize picture = clipRaster_.isEmpty() ? timelineSettings_.resolution : clipRaster_;
        return picture.isEmpty() ? 16.0F / 9.0F
                                 : static_cast<float>(picture.width()) / static_cast<float>(picture.height());
    };
    cameraHost.setEffects = [this](int clipId, const EffectStack& stack) { setClipGraph(clipId, stack); };
    cameraHost.setMarkers = [this](int clipId, std::vector<ClipMarker> markers) {
        timelineWidget_->setClipMarkers(clipId, std::move(markers));
    };
    cameraHost.status = [this](const QString& message) { statusBar()->showMessage(message, 8000); };
    cameraHost.overlayChanged = [this] { updateMaskOverlay(); };
    cameraTrackingController_ = new CameraTrackingController(cameraTrackerPanel_, std::move(cameraHost), this);
    simulationPanel_ = new SimulationPanel(effectsPanel_);
    simulationPanel_->hide();
    effectsPanel_->addNodeTools(simulationPanel_);
    SimulationController::Host simulationHost;
    simulationHost.timeline = [this]() -> const TimelineModel& { return timelineWidget_->timeline(); };
    simulationHost.format = [this] { return composerFormat(); };
    simulationHost.setText = [this](const SimulationController::Target& target, const QString& text) {
        const TimelineClip* clip = videoClipById(timelineWidget_->timeline(), target.clipId);
        if (clip && clip->effects) {
            EffectStack stack = *clip->effects;
            stack.setText(stack.indexOfNode(target.nodeId), text);
            setClipGraph(target.clipId, stack);
        }
    };
    simulationHost.statesChanged = [this] { showCacheStates(); };
    simulationHost.project = [this] { return exportRequest(); };
    simulationHost.projectKey = [this] { return projectPath_; };
    simulationHost.status = [this](const QString& message) { statusBar()->showMessage(message, 8000); };
    simulationHost.bakesChanged = [this] {
        updateMaskOverlay();
        for (SceneViewport* scene : std::as_const(viewportScenes_)) {
            scene->setSimulations(&sceneFrames_->simulations());
        }
        if (nodeViewer_) {
            nodeViewer_->scene()->setSimulations(&sceneFrames_->simulations());
        }
        refreshViewersAfterPipelineChange();
    };
    simulationController_ = new SimulationController(simulationPanel_, SimulationStore::shared(), std::move(simulationHost), this);
    // Keyframe jumps: a source frame of the edited clip -> the playhead.
    effectsPanel_->setJumpHandler([this](qint64 sourceFrame) { seekToSource(sourceFrame); });
    colorPanel_->setSeekHandler([this](std::int64_t sourceFrame) { seekToSource(sourceFrame); });
    const auto applyMix = [this](const AudioMix& mix) {
        TimelineProcessing processing = processing_;
        processing.audioMix = mix;
        setTimelineProcessing(processing, false);
    };
    mixerPanel_->setChangedHandler(applyMix);
    spatialPanel_->setChangedHandler([this, applyMix](const AudioMix& mix) {
        applyMix(mix);
        timelineWidget_->scrubAudio(); // standing still, a move is heard and measured as well
    });
    timelineWidget_->setMixChangedHandler(applyMix);
    processingPanel_->setChangedHandler(applyMix);
    processingPanel_->setAuditionHandler([this](int target, int band) { timelineMixer_->auditionBand(target, band); });
    spatialPanel_->setSpeakerStatesHandler([this](const SpeakerStates& states) {
        timelineMixer_->setSilentSpeakers(states.silent());
        mixerPanel_->setSpeakerStates(states);
    });
    mixerPanel_->setSpeakerStatesHandler([this](const SpeakerStates& states) { spatialPanel_->setSpeakerStates(states); });
    if (soundBrowser_) {
        soundBrowser_->setPreviewHandler([this] {
            timelineWidget_->pausePlayback();
            sourceMonitor_->releaseOutput();
        });
    }
    timelineWidget_->setTrackActivatedHandler([this](int trackId) {
        spatialPanel_->selectTrack(trackId);
        processingPanel_->selectTrack(trackId);
    });
    spatialPanel_->setSeekHandler([this](int frame) { timelineWidget_->seekToFrame(frame); });
    mixerPanel_->setExportHandler([this] { exportAudio(); });
    // Headphones or speakers and the device: settings of the machine, not of
    // the project.
    AudioMixer::Monitoring monitoring;
    monitoring.hrtfFile = QSettings().value(QStringLiteral("audio/hrtf")).toString();
    monitoring.output.device = {QSettings().value(QStringLiteral("audio/outputId")).toString(),
                                QSettings().value(QStringLiteral("audio/outputName")).toString()};
    for (const QVariant& each : QSettings().value(QStringLiteral("audio/outputRouting")).toList()) {
        monitoring.output.routing.push_back(std::max(-1, each.toInt()));
    }
    // Headphones or speakers is said for each device. Until then one with two
    // channels has headphones: their downmix cannot tell behind from in front.
    const QString modesKey = QStringLiteral("audio/monitorModes");
    const QString headphones = QStringLiteral("headphones");
    QSettings().remove(QStringLiteral("audio/headphones")); // of versions before
    if (const QVariant on = QSettings().value(QStringLiteral("audio/headphonesOn")); on.isValid()) {
        QVariantMap modes = QSettings().value(modesKey).toMap();
        modes.insert(on.toString(), headphones);
        QSettings().setValue(modesKey, modes);
        QSettings().remove(QStringLiteral("audio/headphonesOn"));
    }
    const auto modeOf = [this, modesKey, headphones](const QString& device) {
        const QVariantMap modes = QSettings().value(modesKey).toMap();
        const bool two = device.isEmpty() ? QMediaDevices::defaultAudioOutput().preferredFormat().channelCount() <= 2
                                          : timelineMixer_->directOutputs(device).size() <= 2;
        return (modes.contains(device) ? modes.value(device).toString() == headphones : two)
            ? AudioMixer::MonitorMode::Binaural : AudioMixer::MonitorMode::Downmix;
    };
    monitoring.mode = modeOf(monitoring.output.device.id);
    mixerPanel_->setModeOf(modeOf);
    mixerPanel_->setMonitoring(monitoring);
    setMonitoring(monitoring);
    mixerPanel_->setMonitoringHandler([this, modeOf, modesKey, headphones](const AudioMixer::Monitoring& chosen) {
        setMonitoring(chosen);
        const std::vector<int>& routing = chosen.output.routing;
        QSettings settings;
        if (chosen.mode != modeOf(chosen.output.device.id)) {
            QVariantMap modes = settings.value(modesKey).toMap();
            modes.insert(chosen.output.device.id, chosen.mode == AudioMixer::MonitorMode::Binaural
                                                      ? headphones : QStringLiteral("speakers"));
            settings.setValue(modesKey, modes);
        }
        settings.setValue(QStringLiteral("audio/hrtf"), chosen.hrtfFile);
        settings.setValue(QStringLiteral("audio/outputId"), chosen.output.device.id);
        settings.setValue(QStringLiteral("audio/outputName"), chosen.output.device.name);
        settings.setValue(QStringLiteral("audio/outputRouting"),
                          QVariant::fromValue(QVariantList(routing.begin(), routing.end())));
    });
    spatialPanel_->setHeadphonesHandler([this](bool on) {
        mixerPanel_->chooseMonitorMode(on ? AudioMixer::MonitorMode::Binaural : AudioMixer::MonitorMode::Downmix);
    });
    mixerPanel_->setOutputLists([this] { return timelineMixer_->directDevices(); },
                                [this](const QString& device) { return timelineMixer_->directOutputs(device); });
    mixerPanel_->setLoudnessResetHandler([this] { timelineMixer_->resetLoudness(); });

    pageBar_ = new PageBar(this);
    pageBar_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    pageBar_->setPageHandler([this](WorkspacePage page) { showWorkspacePage(page); });
    pageBar_->setTransportHandlers([this] { timelineWidget_->togglePlayback(); },
                                   [this] { timelineWidget_->stopAndReset(); }, [this] { toggleRecording(); });
    auto* pageToolBar = new QToolBar(tr("Pages"), this);
    pageToolBar->setObjectName(QStringLiteral("pageToolBar"));
    pageToolBar->setMovable(false);
    pageToolBar->setFloatable(false);
    pageToolBar->toggleViewAction()->setVisible(false);
    pageToolBar->addWidget(pageBar_);
    addToolBar(Qt::BottomToolBarArea, pageToolBar);

    workspaceTimer_ = new QTimer(this);
    RecordController::Host recording;
    // Beside the project; before it has a place, where the system keeps sound.
    recording.folder = [this] {
        return projectPath_.isEmpty()
            ? QDir(QStandardPaths::writableLocation(QStandardPaths::MusicLocation)).filePath(QStringLiteral("Yosu Recordings"))
            : QFileInfo(projectPath_).absoluteDir().filePath(QStringLiteral("Audio"));
    };
    recording.import = [this](const QString& path) { return importMediaPaths({path}); };
    recording.status = [this](const QString& message) { statusBar()->showMessage(message, 8000); };
    recording_ = new RecordController(timelineWidget_, timelineMixer_, std::move(recording));
    recording_->setParent(this);
    workspaceTimer_->setInterval(33);
    connect(workspaceTimer_, &QTimer::timeout, this, [this] {
        pageBar_->setPlaying(timelineWidget_->isPlaying());
        const AudioMixer::Levels levels = timelineMixer_->takeLevels();
        timelineWidget_->showChannelLevels(levels.channels);
        pageBar_->setRecording(recording_->isActive());
        timelineMixer_->setWatchedTracks(timelineWidget_->outputTracks());
        laneBins_.clear();
        for (LaneBin bin; timelineMixer_->popLaneBin(&bin);) {
            laneBins_.push_back(bin);
        }
        timelineWidget_->showOutputs(laneBins_, timelineMixer_->sampleRate());
        if (workspaceArea_->currentPage() == WorkspacePage::Audio) {
            mixerPanel_->setLevels(levels);
        }
        // These two may be in a window of their own.
        if (spatialPanel_->isVisible()) {
            spatialPanel_->setSources(levels.sources);
            spatialPanel_->setSpeakerLevels(levels.master);
        }
        const bool analysed = processingPanel_->isVisible();
        timelineMixer_->setAnalysed(analysed ? processingPanel_->target() : AudioMixer::Nothing);
        if (analysed) {
            processingPanel_->setLevels(levels);
            std::array<float, 8192> heard; // four times what 33 ms bring
            const std::size_t count = timelineMixer_->readAnalysed(heard.data(), heard.size());
            processingPanel_->addSamples(heard.data(), static_cast<int>(count), timelineMixer_->sampleRate());
        }
    });
    workspaceTimer_->start();
}

void MainWindow::setEffectTarget(int pinnedClipId) {
    pinnedClipId_ = pinnedClipId;
    refreshEffectPanels();
}

const TimelineClip* MainWindow::scopedClip() const {
    const TimelineModel& timeline = timelineWidget_->timeline();
    // An explicitly chosen clip wins; otherwise the clip the viewer shows
    // at the playhead (the top of the stack).
    if (const TimelineClip* pinned = videoClipById(timeline, pinnedClipId_)) {
        return pinned;
    }
    return timeline.topVideoClipAt(timeline.playheadFrame());
}

bool MainWindow::viewerSimplified() const {
    // The 2D picture is one per frame for every viewport: the main
    // viewport's render type decides.
    const ViewportModeBar* bar = viewportBars_.value(imageViewer_);
    return bar && bar->view() == ViewportModeBar::View::View2D &&
           bar->renderType() == ViewportModeBar::RenderType::Simplified;
}

GradeCompare MainWindow::viewerGradeCompare() const {
    return workspaceArea_ && workspaceArea_->currentPage() == WorkspacePage::Color
        ? gradeCompare_
        : GradeCompare();
}

std::pair<int, int> MainWindow::shownKey() const {
    const bool shown = workspaceArea_ && workspaceArea_->currentPage() == WorkspacePage::Color && colorPanel_->showsKey();
    return shown ? std::pair(scopedClipId_, colorPanel_->stage()) : std::pair(-1, -1);
}

void MainWindow::seekToSource(std::int64_t sourceFrame) {
    if (const TimelineClip* clip = scopedClip()) {
        const std::int64_t frame = clip->startFrame + (sourceFrame - clip->sourceStartFrame);
        timelineWidget_->seekToFrame(static_cast<int>(std::clamp<std::int64_t>(frame, clip->startFrame, clip->endFrame() - 1)));
    }
}

GradeMoment MainWindow::gradeMoment(const TimelineClip* clip) const {
    GradeMoment moment;
    moment.linear = ColorManagement::instance().working(colorTransformRequest()).linear;
    if (!clip) {
        return moment;
    }
    moment.sourceFrame = TimelineComposer::clipContext(*clip, timelineWidget_->playheadFrame()).sourceFrame;
    moment.firstFrame = clip->sourceStartFrame;
    moment.frameCount = clip->durationFrames;
    if (clip->effects) {
        for (const EffectInstance& node : clip->effects->instances()) {
            if (TrackerResults::isTracker(node) || PlanarTrackingController::isPlanarTracker(node)) {
                moment.trackers.emplace_back(
                    node.nodeId, tr("%1 #%2").arg(EffectCatalog::instance().find(node.effectId)->name()).arg(node.nodeId));
            }
        }
    }
    return moment;
}

ClipTargets MainWindow::currentEffectTargets() const {
    ClipTargets targets;
    const TimelineModel& timeline = timelineWidget_->timeline();
    for (const TimelineClip* clip : timeline.videoStackAt(timeline.playheadFrame())) {
        targets.atPlayhead.push_back({clip->id, clipTargetLabel(timeline, *clip)});
    }
    if (const TimelineClip* pinned = videoClipById(timeline, pinnedClipId_)) {
        targets.pinnedClipId = pinned->id;
        targets.pinnedLabel = clipTargetLabel(timeline, *pinned);
    }
    if (const TimelineClip* clip = scopedClip()) {
        targets.currentClipId = clip->id;
        targets.description = tr("frames %1–%2, effects of this clip only")
                                  .arg(clip->startFrame)
                                  .arg(clip->endFrame() - 1);
    } else {
        targets.description = tr("no video clip at the playhead");
    }
    return targets;
}

void MainWindow::refreshEffectPanels() {
    const ScopedProbe probe(Probe::EffectPanels);
    if (pinnedClipId_ >= 0 && !videoClipById(timelineWidget_->timeline(), pinnedClipId_)) {
        pinnedClipId_ = -1; // the pinned clip is gone: follow the playhead again
    }
    const TimelineClip* clip = scopedClip();
    scopedClipId_ = clip ? clip->id : -1;
    effectTargets_ = currentEffectTargets();
    const EffectStack stack = clip && clip->effects ? *clip->effects : EffectStack();
    colorPanel_->setTargets(effectTargets_);
    effectsPanel_->setTargets(effectTargets_);
    colorPanel_->setGrade(clip && clip->grade ? *clip->grade : ColorGrade(), gradeMoment(clip));
    const QSize picture = clipRaster_.isEmpty() ? timelineSettings_.resolution : clipRaster_;
    const FrameRate rate = composerFormat().rate;
    effectsPanel_->setFormat(rate, picture);
    const QStringList layers = footageLayers(clip);
    effectsPanel_->setFootageAlpha(footageAlpha(clip));
    effectsPanel_->setFootageLayers(layers);
    effectsPanel_->setStack(stack);
    // Keys are set and shown at the clip's source frame under the playhead.
    // The key time line spans the clip: its in-point and its length.
    effectsPanel_->setClipRange(clip ? clip->sourceStartFrame : 0, clip ? clip->durationFrames : 0);
    effectsPanel_->setTime(clip ? TimelineComposer::clipContext(*clip, timelineWidget_->playheadFrame())
                                      .sourceFrame
                                : 0);
    if (compositionWindow_) {
        EffectsPanel* panel = compositionWindow_->panel();
        panel->setTargets(effectTargets_);
        panel->setFormat(rate, picture);
        panel->setFootageAlpha(footageAlpha(clip));
        panel->setFootageLayers(layers);
        panel->setStack(stack);
        panel->setClipRange(clip ? clip->sourceStartFrame : 0, clip ? clip->durationFrames : 0);
        panel->setTime(effectsPanel_->time());
        compositionWindow_->setClipName(
            clip ? TimelineWidget::clipName(*clip) : QString());
    }
    updateMaskOverlay();
    // The 2D / 3D switch follows the edited graph (playhead, pin, edits).
    updateSceneViews();
}


EffectsPanel* MainWindow::activeEffectsPanel() const {
    const bool composition =
        compositionWindow_ && compositionWindow_->isVisible() && compositionWindow_->isActiveWindow();
    return composition ? compositionWindow_->panel() : effectsPanel_;
}

EffectNodeGraph* MainWindow::activeGraph() const { return activeEffectsPanel()->graph(); }

void MainWindow::openComposition() {
    if (!compositionWindow_) {
        compositionWindow_ = new CompositionWindow(this);
        shortcutManager_->addWindow(compositionWindow_);
        EffectsPanel* panel = compositionWindow_->panel();
        // One graph, one Media Out: edits go to the scoped clip exactly as
        // from the Effects page, and both panels are refreshed from it.
        panel->setChangedHandler([this](const EffectStack& stack) { applyScopedStack(stack); });
        panel->setTargetHandler([this](int clipId) { setEffectTarget(clipId); });
        panel->setSelectionHandler([this, panel](int) { effectNodeSelected(*panel); });
        // Same graph: "View in Node Viewer" there opens the Effects page,
        // the only page with the Node Viewer.
        panel->setViewHandler([this](int endpoint) {
            showWorkspacePage(WorkspacePage::Effects);
            setNodeViewerNode(endpoint);
        });
        panel->setJumpHandler([this](qint64 sourceFrame) { seekToSource(sourceFrame); });
    }
    refreshEffectPanels();
    compositionWindow_->open();
}

void MainWindow::applyScopedStack(const EffectStack& stack) {
    const TimelineClip* clip = scopedClip();
    if (!clip) {
        statusBar()->showMessage(tr("Move the playhead onto a video clip first."), 4000);
        refreshEffectPanels();
        return;
    }
    setClipGraph(clip->id, stack);
}

void MainWindow::setClipGraph(int clipId, const EffectStack& graph) {
    const TimelineClip* clip = videoClipById(timelineWidget_->timeline(), clipId);
    if (!clip) {
        return;
    }
    timelineWidget_->setClipEffects(clipId, graph.isDefault() ? nullptr : std::make_shared<const EffectStack>(graph));
}

void MainWindow::stepHistory(bool forward) {
    forward ? timelineWidget_->redo() : timelineWidget_->undo();
    refreshEffectPanels();
    refreshViewersAfterPipelineChange();
}

void MainWindow::applyScopedGrade(const ColorGrade& grade) {
    const TimelineClip* clip = scopedClip();
    if (!clip) {
        statusBar()->showMessage(tr("Move the playhead onto a video clip first."), 4000);
        refreshEffectPanels();
        return;
    }
    // A neutral grade is stored as none: nothing to save, nothing to run.
    timelineWidget_->setClipGrade(
        clip->id, grade == ColorGrade() ? nullptr : std::make_shared<const ColorGrade>(grade));
}

void MainWindow::showWorkspacePage(WorkspacePage page) {
    // The timeline widget lives on the Edit page (all tracks) or, filtered
    // to its audio tracks, on the Audio page.
    QWidget* host = page == WorkspacePage::Audio ? audioTimelineHost_ : editTimelineHost_;
    if (host && timelineWidget_->parentWidget() != host) {
        host->layout()->addWidget(timelineWidget_);
        timelineWidget_->show();
    }
    timelineWidget_->setTrackFilter(page == WorkspacePage::Audio
                                        ? std::optional<TimelineTrackType>(TimelineTrackType::Audio)
                                        : std::nullopt);
    const GradeCompare shownCompare = viewerGradeCompare();
    workspaceArea_->showPage(page);
    if (viewerGradeCompare() != shownCompare || shownKey() != composedKey_) {
        refreshViewersAfterPipelineChange(); // the comparison or the key ends / resumes
    }
    pageBar_->setCurrentPage(page);
    timelineDock_->setWindowTitle(workspacePageName(page));
    // Two viewports only on the Effects page: the Node Viewer joins there.
    nodeViewer_->setVisible(page == WorkspacePage::Effects);
    updateSourceMonitorVisibility();
    updateNodeViewer();
    updateMaskOverlay(); // the handles belong to the Effects page
    timelineDock_->show();
    timelineDock_->raise();
}

QImage MainWindow::applyColorPipeline(const QImage& image, const ColorTransformRequest& request,
                                      QString* error) const {
    const ColorManagement& color = ColorManagement::instance();
    // CPU path only without Vulkan: the reference of the GPU kernels.
    const EffectChain effects =
        workingEffects_.chain({currentTimelineFrame_, timelineWidget_->totalFrames()});
    if (effects.isEmpty()) {
        return color.apply(image, request, error);
    }
    const QImage working = effects.applyReference(color.toWorking(image, request, error));
    // Same output depth as apply(): 16-bit and float sources stay deep.
    return color.toOutput(working, request, image.depth() > 32, error);
}

ColorTransformRequest MainWindow::colorTransformRequest() const {
    ColorTransformRequest request;
    request.inputColorSpace = timelineSettings_.inputColorSpace;
    request.workingColorSpace = timelineSettings_.workingColorSpace;
    request.display = timelineSettings_.display;
    request.view = timelineSettings_.view;
    request.floatPrecision = timelineSettings_.bitDepth != TimelineBitDepth::UInt8;
    request.limit = timelineSettings_.signalLimit;
    return request;
}

QImage MainWindow::cpuVideoFrameColor(const QImage& image) const {
    // Per-frame CPU path: 8-bit processing keeps it affordable.
    ColorTransformRequest request = colorTransformRequest();
    request.floatPrecision = false;
    return applyColorPipeline(image, request, nullptr);
}

QImage MainWindow::colorManagedImage(const QImage& image) const {
    if (image.isNull()) {
        return image;
    }
    // Timeline playback over stills asks for the same image every frame.
    if (colorCacheSourceKey_ == image.cacheKey() && !colorCacheImage_.isNull()) {
        return colorCacheImage_;
    }
    QString error;
    ColorTransformRequest request = colorTransformRequest();
    if (image.format() == QImage::Format_RGBA32FPx4) {
        request.inputColorSpace = request.workingColorSpace; // EXR: scene-linear
    }
    QImage result = applyColorPipeline(image, request, &error);
    if (!error.isEmpty() && ColorManagement::instance().isOcioAvailable()) {
        statusBar()->showMessage(tr("Color management failed: %1").arg(error), 8000);
    }
    colorCacheSourceKey_ = image.cacheKey();
    colorCacheImage_ = result;
    return result;
}

void MainWindow::setViewerImage(const QImage& image) {
    // With a Vulkan device stills take the video path: packed RGBA through
    // the upload worker, colour management and effects as compute passes.
    if (frameUploader_ && !image.isNull()) {
        if (!stillFrame_ || stillFrameKey_ != image.cacheKey()) {
            stillFrame_ = VideoFrameDescriptor::fromImage(image);
            stillFrameKey_ = image.cacheKey();
        }
        if (stillFrame_ && setViewerVideoFrame(*stillFrame_, nullptr)) {
            currentViewerShowsVideo_ = false;
            currentViewerSourceImage_ = image;
            return;
        }
    }
    stillFrame_.reset();
    stillFrameKey_ = 0;
    currentViewerSourceImage_ = image;
    // Media input -> working space -> display/view (OpenColorIO).
    const QImage displayImage = colorManagedImage(image);
    currentViewerImage_ = displayImage;
    currentViewerShowsVideo_ = false;
    currentVideoFrame_.reset();
    sendToVideoOutput();
    for (ImageViewer* viewer : viewportViewers_) {
        if (!viewportFollowsCurrent_.value(viewer, true) ||
            (viewer == imageViewer_ && trimPictures_->isActive())) {
            continue;
        }
        viewer->setImage(displayImage);
        viewer->setLoading(false);
    }
    currentViewerLoading_ = false;
    updateNodeViewer();
}

bool MainWindow::setViewerVideoFrame(const VideoFrameDescriptor& frame, QString* notice) {
    currentFrameIsStill_ = stillFrame_ && &frame == stillFrame_.get();
    currentRawSource_ = currentFrameIsStill_ ? QString() : videoPreview_->path();
    currentRawVideoFrame_ = atViewerResolution(std::make_shared<const VideoFrameDescriptor>(frame));
    // Effects of exactly this frame (its own timestamp, not the playhead).
    const bool adopted = adoptComposed(withTimelineProcessing(*currentRawVideoFrame_, currentFrameIsStill_));
    currentViewerShowsVideo_ = true;
    currentViewerImage_ = {};
    currentViewerSourceImage_ = {};
    if (!adopted) {
        return true; // composed again when its layers are there
    }
    sendToVideoOutput();
    bool centralViewerAccepted = true;
    if (notice) {
        notice->clear();
    }
    for (ImageViewer* viewer : viewportViewers_) {
        if (!viewer->isVisible() || !viewportFollowsCurrent_.value(viewer, true) ||
            (viewer == imageViewer_ && trimPictures_->isActive())) {
            continue;
        }
        QString viewerNotice;
        const bool accepted = viewer->setVideoFrame(currentVideoFrame_, &viewerNotice);
        if (viewer == imageViewer_) {
            centralViewerAccepted = accepted;
        }
        if (notice && notice->isEmpty() && !viewerNotice.isEmpty()) {
            *notice = viewerNotice;
        }
    }
    if (centralViewerAccepted) {
        setViewersLoading(false);
    }
    updateNodeViewer();
    return centralViewerAccepted;
}

void MainWindow::setViewersLoading(bool loading) {
    currentViewerLoading_ = loading;
    for (ImageViewer* viewer : viewportViewers_) {
        if (viewer->isVisible() &&
            viewportFollowsCurrent_.value(viewer, true)) {
            viewer->setLoading(loading);
        }
    }
}

void MainWindow::createPanels() {
    assetList_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    assetList_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(assetList_, &QWidget::customContextMenuRequested, this,
            [this](const QPoint& position) { showMediaBinMenu(position); });
    assetList_->setAlternatingRowColors(true);
    assetList_->setDragEnabled(true);
    assetList_->setDragDropMode(QAbstractItemView::DragOnly);
    assetList_->setDefaultDropAction(Qt::CopyAction);
    connect(assetList_, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem* current, QListWidgetItem*) {
        if (!current) {
            updateInspector(QString(), QString(), 0, 0);
            return;
        }
        updateInspectorForMedia(current->data(Qt::UserRole).toString(),
                                current->data(Qt::UserRole + 1).toString());
    });
    connect(assetList_, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        openInSourceMonitor(item->data(Qt::UserRole).toString());
    });
    // Left panel: a side menu (Media bin, Effects) like the bottom page bar.
    // The dock keeps its object name for saved layouts; its title follows
    // the page.
    auto* leftPanel = new LeftPanel(this);
    auto* timelineEffectsLibrary = new TimelineEffectsLibrary(leftPanel);
    timelineEffectsLibrary->setOpenHandler([this](const QString& toolId) {
        if (toolId == QLatin1String(TimelineEffectsLibrary::ToolComposition)) {
            openComposition();
        }
    });
    leftPanel->addPage(LeftPanel::Page::Media, QStringLiteral(":/workspace/page-media.svg"),
                       tr("Media"), assetList_);
    leftPanel->addPage(LeftPanel::Page::Effects, QStringLiteral(":/workspace/page-effects.svg"),
                       tr("Effects"), timelineEffectsLibrary);
    QDockWidget* leftDock = createDock(leftPanel->pageName(LeftPanel::Page::Media),
                                       QStringLiteral("projectDock"),
                                       new ScrollPanel(ScrollPanel::Kind::Panel, leftPanel), this,
                                       Qt::LeftDockWidgetArea);
    leftPanel->setPageHandler(
        [leftDock](LeftPanel::Page, const QString& name) { leftDock->setWindowTitle(name); });

    auto* inspector = new QWidget(this);
    auto* inspectorLayout = new QVBoxLayout(inspector);
    auto* fileNameLabel = new QLabel(tr("File"), inspector);
    auto* resolutionLabel = new QLabel(tr("Resolution"), inspector);
    auto* formatLabel = new QLabel(tr("Format"), inspector);
    inspectorLayout->addWidget(fileNameLabel);
    inspectorLayout->addWidget(fileNameValue_);
    inspectorLayout->addSpacing(12);
    inspectorLayout->addWidget(resolutionLabel);
    inspectorLayout->addWidget(resolutionValue_);
    inspectorLayout->addSpacing(12);
    inspectorLayout->addWidget(formatLabel);
    inspectorLayout->addWidget(formatValue_);
    clipInspector_ = new ClipInspector(inspector);
    inspectorLayout->addSpacing(18);
    inspectorLayout->addWidget(clipInspector_);
    clipInspector_->setHandlers(
        {[this](const auto& looks) { timelineWidget_->setClipLooks(looks); },
         [this](int id, const EffectStack& effects) { setClipGraph(id, effects); },
         [this](const auto& retimes) { timelineWidget_->setClipRetimes(retimes); },
         [this](const auto& fades) {
             TimelineWidget::PerClip<TimelineWidget::FadeFrames> frames;
             for (const auto& [id, fade] : fades) {
                 frames.emplace_back(id, TimelineWidget::FadeFrames{fade.first, fade.second});
             }
             timelineWidget_->setClipFadeFrames(frames);
         },
         [this](const auto& strips) {
             TimelineProcessing processing = processing_;
             for (const auto& [trackId, strip] : strips) {
                 processing.audioMix.setTrack(trackId, strip);
             }
             setTimelineProcessing(processing, false);
         },
         [this](int colour) { timelineWidget_->setSelectionColour(colour); }});
    timelineWidget_->setClipSelectionHandler([this] { refreshClipInspector(); });
    // The fade or transition selected on the timeline (click on it).
    inspectorLayout->addSpacing(18);
    edgeEffectPanel_ = new EdgeEffectPanel(inspector);
    inspectorLayout->addWidget(edgeEffectPanel_);
    edgeEffectPanel_->setHandlers(
        {[this](const TransitionStyle& style, int frames) {
             timelineWidget_->setEdgeEffect(timelineWidget_->selectedEdgeEffect(), style, frames);
             refreshEdgeEffectPanel(); // clamped length
         },
         [this] {
             // A transition sits at the start edge of its incoming clip.
             const TimelineWidget::EdgeEffectSelection selection =
                 timelineWidget_->selectedEdgeEffect();
             timelineWidget_->removeEdgeEffect(selection.clipId, selection.edge);
         }});
    timelineWidget_->setEdgeEffectSelectionHandler([this] {
        refreshEdgeEffectPanel();
        // Live preview while a transition border or the Inspector changes it.
        if (!timelineWidget_->isPlaying()) {
            refreshViewersAfterPipelineChange();
        }
    });
    inspectorLayout->addStretch();
    auto* inspectorDock = createDock(tr("Inspector"), QStringLiteral("inspectorDock"),
                                     new ScrollPanel(ScrollPanel::Kind::Panel, inspector), this,
                                     Qt::RightDockWidgetArea);

    // Bottom area: the widget of the page chosen in the page bar (Edit =
    // timeline). The object name stays for saved layouts.
    workspaceArea_ = new WorkspaceArea(this);
    auto* timelineDock = createDock(workspacePageName(WorkspacePage::Edit),
                                    QStringLiteral("timelineDock"), workspaceArea_, this,
                                    Qt::BottomDockWidgetArea);
    timelineDock->setAllowedAreas(Qt::BottomDockWidgetArea);
    timelineDock->setFeatures(QDockWidget::DockWidgetMovable |
                              QDockWidget::DockWidgetFloatable |
                              QDockWidget::DockWidgetClosable);
    timelineDock_ = timelineDock;

    inspectorDock->raise();


    // Scopes of the viewer picture; hidden until opened (Color page, Window menu).
    scopesPanel_ = new ScopesPanel(this);
    ScopesPanel::Host scopes;
    scopes.picture = [this](int maxWidth) { return imageViewer_->snapshot(maxWidth); };
    scopes.measure = [this](const ScopeRequest& request) { return imageViewer_->measureScopes(request); };
    scopes.signal = [this](bool working) {
        const ColorManagement& color = ColorManagement::instance();
        return working ? color.workingSignal(colorTransformRequest()) : color.outputSignal(colorTransformRequest());
    };
    scopes.setLimit = [this](SignalLimit limit) { setSignalLimit(limit); };
    scopes.stillLabel = [this] {
        const TimelineClip* clip = scopedClip();
        const QString frame = tr("frame %1").arg(timelineWidget_->playheadFrame());
        return clip ? QStringLiteral("%1 · %2")
                          .arg(TimelineWidget::clipName(*clip),
                               frame)
                    : frame;
    };
    scopesPanel_->setHost(std::move(scopes));
    scopesDock_ = createDock(tr("Scopes"), QStringLiteral("scopesDock"),
                             new ScrollPanel(ScrollPanel::Kind::Panel, scopesPanel_), this,
                             Qt::RightDockWidgetArea);
    scopesDock_->toggleViewAction()->setObjectName(QStringLiteral("scopesAction"));
    scopesDock_->toggleViewAction()->setToolTip(tr("Waveform, parade, histogram, vectorscope, chromaticity and stills"));
    scopesDock_->hide();

    CaptionPanel::Host captions;
    captions.track = [this]() -> const CaptionTrack& { return timelineWidget_->captions(); };
    captions.set = [this](CaptionTrack track, const QString& edit, bool merges) { timelineWidget_->setCaptions(std::move(track), edit, merges); };
    captions.selected = [this] { return timelineWidget_->selectedCaption(); };
    captions.select = [this](int index) { timelineWidget_->selectCaption(index); };
    captions.playhead = [this] { return timelineWidget_->playheadFrame(); };
    captions.seek = [this](int frame) { timelineWidget_->seekToFrame(frame); };
    captions.timecode = [this] { return timelineWidget_->timeline().timecode(); };
    captionPanel_ = new CaptionPanel(std::move(captions), this);
    auto* captionDock = createDock(tr("Captions"), QStringLiteral("captionDock"),
                                   new ScrollPanel(ScrollPanel::Kind::Panel, captionPanel_), this, Qt::RightDockWidgetArea);
    captionDock->toggleViewAction()->setObjectName(QStringLiteral("captionsAction"));
    captionDock->hide();
    timelineWidget_->setCaptionHandlers({[this] { captionPanel_->refresh(); },
                                         [this, captionDock] {
                                             captionDock->show();
                                             captionDock->raise();
                                             captionPanel_->focusText();
                                         }});
    createWorkspacePages();

    setDockNestingEnabled(true);
    setCorner(Qt::BottomLeftCorner, Qt::BottomDockWidgetArea);
    setCorner(Qt::BottomRightCorner, Qt::BottomDockWidgetArea);
    resizeDocks({timelineDock}, {550}, Qt::Vertical);
}

void MainWindow::openImagePath(const QString& path, QString* why) {
    const StillImageReader::Picture picture = StillImageReader::read(path);
    if (!picture.ok()) {
        const QString reason = tr("Could not read the selected image:\n%1\n\n%2").arg(path, picture.error);
        if (why) {
            *why = reason;
        } else {
            QMessageBox::warning(this, tr("Unable to Open Image"), reason);
        }
        return;
    }
    const QImage& image = picture.image;

    const QFileInfo fileInfo(path);
    updateInspector(fileInfo.fileName(), picture.format, image.width(), image.height());

    const bool isNewItem = addMediaBinItem(path, QStringLiteral("image"));
    setViewerImage(image);
    registerStill(path, picture);
    if (!loadingProject_ && isNewItem) {
        setProjectDirty(true);
    }
}

void MainWindow::registerStill(const QString& path, const StillImageReader::Picture& picture) {
    partnerStills_.remove(path); // the file may have changed
    MediaFacts facts;
    facts.identity.bytes = QFileInfo(path).size();
    facts.picture = PictureShape::inFile(picture.image.size(), picture.display);
    facts.codec = picture.format;
    facts.colour = picture.image.format() == QImage::Format_RGBA32FPx4 ? tr("Scene-linear") : tr("sRGB");
    mediaFacts_.insert(path, facts);
    timelineWidget_->registerImageMedia(path, picture.image, StillImageReader::isTransparent(picture.image), facts.picture);
}

bool MainWindow::addMediaBinItem(const QString& path, const QString& mediaType) {
    int itemIndex = mediaTypes_.contains(path) ? static_cast<int>(assetPaths_.indexOf(path)) : -1;

    const bool isNewItem = itemIndex < 0;
    if (itemIndex < 0) {
        assetPaths_.append(path);
        auto* item = new QListWidgetItem(MediaAddress::displayName(path), assetList_);
        item->setData(Qt::UserRole, path);
        itemIndex = assetPaths_.size() - 1;
    }
    assetList_->item(itemIndex)->setData(Qt::UserRole + 1, mediaType);
    mediaTypes_.insert(path, mediaType);
    if (mediaType == QStringLiteral("image")) {
        // PNG is straight by its specification; EXR is converted by the reader.
        mediaAlpha_.insert(path, AlphaMode::Straight);
    }
    assetList_->setCurrentRow(itemIndex);
    return isNewItem;
}

void MainWindow::updateInspector(const QString& fileName, const QString& format,
                                 int width, int height) {
    fileNameValue_->setText(fileName);
    resolutionValue_->setText(width > 0 && height > 0
        ? tr("%1 × %2").arg(width).arg(height) : QStringLiteral("—"));
    formatValue_->setText(format.isEmpty() ? QStringLiteral("—") : format);
}

void MainWindow::updateInspectorForMedia(const QString& path,
                                        const QString& mediaType) {
    QString format = QFileInfo(MediaAddress::parse(path).path).suffix().toUpper();
    QSize dimensions = mediaFacts_.value(path).picture.size;
    if (mediaType == QStringLiteral("image")) {
        dimensions = StillImageReader::probe(path, &format);
    }
    updateInspector(MediaAddress::displayName(path), format, dimensions.width(), dimensions.height());
}

QString MainWindow::importMediaPaths(const QStringList& paths) {
    QString last;
    for (const QString& path : ImageSequence::grouped(paths)) {
        last = importMediaPath(path);
    }
    return last;
}

QString MainWindow::importMediaPath(const QString& found, QString* why) {
    if (!ImageSequence::isOnDisk(found)) {
        const QString reason = tr("The selected media file does not exist:\n%1").arg(found);
        if (why) {
            *why = reason;
        } else {
            QMessageBox::warning(this, tr("Media not found"), reason);
        }
        return {};
    }
    QString path = found;
    if (SequenceStream::handles(found)) {
        // Known already, perhaps with other settings: that entry.
        MediaAddress address = MediaAddress::parse(found);
        for (const QString& known : std::as_const(assetPaths_)) {
            if (known != found && MediaAddress::parse(known).path == address.path) {
                return known;
            }
        }
        // Files that state no rate play at that of the timeline, and keep it.
        VideoMetadata metadata;
        if (VideoProbe::read(found, &metadata) && !metadata.statesRate) {
            address.rate = timelineWidget_->frameRate();
            path = address.toString();
        }
    }

    const QString type = mediaTypeForPath(path);
    if (type == QStringLiteral("image")) {
        const bool existed = assetPaths_.contains(path);
        openImagePath(path, why);
        if (!existed && assetPaths_.contains(path) && !loadingProject_) {
            setProjectDirty(true);
        }
        return assetPaths_.contains(path) ? path : QString();
    }

    const bool isNew = addMediaBinItem(path, type);
    if (type == QStringLiteral("audio")) {
        registerAudioMedia(path);
    } else {
        timelineWidget_->registerVideoMedia(path, FrameRate(0, 1), 0);
        probeVideoDuration(path);
        addProxyOf(path);
    }
    if (isNew && !loadingProject_) {
        setProjectDirty(true);
    }
    return path;
}

void MainWindow::addProxyOf(const QString& path) {
    if (!SequenceStream::handles(path)) {
        proxies_->add(path);
    }
}

QString MainWindow::mediaTypeForPath(const QString& path) const {
    if (SequenceStream::handles(path)) {
        return QStringLiteral("video");
    }
    return MediaKind::isSound(path) ? QStringLiteral("audio") : MediaKind::isFilm(path) ? QStringLiteral("video") : QStringLiteral("image");
}

// Exact length from the container (FFmpeg), known before any decode, so
// every imported file can be dropped onto the timeline right away.
void MainWindow::registerAudioMedia(const QString& path) {
    const AudioSourceInfo info = AudioFileDecoder::probe(path);
    if (!info.hasAudio) {
        statusBar()->showMessage(
            tr("%1 contains no readable audio.").arg(QFileInfo(path).fileName()), 6000);
    }
    MediaFacts facts;
    facts.identity.bytes = QFileInfo(path).size();
    facts.identity.frames = info.durationUs / 1000;
    facts.codec = info.codec;
    facts.channels = info.channels;
    facts.sampleRate = info.sampleRate;
    mediaFacts_.insert(path, facts);
    timelineWidget_->registerAudioMedia(path, info.durationUs / 1000, info.audioStreams);
}

void MainWindow::probeVideoDuration(const QString& path) {
    VideoMetadata metadata;
    const bool readable = VideoProbe::read(path, &metadata);
    mediaAlpha_.remove(path);
    MediaFacts facts;
    facts.picture = metadata.shape();
    facts.codec = metadata.pixelFormat.isEmpty() ? metadata.codec
                                                 : QStringLiteral("%1 · %2").arg(metadata.codec, metadata.pixelFormat);
    facts.colour = metadata.colour;
    facts.rate = metadata.frameRate;
    facts.frameCount = metadata.frameCount;
    facts.channels = metadata.audioChannels;
    facts.layers = metadata.layers;
    facts.missingFrames = metadata.missingFrames;
    facts.identity = {SequenceStream::handles(path) ? 0 : QFileInfo(path).size(), metadata.frameCount, metadata.startTimecode, metadata.reel};
    mediaFacts_.insert(path, facts);
    if (metadata.alpha != VideoMetadata::Alpha::Unknown) {
        mediaAlpha_.insert(path, metadata.alpha == VideoMetadata::Alpha::Premultiplied ? AlphaMode::Premultiplied
                                                                                       : AlphaMode::Straight);
    }
    if (metadata.valid()) {
        // Exact source timebase and length from the container.
        timelineWidget_->registerVideoMedia(path, metadata.frameRate, metadata.frameCount,
                                            metadata.audioStreams, metadata.hasAlpha, metadata.shape());
    } else if (metadata.durationMs > 0) {
        // No exact rate: millisecond ticks as source timebase.
        timelineWidget_->registerVideoMedia(path, FrameRate(1000, 1), metadata.durationMs, metadata.audioStreams,
                                            metadata.hasAlpha, metadata.shape());
    } else {
        statusBar()->showMessage(readable ? tr("The length of %1 is unknown.").arg(MediaAddress::displayName(path))
                                          : tr("%1 contains no readable video.").arg(MediaAddress::displayName(path)),
                                 6000);
    }
    if (multicamPanel_) {
        multicamPanel_->mediaChanged();
    }
}

void MainWindow::previewVideoAt(const QString& path,
                                const TimelineWidget::SourceFrameRequest& request, double speed) {
    followLoad(speed);
    if (speed != 0.0) {
        // The slower of source and timeline sets how often pictures change.
        const double source = request.sourceRate.isValid() ? request.sourceRate.framesPerSecond() : 0.0;
        const double shown = std::min(source > 0.0 ? source : 1000.0, timelineWidget_->frameRate().framesPerSecond());
        // Shuttling skips frames by design: nothing to measure.
        viewerFrameNs_ = std::abs(speed) == 1.0 && shown > 0.0 ? static_cast<std::int64_t>(1e9 / shown) : 0;
        if (viewerFrameNs_ == 0) {
            viewerPace_.reset();
        }
    }
    const QString source = proxies_->decodePath(path);
    if (source != videoPreview_->path() && !path.isEmpty() && speed == 0.0) {
        setViewerImage({}); // no picture of another clip while the new one loads
    }
    // A step onto the same picture (slow clips, sources of a lower rate)
    // decodes nothing: only what moves over it is composed again.
    if (source == videoPreview_->path() && currentVideoFrame_ && currentRawVideoFrame_ && !currentFrameIsStill_ &&
        composedFrame_ != currentTimelineFrame_ && showsAt(*currentRawVideoFrame_, request) &&
        // A shown key moves with its window even where the stage changes no color.
        (shownKey().second >= 0 ||
         TimelineComposer::isTimeDependent(timelineWidget_->timeline().layersAt(currentTimelineFrame_), processing_.effects))) {
        composeShownFrame();
    }
    // Exact mapping from the timeline: the frame's start in the source's own
    // time. Blend mappings show the primary frame in the viewer; the export
    // renders the blend.
    videoPreview_->show(source, request.mapping.frameTime.toMicroseconds(),
                        request.sourceRate.isValid() ? request.sourceRate.frameDuration().toMicroseconds() : 0,
                        speed);
    if (speed != 0.0 && videoPreview_->isReady()) {
        timelineWidget_->setVideoPlaybackReady(true);
    }
    if (speed > 0.0) {
        prepareUpcomingCut();
        prepareUpcomingLayers();
    } else {
        layerPrefetch_.reset();
    }
}

// A cut within the next second to a video: open its decoder session and
// decode the first frame now, so the cut shows without an open or seek.
void MainWindow::prepareUpcomingCut() {
    const int withinFrames =
        std::max(1, static_cast<int>(timelineWidget_->frameRate().nominalFramesPerSecond()));
    const TimelineWidget::UpcomingVideo upcoming = timelineWidget_->upcomingVideo(withinFrames);
    if (upcoming.path.isEmpty() || upcoming.cutFrame == preparedCutFrame_) {
        return;
    }
    preparedCutFrame_ = upcoming.cutFrame;
    videoPreview_->prepareCut(proxies_->decodePath(upcoming.path),
                              upcoming.request.mapping.frameTime.toMicroseconds());
}

// The same for clips that come in below another one or in a transition.
void MainWindow::prepareUpcomingLayers() {
    const TimelineModel& timeline = timelineWidget_->timeline();
    const int reach = std::max(1, static_cast<int>(timelineWidget_->frameRate().nominalFramesPerSecond()) / 2);
    for (const LayerPrefetch::Arrival& arrival : layerPrefetch_.advance(timeline, timelineWidget_->playheadFrame(), reach)) {
        const QString path = QString::fromStdString(arrival.clip->sourcePath);
        if (mediaTypes_.value(path) != QStringLiteral("video")) {
            continue;
        }
        const qint64 atUs = timelineWidget_->sourceFrameRequest(*arrival.clip, arrival.frame).mapping.frameTime.toMicroseconds();
        if (!arrival.partner) {
            mediaFrames_->prepare(proxies_->decodePath(path), atUs);
        } else if (!timeline.layersAt(timelineWidget_->playheadFrame()).secondary) { // one decoder for all partners
            partnerFrames_->frame(proxies_->decodePath(path), atUs);
        }
    }
}

void MainWindow::showCacheStates() {
    if (!simulationController_) {
        return;
    }
    const TimelineClip* clip = scopedClip();
    EffectNodeGraph::CacheStates states;
    for (const auto& [node, badge] : clip ? simulationController_->statesIn(clip->id) : SimulationController::CacheStates()) {
        using Badge = SimulationPanel::Badge;
        states.emplace_back(node, badge == Badge::Ready    ? NodeContent::Baked
                                  : badge == Badge::Baking ? NodeContent::Baking
                                  : badge == Badge::Frozen ? NodeContent::Frozen
                                                           : NodeContent::Stale);
    }
    effectsPanel_->graph()->setCacheStates(states);
    if (compositionWindow_) {
        compositionWindow_->panel()->graph()->setCacheStates(states);
    }
}

void MainWindow::exportVideo() {
    if (timelineWidget_->totalFrames() <= 0) {
        QMessageBox::warning(this, tr("Nothing to export"),
                             tr("Add at least one clip to the timeline first."));
        return;
    }

    const QString initialDirectory = projectPath_.isEmpty()
        ? QString() : QFileInfo(projectPath_).absolutePath();
    VideoExportOptionsDialog options(initialDirectory, timelineSettings_.resolution, this);
    options.setProjectLayout(processing_.audioMix.layout());
    options.setOutputColorSpaces(ColorManagement::instance().colorSpaces());
    const ColorTransformRequest color =
        ColorManagement::instance().resolved(colorTransformRequest());
    options.setColorSummary(
        ColorManagement::instance().isIdentity(color)
            ? tr("Colors: source colors (no OCIO transform).")
            : tr("Colors: %1 → %2 → %3 / %4 (working space unclamped).")
                  .arg(color.inputColorSpace, color.workingColorSpace,
                       color.display, color.view));
    if (options.exec() != QDialog::Accepted) {
        return;
    }
    const QString path = options.outputPath();
    auto request = std::make_shared<VideoExportRequest>(exportRequest());
    request->format = options.format();
    if (options.inParts()) {
        request->identity = exportIdentity();
        request->parts = options.parts();
    }
    request->color.outputColorSpace = options.outputColorSpace();
    ExportCheckDialog check(request, simulationController_->unbakedFor(*request), this);
    const bool goes = check.exec() == QDialog::Accepted;
    if (check.chosenFrame() >= 0) {
        timelineWidget_->seekToFrame(check.chosenFrame());
    }
    if (!goes || !simulationController_->readyForExport(*request, check.bakesFirst(), this)) {
        return;
    }
    VideoExportDialog dialog(*request, path, this);
    dialog.exec();
    if (dialog.succeeded()) {
        statusBar()->showMessage(tr("Video exported: %1").arg(QFileInfo(path).fileName()), 6000);
    }
}

VideoExportRequest MainWindow::exportRequest() const {
    VideoExportRequest request;
    request.timeline = timelineWidget_->timeline();
    request.stillMedia = timelineWidget_->stillMedia();
    for (auto facts = mediaFacts_.cbegin(); facts != mediaFacts_.cend(); ++facts) {
        request.pictures.insert(facts.key(), facts->picture);
    }
    request.mediaTypes = mediaTypes_;
    request.mediaTimebases = timelineWidget_->mediaTimebases();
    request.totalFrames = timelineWidget_->totalFrames();
    request.frameRate = timelineWidget_->frameRate();
    request.frameRateConversion = timelineWidget_->frameRateConversion();
    request.timelineSize = timelineSettings_.resolution;
    request.effectsOnCanvas = timelineSettings_.effectsOnCanvas;
    request.color = colorTransformRequest();
    request.effects = workingEffects_;
    request.audioMix = processing_.audioMix;
    request.scene3d = scene3dSettings_;
    const MemorySettings memory = MemorySettings::load(QSettings());
    request.mostHostBytes = static_cast<std::uint64_t>(memory.exportGigabytes) << 30;
    request.partSeconds = memory.partMinutes * 60.0;
    request.mostTries = memory.mostTries;
    return request;
}

void MainWindow::exportAudio() {
    TimelineAudio audio;
    audio.timeline = timelineWidget_->timeline();
    if (std::none_of(audio.timeline.clips().begin(), audio.timeline.clips().end(), [&audio](const TimelineClip& clip) {
            return !clip.disabled && !audio.timeline.isVideoClip(clip);
        })) {
        QMessageBox::warning(this, tr("Nothing to export"),
                             tr("Add at least one audio clip to the timeline first."));
        return;
    }
    audio.mix = processing_.audioMix;
    audio.frameRate = timelineWidget_->frameRate();
    audio.totalFrames = timelineWidget_->totalFrames();
    for (const TimelineTrack& track : audio.timeline.tracks()) {
        audio.trackNames.emplace(track.id, QString::fromStdString(track.name));
    }
    AudioExportDialog dialog(std::move(audio),
                             projectPath_.isEmpty() ? QString() : QFileInfo(projectPath_).absolutePath(),
                             this);
    dialog.exec();
    if (dialog.succeeded()) {
        statusBar()->showMessage(
            tr("Audio exported: %1").arg(QFileInfo(dialog.outputPath()).fileName()), 6000);
    }
}

bool MainWindow::applyHandleEdits(const std::vector<std::pair<int, float>>& edits, const QString& refusal) {
    if (effectsPanel_->editValues(effectsPanel_->selectedIndex(), edits)) {
        return true;
    }
    statusBar()->showMessage(refusal, 5000);
    updateMaskOverlay(); // back to the values there are
    return false;
}

std::shared_ptr<ViewerOverlay> MainWindow::surfaceOverlay(int index) {
    const EffectInstance& node = effectsPanel_->stack().instances()[static_cast<std::size_t>(index)];
    const EffectDefinition* effect = EffectCatalog::instance().find(node.effectId);
    const bool tracker = PlanarTrackingController::isPlanarTracker(node);
    const bool pin = node.effectId == QLatin1String("transform.cornerpin");
    const bool grid = effect && effect->usesGrid();
    if (!node.enabled || (!tracker && !pin && !grid)) {
        return nullptr;
    }
    if (surfaceOverlayNode_ != node.nodeId) {
        cornersOverlay_.reset();
        gridOverlay_.reset();
        surfaceOverlayNode_ = node.nodeId;
    }
    if (grid) {
        if (!gridOverlay_) {
            gridOverlay_ = std::make_shared<WarpGridOverlay>(effectsPanel_->warpMesh(index));
            gridOverlay_->setEditHandler([this](const WarpMesh& mesh) {
                if (!effectsPanel_->setWarpMesh(effectsPanel_->selectedIndex(), mesh)) {
                    statusBar()->showMessage(tr("The grid is animated: set a key here or turn on Auto-Key."), 5000);
                    updateMaskOverlay();
                }
            });
        }
        gridOverlay_->setMesh(effectsPanel_->warpMesh(index)); // keeps a running drag
        return gridOverlay_;
    }
    const std::vector<float> values = effect->normalizedValues(effectsPanel_->valuesAt(index));
    if (pin && node.motion != EffectStack::Unconnected && values[CornerPinValues::Follow] < 0.5F) {
        return nullptr; // the tracker gives the corners: they are moved there
    }
    // Both nodes begin with the eight values of these corners.
    static_assert(PlanarValues::Corners == 0 && CornerPinValues::To == 0);
    if (!cornersOverlay_) {
        cornersOverlay_ = std::make_shared<CornersOverlay>(PlanarResult::corners(values));
        cornersOverlay_->setEditHandler([this, tracker](const Corners& corners) {
            const std::vector<float> shown = effectsPanel_->valuesAt(effectsPanel_->selectedIndex());
            std::vector<std::pair<int, float>> edits;
            for (int i = 0; i < 8; ++i) {
                if (corners[static_cast<std::size_t>(i)] != shown[static_cast<std::size_t>(i)]) {
                    edits.emplace_back(i, corners[static_cast<std::size_t>(i)]);
                }
            }
            if (tracker) {
                // Where the corners are placed is where the analysis starts.
                edits.emplace_back(PlanarValues::Reference, static_cast<float>(effectsPanel_->time()));
            }
            applyHandleEdits(edits, tr("The corners are animated: set a keyframe here or turn on Auto-Key."));
        });
    }
    cornersOverlay_->setCorners(PlanarResult::corners(values));
    cornersOverlay_->setCertain(!tracker || values[PlanarValues::Confidence] >= values[PlanarValues::MinimumConfidence]);
    return cornersOverlay_;
}

std::optional<ExportComposition> MainWindow::composeProbe(const EffectStack& graph, const std::shared_ptr<const ColorGrade>& grade) {
    const TimelineClip* clip = scopedClip();
    if (!clip || !currentRawVideoFrame_) {
        return std::nullopt;
    }
    // All of the pixels, also while the viewer computes fewer.
    const auto whole = [](const std::shared_ptr<const VideoFrameDescriptor>& picture) {
        auto copy = std::make_shared<VideoFrameDescriptor>(*picture);
        copy->previewScale = 1;
        copy->processing.reset();
        return copy;
    };
    const auto source = whole(currentRawVideoFrame_);
    const int timelineFrame = currentFrameIsStill_ ? currentTimelineFrame_ : timelineFrameOf(*currentRawVideoFrame_);
    ExportComposition frame;
    frame.primary.video = source;
    TimelineComposer::Format format = composerFormat();
    format.previewScale = 1;
    format.keyClip = -1;
    frame.composition = TimelineComposer::composeNodeView(*clip, graph, timelineFrame, source->outputSize(), false, format, grade);
    frame.composition.canvas = source->outputSize();
    const std::vector<EffectMediaRequest> requests = frame.composition.primaryMedia();
    const std::vector<std::shared_ptr<const VideoFrameDescriptor>> pictures = mediaPictures(requests, clip);
    for (std::size_t slot = 0; slot < pictures.size(); ++slot) {
        if (!pictures[slot] && !requests[slot].isTable()) {
            return std::nullopt;
        }
        frame.primaryMedia.push_back({pictures[slot] ? whole(pictures[slot]) : nullptr, {}, false});
    }
    return frame;
}

void MainWindow::createPictureTools() {
    frameGrabber_ = std::make_unique<FrameGrabber>(nullptr);
    FocusPicker::Host host;
    host.probe = [this](int nodeId) { return FocusProbe::of(effectsPanel_->stack(), nodeId, effectsPanel_->time()); };
    host.compose = [this](const EffectStack& graph) { return composeProbe(graph); };
    host.message = [this](const QString& text) { statusBar()->showMessage(text, 5000); };
    host.clip = [this] { return scopedClipId_; };
    host.picked = [this](int nodeId, float distance) {
        const int index = effectsPanel_->stack().indexOfNode(nodeId);
        if (index >= 0 && effectsPanel_->editValues(index, {{DefocusValues::FocalPlane, distance}})) {
            statusBar()->showMessage(tr("Focus at %1").arg(static_cast<double>(distance), 0, 'g', 6), 5000);
        }
    };
    focusPicker_ = std::make_unique<FocusPicker>(std::move(host), *frameGrabber_);

    ObjectPicker::Host objects;
    objects.stack = [this] { return effectsPanel_->stack(); };
    objects.compose = [this](const EffectStack& graph) { return composeProbe(graph); };
    objects.message = [this](const QString& text) { statusBar()->showMessage(text, 5000); };
    objects.clip = [this] { return scopedClipId_; };
    objects.picked = [this](int nodeId, const Cryptomatte::Selection::Object& object, bool adds) {
        const int index = effectsPanel_->stack().indexOfNode(nodeId);
        if (index < 0) {
            return;
        }
        Cryptomatte::Selection selection = Cryptomatte::Selection::parse(effectsPanel_->stack().instances()[static_cast<std::size_t>(index)].text);
        if (!adds) {
            selection.objects.clear();
        }
        selection.toggle(object);
        effectsPanel_->editText(index, selection.toString());
        statusBar()->showMessage(tr("%1: %n object(s) in the matte", nullptr, static_cast<int>(selection.objects.size())).arg(object.label()), 5000);
    };
    objectPicker_ = std::make_unique<ObjectPicker>(std::move(objects), *frameGrabber_);

    GradeTools::Host grading;
    grading.clip = [this] { return scopedClipId_; };
    grading.clipName = [this] {
        const TimelineClip* clip = scopedClip();
        return clip ? tr("%1, frame %2").arg(TimelineWidget::clipName(*clip)).arg(timelineWidget_->playheadFrame()) : QString();
    };
    grading.compose = [this](const ColorGrade& grade) {
        const TimelineClip* clip = scopedClip();
        return composeProbe(clip && clip->effects ? *clip->effects : EffectStack(), std::make_shared<const ColorGrade>(grade));
    };
    grading.color = [this] { return colorTransformRequest(); };
    grading.linear = [this] { return ColorManagement::instance().working(colorTransformRequest()).linear; };
    grading.frame = [this] {
        GradeFrame frame;
        if (const TimelineClip* clip = scopedClip()) {
            const TimelineComposer::Format format = composerFormat();
            // Shares of the picture and its shape are all the handles need.
            const QSize picture = clipRaster_.isEmpty() ? timelineSettings_.resolution : clipRaster_;
            frame.context = TimelineComposer::clipContext(*clip, timelineWidget_->playheadFrame(), picture, format.rate, format.timelineSize);
            frame.graph = &effectsPanel_->stack(); // the graph of this clip
            frame.linear = format.linear;
        }
        return frame;
    };
    grading.message = [this](const QString& text) { statusBar()->showMessage(text, 5000); };
    gradeTools_ = std::make_unique<GradeTools>(*colorPanel_, *frameGrabber_, std::move(grading));
}

void MainWindow::updateMaskOverlay() {
    if (!effectsPanel_ || !workspaceArea_ || !rotoEditor_) {
        return;
    }
    updateFieldBrush();
    std::shared_ptr<ViewerOverlay> overlay;
    const int index = effectsPanel_->selectedIndex();
    const EffectStack& stack = effectsPanel_->stack();
    const TimelineClip* clip = scopedClip();
    // The tracker's analysis panel follows the selected node.
    const bool trackerSelected = clip && index >= 0 && index < stack.size() &&
        TrackerResults::isTracker(stack.instances()[static_cast<std::size_t>(index)]);
    if (trackingController_) {
        trackingController_->setTarget(
            trackerSelected ? clip->id : -1,
            trackerSelected ? stack.instances()[static_cast<std::size_t>(index)].nodeId : -1);
        trackerPanel_->setVisible(trackerSelected);
    }
    const bool cameraTrackerSelected = clip && index >= 0 && index < stack.size() &&
        CameraTrackResults::isTracker3D(stack.instances()[static_cast<std::size_t>(index)]);
    if (cameraTrackingController_) {
        cameraTrackingController_->setTarget(
            cameraTrackerSelected ? clip->id : -1,
            cameraTrackerSelected ? stack.instances()[static_cast<std::size_t>(index)].nodeId : -1);
        cameraTrackerPanel_->setVisible(cameraTrackerSelected);
    }
    const bool planarSelected = clip && index >= 0 && index < stack.size() &&
        PlanarTrackingController::isPlanarTracker(stack.instances()[static_cast<std::size_t>(index)]);
    if (planarTrackingController_) {
        planarTrackingController_->setTarget(
            planarSelected ? clip->id : -1,
            planarSelected ? stack.instances()[static_cast<std::size_t>(index)].nodeId : -1, effectsPanel_->time());
        planarTrackerPanel_->setVisible(planarSelected);
    }
    if (simulationController_) {
        // The selected container, or the one that is entered.
        const EffectInstance* chosen = clip && index >= 0 && index < stack.size() ? &stack.instances()[static_cast<std::size_t>(index)] : nullptr;
        const int entered = effectsPanel_->graph()->container();
        const int container = clip && entered != 0 ? entered
                              : chosen && (SimulationGraph::opOf(stack, chosen->nodeId) == SimulationOp::Subnet || SubnetGraph::isContainer(*chosen))
                                  ? chosen->nodeId : -1;
        simulationController_->setTarget(container >= 0 ? clip->id : -1, container);
        simulationPanel_->setVisible(container >= 0);
        showCacheStates();
    }
    bool cameraTrackerShown = false;
    bool trackerShown = false;
    bool rotoShown = false;
    ViewerTools::Target target = ViewerTools::Target::None;
    bool surfaceShown = false;
    if (workspaceArea_->currentPage() == WorkspacePage::Effects && clip && index >= 0 &&
        index < stack.size()) {
        // Only where the viewer shows this clip's own picture (the primary
        // layer); its coordinates are those of the mask kernels.
        const TimelineFrameLayers layers =
            timelineWidget_->timeline().layersAt(timelineWidget_->playheadFrame());
        const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
        const std::optional<MaskOverlay::Kind> kind = MaskOverlay::kindOf(node.effectId);
        const EffectDefinition* effect = EffectCatalog::instance().find(node.effectId);
        const bool roto = effect && effect->rotoContent() != RotoContent::None && node.enabled;
        const bool primary = layers.primary && layers.primary->id == clip->id;
        const bool defocus = node.effectId == DefocusValues::Id && node.enabled && primary;
        const bool crypto = node.effectId == QLatin1String(CryptoNodeId) && node.enabled && primary;
        target = defocus                                             ? ViewerTools::Target::Focus
                 : crypto                                            ? ViewerTools::Target::Objects
                 : !roto || !primary                                 ? ViewerTools::Target::None
                 : effect->rotoContent() == RotoContent::Shapes ? ViewerTools::Target::Shapes
                                                                     : ViewerTools::Target::Strokes;
        viewerTools_->setTarget(target);
        if (cameraTrackerSelected && layers.primary && layers.primary->id == clip->id) {
            // Features, trails, errors, ground / origin of the analysis.
            if (!cameraTrackOverlay_) {
                cameraTrackOverlay_ = std::make_shared<CameraTrackOverlay>();
                cameraTrackOverlay_->setPickHandler([this](std::int32_t id) {
                    if (cameraTrackingController_) {
                        cameraTrackingController_->pick(id);
                    }
                });
            }
            const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
            const std::vector<float> values = definition->normalizedValues(node.values);
            cameraTrackOverlay_->setAnalysis(node.cameraTrack, CameraTrackerSettings::solve(values).outlierThreshold);
            cameraTrackOverlay_->setFrame(effectsPanel_->time());
            cameraTrackOverlay_->setOptions(cameraTrackingController_->overlayOptions());
            cameraTrackOverlay_->setSelected(cameraTrackingController_->pickedPoint());
            overlay = cameraTrackOverlay_;
            cameraTrackerShown = true;
        } else if (trackerSelected && node.enabled && layers.primary && layers.primary->id == clip->id) {
            // Region handles (the rectangle mask's layout), tracked frame and vectors.
            std::vector<float> values = effectsPanel_->valuesAt(index);
            if (trackerOverlay_ && trackerOverlayNode_ == node.nodeId) {
                trackerOverlay_->setValues(std::move(values));
            } else {
                trackerOverlay_ = std::make_shared<TrackerOverlay>(std::move(values));
                trackerOverlayNode_ = node.nodeId;
                trackerOverlay_->region().setEditHandler(
                    [this](const std::vector<MaskOverlay::Edit>& edits) {
                        std::vector<std::pair<int, float>> changes;
                        for (const MaskOverlay::Edit& edit : edits) {
                            changes.emplace_back(edit.index, edit.value);
                        }
                        applyHandleEdits(changes, tr("The region is animated: set a keyframe here or turn on Auto-Key."));
                    });
            }
            const std::int64_t sourceFrame = effectsPanel_->time();
            if (node.track && !node.track->isEmpty()) {
                if (trackerOverlaySource_ != node.track) {
                    trackerOverlaySource_ = node.track;
                    trackerOverlayTrack_ = std::make_shared<MotionTrack>(*node.track);
                    const EffectDefinition* definition =
                        EffectCatalog::instance().find(node.effectId);
                    trackerOverlayTrack_->resolve(
                        TrackerSettings::keys(definition->normalizedValues(node.values))
                            .minimumConfidence);
                }
                const TrackSample* sample = trackerOverlayTrack_->at(sourceFrame);
                trackerOverlay_->setTrackedFrame(trackerOverlayTrack_->absoluteAt(sourceFrame),
                                                 sample ? sample->confidence : 0.0F);
            } else {
                trackerOverlaySource_.reset();
                trackerOverlayTrack_.reset();
                trackerOverlay_->setTrackedFrame(std::nullopt, 1.0F);
            }
            trackerOverlay_->setVectors(trackingController_ && trackingController_->showVectors()
                                            ? trackingController_->previewAt(sourceFrame)
                                            : std::vector<PreviewVector>());
            overlay = trackerOverlay_;
            trackerShown = true;
        } else if (roto && primary) {
            overlay = rotoEditor_->overlayFor(index);
            rotoShown = true;
        } else if (defocus && viewerTools_->tool() == ViewerTools::Tool::PickFocus) {
            overlay = focusPicker_->overlayFor(node.nodeId);
        } else if (crypto && viewerTools_->tool() == ViewerTools::Tool::PickObject) {
            overlay = objectPicker_->overlayFor(node.nodeId);
        } else if (std::shared_ptr<ViewerOverlay> surface =
                       layers.primary && layers.primary->id == clip->id ? surfaceOverlay(index) : nullptr) {
            overlay = std::move(surface);
            surfaceShown = true;
        } else if (kind && node.enabled && layers.primary && layers.primary->id == clip->id) {
            std::vector<float> values = effectsPanel_->valuesAt(index);
            if (maskOverlay_ && maskOverlay_->kind() == *kind && maskOverlayNode_ == node.nodeId) {
                maskOverlay_->setValues(std::move(values)); // keeps a running drag
            } else {
                maskOverlay_ = std::make_shared<MaskOverlay>(*kind, std::move(values));
                maskOverlayNode_ = node.nodeId;
                maskOverlay_->setEditHandler([this](const std::vector<MaskOverlay::Edit>& edits) {
                    // The same keyframe rules as the parameter editor.
                    std::vector<std::pair<int, float>> changes;
                    for (const MaskOverlay::Edit& edit : edits) {
                        changes.emplace_back(edit.index, edit.value);
                    }
                    applyHandleEdits(changes, tr("The mask is animated: set a keyframe here or turn on Auto-Key."));
                });
            }
            overlay = maskOverlay_;
        }
    }
    if (workspaceArea_->currentPage() == WorkspacePage::Color && clip) {
        const TimelineFrameLayers layers = timelineWidget_->timeline().layersAt(timelineWidget_->playheadFrame());
        if (layers.primary && layers.primary->id == clip->id) {
            overlay = gradeTools_->overlay();
        }
    }
    viewerTools_->setTarget(target);
    if (!rotoShown) {
        rotoEditor_->reset();
    }
    if (!surfaceShown) {
        cornersOverlay_.reset();
        gridOverlay_.reset();
        surfaceOverlayNode_ = 0;
    }
    if (overlay != maskOverlay_ || trackerShown || cameraTrackerShown || rotoShown || surfaceShown) {
        maskOverlay_.reset();
        maskOverlayNode_ = 0;
    }
    if (!trackerShown) {
        trackerOverlay_.reset();
        trackerOverlayNode_ = 0;
    }
    if (!cameraTrackerShown) {
        cameraTrackOverlay_.reset();
    }
    // The tool UI is drawn where its node is shown: in the Node Viewer
    // while it shows the selected node, else in the render viewports.
    const bool inNodeViewer = overlay && nodeViewerShowsSelected();
    const auto place = [](ImageViewer* viewer, const std::shared_ptr<ViewerOverlay>& shown) {
        if (viewer->overlay() != shown) {
            viewer->setOverlay(shown);
        } else {
            viewer->refreshOverlay();
        }
    };
    for (ImageViewer* viewer : viewportViewers_) {
        // Hold viewports show an older frame: no handles there.
        place(viewer, !inNodeViewer && viewportFollowsCurrent_.value(viewer, true) ? overlay : nullptr);
    }
    if (nodeViewer_) {
        place(nodeViewer_->viewer(), inNodeViewer ? overlay : nullptr);
    }
}
