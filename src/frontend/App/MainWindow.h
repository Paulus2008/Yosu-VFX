#pragma once

#include <QElapsedTimer>
#include <QMainWindow>
#include <QHash>
#include <QImage>
#include <QList>
#include <QPointer>
#include <QStringList>
#include <QTimer>

#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "backend/Memory/MemoryTierManager.h"
#include "backend/Viewer/Decode/DecodeResolution.h"
#include "App/Effects/ClipTargetSelector.h"
#include "App/Media/MediaFacts.h"
#include "App/Multicam/MulticamGroup.h"
#include "App/Project/TimelineBook.h"
#include "App/Project/TimelineComposer.h"
#include "App/Project/TimelineProcessing.h"
#include "App/Settings/Scene3DSettings.h"
#include "App/Settings/TimelineSettings.h"
#include "App/Viewer/FrameHold.h"
#include "App/Viewer/LayerPrefetch.h"
#include "App/Workspace/WorkspacePage.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Transport/TransportControl.h"
#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/Concurrency/BackgroundTask.h"
#include "backend/Effects/Stack/AlphaState.h"
#include "backend/FrameAnalysis/FrameAnalyses.h"
#include "backend/Effects/Grading/GradeCompare.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/ImageIO/StillImageReader.h"
#include "backend/ImageRendering/ChannelView.h"
#include "backend/RenderCore/Display/VulkanVideoSettings.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

struct MemorySettings;
class QAction;
class AudioPeakCache;
class PlaybackClock;
class AudioMixerPanel;
class SpatialPanel;
class ProcessingPanel;
class SoundBrowser;
class RecordController;
struct LaneBin;
class ColorPanel;
class CaptionPanel;
class ScopesPanel;
class FocusPicker;
class FrameGrabber;
class GradeTools;
struct GradeMoment;
struct ExportComposition;
class RotoEditor;
class ViewerTools;
class CornersOverlay;
class MaskOverlay;
class WarpGridOverlay;
class CameraTrackOverlay;
class CameraTrackerPanel;
class CameraTrackingController;
class SimulationController;
class SimulationPanel;
struct VideoExportRequest;
class PlanarTrackerPanel;
class PlanarTrackingController;
class TrackerOverlay;
class TrackerPanel;
class TrackingController;
class MediaFrameSources;
class PartnerFrameSource;
class ClipInspector;
class EdgeEffectPanel;
class EffectsPanel;
class EffectNodeGraph;
class NodeViewerPanel;
class QSplitter;
class CompositionWindow;
class PageBar;
class WorkspaceArea;
class QComboBox;
class QCloseEvent;
class QDockWidget;
class ImageViewer;
class QStackedWidget;
class SceneViewport;
class ViewportModeBar;
struct SceneRecipe;
struct ColorTransformRequest;
class VulkanFrameUploader;
class QLabel;
class QListWidget;
class QMenu;
class QString;
class ShortcutManager;
class Autosave;
class CinemaMode;
class MulticamPanel;
class TimelineTabs;
class ProxyMedia;
class SourceMonitor;
class TrimPictures;
class QToolButton;
enum class SurfaceControl : std::uint8_t;
struct SurfaceEvent;
struct SurfaceState;
class ControlSurfaces;
class ObjectPicker;
class OfxLibrary;
class RenderJobs;
class ScriptConsole;
class ScriptRunner;
class VideoOutput;
class VideoOutputDialog;
class VideoPreview;
class ViewerOverlay;

class MainWindow final : public QMainWindow {
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    // `why`: takes the reason of a failure; without it a window says it.
    void openImagePath(const QString& path, QString* why = nullptr);
    bool openProjectPath(const QString& path);
    // The timeline is only read: its scenes are not rendered for a viewer nobody sees.
    void showNoPictures() { showsPictures_ = false; }
    // Autosave with its files in `root`, set going by the program and not by
    // the window: a test does not write into the user's folders.
    // Looks for OpenFX plugins, in the background.
    void loadPlugins();
    void startAutosave(const QString& root);
    // After a crash: offers the project of the last run and the report.
    void offerRecovery(const QString& crashReports);
    // The welcome of the program over the window, if the user wants it at the start.
    void welcome();
    // The studio demo (StudioDemo.h) as the project, played with nothing around the picture;
    // a key, a click or its end leaves it open for editing. False: the user keeps the project.
    bool playStudioDemo();
    // The video picture on screen with its composition; null for a still (tests).
    // The project as an export or a bake reads it; the caller adds the format.
    VideoExportRequest exportRequest() const;
    QByteArray exportIdentity() const; // VideoExportRequest::identity
    const VideoFrameDescriptor* shownVideoFrame() const { return currentVideoFrame_.get(); }
    const VulkanFrameUploader* frameUploader() const { return frameUploader_.get(); } // another one after a crash of the driver
    // Files of one numbered sequence become one entry. Returns the name of the
    // last one in the Media Bin (MediaAddress), empty if it is none.
    QString importMediaPaths(const QStringList& paths);

private:
    bool showsPictures_ = true;
    void createActions();
    // Keys of transport, scrubbing, markers, source edits and trims. They act
    // on the source monitor while it has the focus, else on the timeline.
    void createTransport();
    void toggleRecording();
    void createSourceMonitor(std::shared_ptr<FrameBufferAllocator> frameMemory);
    void createTrimPictures(std::shared_ptr<FrameBufferAllocator> frameMemory);
    void openInSourceMonitor(const QString& path);
    void editFromSource(SourceEdit edit);
    // Shown on the Edit page while it is wanted and has a source.
    void updateSourceMonitorVisibility();
    void createPanels();
    void createProxyMedia();
    // Context menu of the media bin: proxies of the selected videos.
    void showMediaBinMenu(const QPoint& position);
    // Edge of the blocks the viewers compute one pixel for: the viewer
    // resolution, at least the scale of the proxies in use.
    int effectivePreviewScale() const;
    // Before every frame request: the resolution the load allows (Auto).
    void followLoad(double speed);
    // Another resolution from here on, for decoders and viewers.
    void applyResolution(DecodeResolutionPolicy resolution, bool playing);
    void createVideoPreview(std::shared_ptr<FrameBufferAllocator> frameMemory);
    void createViewport(int viewportId = 0);
    QWidget* createViewerPanel(ImageViewer* viewer, const QString& modeObjectName);
    void setMainViewerDetached(bool detached);
    void applyCurrentFrameToViewer(ImageViewer* viewer);
    void restoreWorkspace();
    void saveWorkspace();
    void showSettingsDialog();
    void applyTimelineSettings(const TimelineSettings& settings);
    // 3D defaults of the project; also refreshes the 3D frame source.
    void applyMemorySettings(const MemorySettings& settings);
    void applyScene3DSettings(const Scene3DSettings& settings);
    // Grade, effects and audio mix of the timeline (Color, Effects and Audio
    // pages). Applies them to the viewer, the mixer and later exports.
    void setTimelineProcessing(const TimelineProcessing& processing, bool updatePanels);
    // Effect passes of the current frame -> GPU viewer (time-dependent
    // effects are rebuilt on every frame change).
    void updateViewerEffects(bool force);
    void showWorkspacePage(WorkspacePage page);
    // Effects / Color pages edit one clip: the topmost visible clip at the
    // playhead, or the clip pinned in their selector (-1 = automatic).
    void setEffectTarget(int pinnedClipId);
    // Loads the target clip's graph (Effects page) and grade (Color page)
    // into the panels (in place when unchanged).
    void refreshEffectPanels();
    // The Effects page edited the target clip's graph.
    void applyScopedStack(const EffectStack& stack);
    // Puts `graph` on `clipId`, refreshes panels and viewers and records the
    // step for undo. Every edit of a clip's graph goes through here.
    void setClipGraph(int clipId, const EffectStack& graph);
    // Undo / redo of the last edit, whatever it was (TimelineHistory).
    void stepHistory(bool forward);
    // The audio output belongs to one player at a time: the one that is played,
    // scrubbed or focused. The other one stops.
    void routeAudioTo(bool source);
    void setMonitoring(const AudioMixer::Monitoring& monitoring);
    // Fps, timeline size and effects canvas for TimelineComposer.
    TimelineComposer::Format composerFormat() const;
    // The viewer's intermediate images: the View menu's choice, else what
    // the timeline's bit depth needs.
    void applyViewerPrecision();
    // The Color page edited the target clip's grade.
    void applyScopedGrade(const ColorGrade& grade);
    // Tangent panels and Mackie Control (MainWindowSurfaces.cpp).
    void createControlSurfaces(QMenu* menu);
    void applySurface(const std::vector<SurfaceEvent>& events);
    void pressSurface(SurfaceControl control);
    SurfaceState surfaceState() const;
    // An SDI card, NDI or the loopback (MainWindowVideoOutput.cpp).
    void addVideoOutputAction(QMenu* menu);
    void addPluginAction(QMenu* menu);
    // Python (MainWindowScripting.cpp): the menu, the console and what a script may ask.
    void createScripting(QMenu* menu);
    void fillScriptMenu(QMenu* menu);
    void showScriptConsole();
    QJsonValue answerScript(const QString& call, const QJsonObject& arguments, QString* error);
    OfxLibrary& pluginLibrary();
    void showVideoOutput();
    void sendToVideoOutput();
    // The playhead to a source frame of the scoped clip.
    void seekToSource(std::int64_t sourceFrame);
    const TimelineClip* scopedClip() const;
    // The comparison the viewer runs now (none outside the Color page).
    GradeCompare viewerGradeCompare() const;
    // The main viewport shows 2D with the Simplified render type: the viewer
    // composition uses primitive sampling and 3D shading (never the export).
    bool viewerSimplified() const;
    // Video clips under the playhead (topmost first) and the pinned clip.
    ClipTargets currentEffectTargets() const;
    // Older projects had a timeline-wide stack: it is appended to every
    // video clip's graph; effects never act on the whole timeline.
    void moveTimelineEffectsIntoClips();
    // Graphs of an opened project: nodes placed for smaller nodes move apart.
    void separateGraphNodes();
    // Transitions of the selected video clip in the inspector.
    void createWorkspacePages();
    void applyChannelView(const ChannelView& view);
    QImage colorManagedImage(const QImage& image) const;
    ColorTransformRequest colorTransformRequest() const;
    void setSignalLimit(SignalLimit limit);
    void showTimecode(int frame); // in every viewport
    QImage cpuVideoFrameColor(const QImage& image) const;
    // CPU colour pipeline with the working-space effects in between.
    QImage applyColorPipeline(const QImage& image, const ColorTransformRequest& request,
                              QString* error) const;
    // Re-shows the current still or paused video frame after a colour or
    // effect change.
    void refreshViewersAfterPipelineChange();
    void composeShownFrame();
    // The decoded picture is of the clip at the playhead, not of the one before a cut.
    bool hasPictureOfPlayhead() const;
    // Shows it from now on, unless a layer is missing that may still come (FrameHold).
    bool adoptComposed(std::shared_ptr<const VideoFrameDescriptor> composed);
    // The 2D / 3D switch of every viewport: offers 3D exactly while a
    // scene arrives at Media Out of the clip at the playhead
    // (EffectStack::sceneAtOutput) and feeds the Simplified Views.
    // The scene at Media Out of the scoped clip, for the 2D / 3D switch and
    // the Simplified Views. Compiling the graph is not free, so the same
    // inputs (clip, graph, playhead, picture) return at once unless `force`
    // (settings and pipeline changes the key does not see).
    void updateSceneViews(bool force = false);
    // A gizmo drag of a Simplified View: edits of the transform block of
    // graph node `nodeId`, with the keyframe rules of the parameter editor.
    // The 3D brush of the selected PaintField node, in all 3D views.
    void updateFieldBrush();
    bool applyFieldStrokes(int nodeId, const std::string& strokes);
    bool applySceneGizmoEdit(int nodeId, const std::vector<std::pair<int, float>>& edits);
    void applyViewportMode(ImageViewer* viewer);
    // Node Viewer (Effects page only, next to the render output): shows
    // `endpoint` of the edited clip's graph (Unconnected = none) and selects
    // it, so its parameters and tools follow.
    void setNodeViewerNode(int endpoint);
    // Shows the viewed node for the current frame (NodeView: its picture,
    // composed like the viewer's frame with Media Out on the node; its
    // scene; or its note) and its info lines. Called per shown frame and
    // per edit; hidden off the Effects page.
    void updateNodeViewer();
    // The Node Viewer is up (Effects page) and shows a picture of the
    // selected node: the node's tool UI (overlay) is drawn there.
    bool nodeViewerShowsSelected() const;
    // Edit page > Effects > Composition: the free compositing window of the
    // clip at the playhead (the same graph as the Effects page).
    void openComposition();
    // The effects panel the node graph keys act on: the Composition window's
    // while it is the active window, else the Effects page's.
    EffectsPanel* activeEffectsPanel() const;
    // The node selected in `panel` changed: the tools in the viewer and the 3D views follow.
    void effectNodeSelected(const EffectsPanel& panel);
    EffectNodeGraph* activeGraph() const;
    void removeSelectedMedia();
    // Reads the file of a row of the bin again; false: it is not there.
    bool loadMedia(int row);
    void markMissing(int row, bool missing);
    void showMissingMedia();
    // Media under another name, old to new, everywhere in the project.
    void renameMedia(const QHash<QString, QString>& names);
    void setViewerImage(const QImage& image);
    // The frame with the composition of its own timeline frame attached.
    std::shared_ptr<const VideoFrameDescriptor> withTimelineProcessing(
        const VideoFrameDescriptor& frame, bool still);
    // GPU pictures of media node requests (still: cached; video: its decoder
    // at TimelineComposer::mediaFrame), null while not decoded yet; AI mattes
    // and temporal clean plates. `clip`: whose chain asks.
    std::vector<std::shared_ptr<const VideoFrameDescriptor>> mediaPictures(
        const std::vector<EffectMediaRequest>& requests, const TimelineClip* clip);
    // The analyses (EffectMediaRequest::isAnalysis) among `requests`.
    // The decoded pictures the surfaces of a 3D scene are made from.
    SceneFootage sceneFootage(const std::vector<ScenePictureSource>& pictures, const TimelineClip* clip);
    ScenePictures scenePictures(const SceneRecipe* recipe, const TimelineClip* clip);
    // The scene at Media Out with its pictures, where a viewport shows 3D.
    void showSceneViews();
    // Files of 3D surfaces nobody imported: into the Media Bin, once each, when
    // the frame is done.
    void adoptMedia(const QString& path);
    std::vector<AnalysisRequest> analysesOf(const std::vector<EffectMediaRequest>& requests,
                                            const TimelineClip* clip) const;
    // The footage at a path of the bin (empty = of `clip`); nullopt: none is loaded.
    std::optional<AnalysisFootage> analysisFootage(QString path, const TimelineClip* clip) const;
    // Hands the analyses of the frames after `timelineFrame` to the workers.
    void prefetchAnalyses(int timelineFrame, const QSize& picture);
    // "Wait for Analysis during Playback": holds the playback while the shown
    // frame misses one, and goes on when the next frames are there too.
    void updateAnalysisWait();
    // "Initializing AI engine…" over the picture while its matte waits
    // for the network to be loaded.
    void updateEngineNotice();
    // What the import read about the alpha of a clip and of the media.
    FootageAlpha footageAlpha(const TimelineClip* clip) const;
    // The layers of the EXR files the graph of `clip` reads.
    QStringList footageLayers(const TimelineClip* clip) const;
    std::shared_ptr<const VideoFrameDescriptor> stillPicture(const QString& path);
    // `picture` with the viewer resolution set (null stays null).
    std::shared_ptr<const VideoFrameDescriptor> atViewerResolution(
        std::shared_ptr<const VideoFrameDescriptor> picture) const;
    // Auto / Full / Half / Quarter for every viewer.
    void setViewerResolution(DecodeResolutionPolicy policy);
    void showViewerResolution(); // in the boxes
    // Shows / updates / hides the mask handles in the viewers.
    void updateMaskOverlay();
    // Values the viewer's handles changed on the selected node, by the keyframe
    // rules of the parameter editor. False: refused, and `refusal` is shown.
    bool applyHandleEdits(const std::vector<std::pair<int, float>>& edits, const QString& refusal);
    // The handles of a Planar Tracker or Corner Pin and of a Grid Warp, for the
    // selected node `index`; null for any other.
    std::shared_ptr<ViewerOverlay> surfaceOverlay(int index);
    // The tools that read the picture: focus picker, grade tools.
    void createPictureTools();
    QList<QLabel*> viewportTimecodes_;
    // Where the grade of the scoped clip is: its frame, its trackers.
    GradeMoment gradeMoment(const TimelineClip* clip) const;
    // The shown frame of the edited clip with `graph` as its graph, at full
    // resolution; nothing while a picture of it is being decoded.
    std::optional<ExportComposition> composeProbe(const EffectStack& graph, const std::shared_ptr<const ColorGrade>& grade = nullptr);
    // Timeline frame a decoded frame belongs to (its timestamp in the clip).
    int timelineFrameOf(const VideoFrameDescriptor& frame) const;
    void addCrossDissolveAtPlayhead();
    void refreshEdgeEffectPanel();
    // The clips selected on the timeline at the playhead; `onlyTime`: nothing
    // but the playhead moved.
    void refreshClipInspector(bool onlyTime = false);
    bool setViewerVideoFrame(const VideoFrameDescriptor& frame, QString* notice);
    void setViewersLoading(bool loading);
    QString importMediaPath(const QString& found, QString* why = nullptr);
    void addProxyOf(const QString& path);
    void editSequence(const QString& path);
    void registerStill(const QString& path, const StillImageReader::Picture& picture);
    bool addMediaBinItem(const QString& path, const QString& mediaType);
    void registerAudioMedia(const QString& path);
    void probeVideoDuration(const QString& path);
    void prepareUpcomingCut();
    void prepareUpcomingLayers();
    void previewVideoAt(const QString& path, const TimelineWidget::SourceFrameRequest& request,
                        double speed);
    bool saveProjectTo(const QString& path); // shows why not
    bool writeProject(const QString& path, QString* error);
    static ProjectSnapshot emptyProject();
    bool saveProject();
    bool saveProjectAs();
    void newProject();
    // The project as it is now, for saving (ProjectSnapshot).
    ProjectSnapshot snapshot() const;
    void showProject(ProjectSnapshot project, const QString& path);
    static std::optional<ProjectSnapshot> readProject(const QString& path, QString* error);
    std::optional<ProjectSnapshot> askedProject(const QString& path); // shows why not
    // A copy of the autosave as the project at `project`, not saved yet.
    bool openVersion(const QString& version, const QString& project);
    QMenu* createVersionMenu(QMenu* parent);
    // Timelines of other programs (MainWindowConform.cpp).
    void addExchangeActions(QMenu* menu);
    // `always`: the dialog also asks when every original is found.
    void importTimeline(const QString& path, bool always);
    void exportTimeline(const QString& path);
    // The timelines of the project (TimelineBook): opening one parks the other
    // with its undo history.
    TimelineTabs* createTimelineTabs();
    std::shared_ptr<const TimelineRecord> currentRecord() const;
    void addTimeline(int behind, const QString& name, std::shared_ptr<const TimelineRecord> record);
    void askRemoveTimeline(int index);
    void removeTimeline(int index); // not the last one
    void openTimeline(int index);
    TimelineWidget::State showTimeline(const TimelineRecord& record, std::optional<TimelineHistory> history, double zoom, const QPoint& scroll);
    void timelinesChanged();
    void dropBackgroundResults();
    void showCacheStates(); // of the simulations, on their nodes
    void openProject();
    void exportVideo();
    void exportAudio();
    bool confirmDiscardChanges();
    void setProjectDirty(bool dirty);
    QString mediaTypeForPath(const QString& path) const;
    QString projectTitle() const;
    void updateInspector(const QString& fileName, const QString& format,
                         int width, int height);
    void updateInspectorForMedia(const QString& path, const QString& mediaType);
    void closeEvent(QCloseEvent* event) override;

    ImageViewer* imageViewer_ = nullptr;
    TimelineWidget* timelineWidget_ = nullptr;
    // Mix of the timeline's audio clips; its played samples are the clock.
    AudioMixer* timelineMixer_ = nullptr;
    std::unique_ptr<PlaybackClock> timelineClock_;
    AudioPeakCache* peakCache_ = nullptr; // waveforms of the timeline
    ShortcutManager* shortcutManager_ = nullptr;
    TransportControl* transport_ = nullptr;
    TransportControl::Target timelineTransport_;
    SourceMonitor* sourceMonitor_ = nullptr;
    TrimPictures* trimPictures_ = nullptr;
    // Shared GPU uploader; also provides the decoder's zero-copy frame memory.
    // The graphics driver crashed: pictures come from the CPU until it is back (MainWindowDriver).
    void watchDriver();
    void driverCrashed();
    void renewDriver();
    void warnOfDriver(const QString& why);
    int driverListener_ = 0;
    int stallListener_ = 0;
    int driverTries_ = 0;
    bool driverWaits_ = false;
    std::shared_ptr<VulkanFrameUploader> frameUploader_;
    ControlSurfaces* surfaces_ = nullptr;
    int surfaceBank_ = 0; // audio track of the first strip
    std::unique_ptr<VideoOutput> videoOutput_; // made with its dialog
    QPointer<VideoOutputDialog> videoOutputDialog_;
    // The video at the playhead: decoder requests and frame delivery.
    VideoPreview* videoPreview_ = nullptr;
    // Timeline frame of the cut last handed to prepareSource (-1: none).
    int preparedCutFrame_ = -1;
    TimelineProcessing processing_;
    // The timeline effect stack (CPU fallback of stills).
    EffectStack workingEffects_;
    // The frame as decoded, before its per-frame processing was attached
    // (re-presented when effects or clips change); stills are marked.
    std::shared_ptr<const VideoFrameDescriptor> currentRawVideoFrame_;
    bool currentFrameIsStill_ = false;
    QString currentRawSource_; // the file it was decoded from; empty: a still
    bool composedLacksLayer_ = false; // the last one composed: a video was not decoded yet
    FrameHold frameHold_;
    QTimer heldPicture_; // composes again if nothing else does
    LayerPrefetch layerPrefetch_;
    // GPU descriptors of still dissolve partners, by path.
    QHash<QString, std::shared_ptr<const VideoFrameDescriptor>> partnerStills_;
    // Video partners of a transition in the viewer (own decoder).
    PartnerFrameSource* partnerFrames_ = nullptr;
    // Videos of media nodes (Effects graph) in the viewer (own decoders).
    MediaFrameSources* mediaFrames_ = nullptr;
    // Render 3D nodes: GPU renders of their scenes, cached (viewer).
    std::unique_ptr<SceneFrameSource> sceneFrames_;
    QSet<QString> adoptedMedia_;
    // AI mattes and temporal clean plates from worker threads (viewer).
    std::unique_ptr<FrameAnalyses> analyses_;
    std::vector<AnalysisRequest> shownAnalyses_; // of the shown frame
    std::vector<AnalysisRequest> aheadAnalyses_; // of the frames after it
    bool waitForAnalyses_ = false;
    QTimer engineNotice_; // runs once from the start of a load; after it the notice is due
    bool engineLoading_ = false;
    // Of the imported files, for the Inspector, the composer and the export.
    QHash<QString, MediaFacts> mediaFacts_;
    QHash<QString, AlphaMode> mediaAlpha_; // files that say how their alpha is stored
    // Viewer handles of the mask node selected on the Effects page (shown
    // in viewers that follow the current frame), and that node's id.
    ViewerTools* viewerTools_ = nullptr;
    std::unique_ptr<RotoEditor> rotoEditor_;
    std::unique_ptr<FocusPicker> focusPicker_;
    std::unique_ptr<ObjectPicker> objectPicker_;
    OfxLibrary* plugins_ = nullptr;
    ScriptRunner* scripts_ = nullptr;
    ScriptConsole* scriptConsole_ = nullptr;
    QDockWidget* scriptDock_ = nullptr;
    std::unique_ptr<RenderJobs> renderJobs_;
    std::unique_ptr<GradeTools> gradeTools_;
    std::unique_ptr<FrameGrabber> frameGrabber_; // for both; gone before them
    std::shared_ptr<MaskOverlay> maskOverlay_;
    int maskOverlayNode_ = 0;
    // Camera Tracker (2D): analysis panel (Effects page, under the parameters),
    // its controller (background analysis) and the viewer overlay of the
    // selected tracker node (region handles, tracked frame, vectors).
    TrackerPanel* trackerPanel_ = nullptr;
    TrackingController* trackingController_ = nullptr;
    std::shared_ptr<TrackerOverlay> trackerOverlay_;
    int trackerOverlayNode_ = 0;
    // The track the overlay shows, resolved (a loaded track carries only the
    // measured pairs), cached by the node's track pointer.
    std::shared_ptr<const MotionTrack> trackerOverlaySource_;
    std::shared_ptr<MotionTrack> trackerOverlayTrack_;
    // Camera Tracker (3D): analysis panel, controller and viewer overlay.
    CameraTrackerPanel* cameraTrackerPanel_ = nullptr;
    CameraTrackingController* cameraTrackingController_ = nullptr;
    std::shared_ptr<CameraTrackOverlay> cameraTrackOverlay_;
    // Simulations: the bakes and the panel of the selected one.
    SimulationPanel* simulationPanel_ = nullptr;
    SimulationController* simulationController_ = nullptr;
    // Planar Tracker: tools and background analysis; the corners it shares with
    // a Corner Pin, the grid of a Grid Warp, and the node they belong to.
    PlanarTrackerPanel* planarTrackerPanel_ = nullptr;
    PlanarTrackingController* planarTrackingController_ = nullptr;
    std::shared_ptr<CornersOverlay> cornersOverlay_;
    std::shared_ptr<WarpGridOverlay> gridOverlay_;
    int surfaceOverlayNode_ = 0;
    // Inspector: the fade or transition selected on the timeline.
    EdgeEffectPanel* edgeEffectPanel_ = nullptr;
    ClipInspector* clipInspector_ = nullptr;
    // Playhead frame of the viewer (for time-dependent effects).
    int currentTimelineFrame_ = 0;
    int composedFrame_ = -1; // timeline frame the shown picture was composed for
    // GPU descriptor of the current still (packed RGBA), reused while the
    // same image is shown.
    std::shared_ptr<const VideoFrameDescriptor> stillFrame_;
    qint64 stillFrameKey_ = 0;
    WorkspaceArea* workspaceArea_ = nullptr;
    PageBar* pageBar_ = nullptr;
    ColorPanel* colorPanel_ = nullptr;
    // Scopes dock (Color page header button, Window menu).
    ScopesPanel* scopesPanel_ = nullptr;
    CaptionPanel* captionPanel_ = nullptr;
    QDockWidget* scopesDock_ = nullptr;
    // Before / after of the Color page; only while that page is shown.
    GradeCompare gradeCompare_;
    // The stage whose key the viewer shows, and of which clip; -1 = the picture.
    std::pair<int, int> shownKey() const;
    std::pair<int, int> composedKey_{-1, -1};
    EffectsPanel* effectsPanel_ = nullptr;
    CompositionWindow* compositionWindow_ = nullptr;
    int pinnedClipId_ = -1;
    int scopedClipId_ = -1;
    ClipTargets effectTargets_;
    // Hosts of the one timeline widget: Edit page (all tracks) and Audio
    // page (audio tracks beside mixer and surround room).
    QWidget* editTimelineHost_ = nullptr;
    QWidget* audioTimelineHost_ = nullptr;
    AudioMixerPanel* mixerPanel_ = nullptr;
    SpatialPanel* spatialPanel_ = nullptr;
    ProcessingPanel* processingPanel_ = nullptr;
    SoundBrowser* soundBrowser_ = nullptr; // none without the sound library
    RecordController* recording_ = nullptr;
    std::vector<LaneBin> laneBins_; // of one picture, its memory kept
    // Meters of the Audio page and the transport state of the page bar.
    QTimer* workspaceTimer_ = nullptr;
    // After restoreWorkspace(): a layout saved before there was this panel
    // does not say where it goes.
    void createMulticamDock();
    void showMulticamDock();
    qint64 mediaLengthUs(const QString& path) const; // 0: unknown, or a still
    void createMulticam(const QStringList& paths); // asks how
    std::optional<qint64> markerOf(const QString& path) const;
    void multicamsChanged();
    void refreshMulticam(); // the panel, after the playhead
    void switchAngle(int angle, bool wholeClip);
    MulticamGroups multicams_;
    MulticamPanel* multicamPanel_ = nullptr;
    QDockWidget* multicamDock_ = nullptr;
    bool multicamPlaced_ = false; // it has a place from an earlier session or this one
    bool multicamSplit_ = false;  // put beside the bin once
    CinemaMode* cinema_ = nullptr;
    std::unique_ptr<Autosave> autosave_; // null: startAutosave() was not called
    TimelineBook book_;
    TimelineTabs* timelineTabs_ = nullptr;
    QString projectPath_;
    bool projectDirty_ = false;
    bool loadingProject_ = false;
    bool currentViewerShowsVideo_ = false;
    bool currentViewerLoading_ = false;
    int nextViewportId_ = 1;
    QImage currentViewerImage_;
    // Unprocessed still image; currentViewerImage_ is its color-managed copy.
    QImage currentViewerSourceImage_;
    TimelineSettings timelineSettings_;
    // View > Viewer Precision; none = follows the timeline's bit depth.
    std::optional<VulkanWorkingPrecision> viewerPrecision_;
    Scene3DSettings scene3dSettings_;
    mutable qint64 colorCacheSourceKey_ = -1;
    mutable QImage colorCacheImage_;
    std::shared_ptr<const VideoFrameDescriptor> currentVideoFrame_;
    QWidget* mainViewerPanel_ = nullptr;
    // Central area: the render output (mainViewerPanel_) and, on the Effects
    // page, the Node Viewer beside it.
    QSplitter* viewerArea_ = nullptr;
    NodeViewerPanel* nodeViewer_ = nullptr;
    int nodeViewerNode_ = -1;  // endpoint shown (EffectStack::Unconnected = none)
    int nodeViewerClip_ = -1;  // the clip whose graph holds it
    QMainWindow* detachedViewerWindow_ = nullptr;
    QDockWidget* timelineDock_ = nullptr;
    QList<QDockWidget*> viewportDocks_;
    QList<ImageViewer*> viewportViewers_;
    ChannelView channelView_{ViewerChannel::Rgb, true};
    QHash<ImageViewer*, QComboBox*> viewportModes_;
    QHash<ImageViewer*, bool> viewportFollowsCurrent_;
    QList<QPointer<QComboBox>> viewerResolutionBoxes_;
    AdaptiveResolution adaptiveResolution_;
    DecodeLoad viewerLoad_; // of the frame shown last
    FramePace viewerPace_;
    QElapsedTimer viewerTime_;
    std::int64_t viewerFrameNs_ = 0; // a playing picture stands for, 0: paused
    std::shared_ptr<const MemoryTierManager> memory_;
    int previewScale_ = 1;
    ProxyMedia* proxies_ = nullptr;
    QToolButton* proxyProgress_ = nullptr; // status bar, a click cancels
    QHash<ImageViewer*, ViewportModeBar*> viewportBars_;
    QHash<ImageViewer*, SceneViewport*> viewportScenes_;
    QHash<ImageViewer*, QStackedWidget*> viewportStacks_;
    std::shared_ptr<const SceneRecipe> sceneAtOutput_;
    QSize clipRaster_; // what the effects of the shown clip run on (VideoFrameProcessing::clipRaster)
    // Inputs of the last updateSceneViews() (its early-out).
    struct SceneViewKey {
        int clip = -1;
        const EffectStack* graph = nullptr;
        int startFrame = 0;
        int sourceStartFrame = 0;
        int durationFrames = 0;
        std::int64_t playhead = 0;
        QSize picture;
        bool operator==(const SceneViewKey& o) const {
            return clip == o.clip && graph == o.graph && startFrame == o.startFrame &&
                   sourceStartFrame == o.sourceStartFrame && durationFrames == o.durationFrames &&
                   playhead == o.playhead && picture == o.picture;
        }
    };
    std::optional<SceneViewKey> sceneViewKey_;
    // The render type the shown 2D frame was composed with (viewerSimplified).
    bool composedSimplified_ = false;
    QMenu* viewportMenu_ = nullptr;
    QAction* newProjectAction_ = nullptr;
    QAction* openProjectAction_ = nullptr;
    QAction* saveProjectAction_ = nullptr;
    QAction* saveProjectAsAction_ = nullptr;
    QAction* importMediaAction_ = nullptr;
    QAction* exportAction_ = nullptr;
    QAction* exportAudioAction_ = nullptr;
    QAction* settingsAction_ = nullptr;
    QListWidget* assetList_ = nullptr;
    QLabel* fileNameValue_ = nullptr;
    QLabel* resolutionValue_ = nullptr;
    QLabel* formatValue_ = nullptr;
    QStringList assetPaths_;
    QHash<QString, QString> mediaTypes_;
    struct Exchanged {
        QStringList files;
        QStringList notes;
        QString error;
    };
    BackgroundTask<Exchanged> exchange_; // last: its thread ends first
};
