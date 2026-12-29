#include "MainWindow.h"

#include "Audio/RecordController.h"
#include "Captions/CaptionPanel.h"
#include "Effects/EffectNodeGraph.h"
#include "Media/ProxyMedia.h"
#include "Media/RelinkDialog.h"
#include "About/CrashReportsDialog.h"
#include "Multicam/MulticamPanel.h"
#include "Project/Autosave.h"
#include "Settings/SavingSettingsPage.h"
#include "Media/SequenceDialog.h"
#include "Project/TimelineTabs.h"
#include "Simulation/SimulationController.h"
#include "SourceMonitor/SourceMonitor.h"
#include "Tracking/CameraTrackingController.h"
#include "Tracking/PlanarTrackingController.h"
#include "Tracking/TrackingController.h"
#include "Viewer/FrameGrabber.h"
#include "Viewer/ImageViewer.h"
#include "Viewer/VideoPreview.h"
#include "Welcome/CinemaMode.h"
#include "Welcome/StudioDemo.h"
#include "Welcome/WelcomeDialog.h"
#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/Audio/Stream/AudioPeakCache.h"
#include "backend/ImageIO/ImageSequence.h"
#include "backend/Proxy/ProxyFile.h"

#include <QBrush>
#include <QCloseEvent>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QRandomGenerator>
#include <functional>
#include <QSettings>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTimer>

#include <utility>

// The project of the window: its media, its timelines, opening and saving.

QString MainWindow::projectTitle() const {
    const QString projectName = projectPath_.isEmpty()
        ? tr("Untitled") : QFileInfo(projectPath_).completeBaseName();
    return tr("Yosu VFX - %1%2")
        .arg(projectName, projectDirty_ ? QStringLiteral(" *") : QString());
}

void MainWindow::setProjectDirty(bool dirty) {
    projectDirty_ = dirty;
    setWindowTitle(projectTitle());
    if (autosave_ && !loadingProject_) {
        dirty ? autosave_->changed() : autosave_->settled();
    }
}

void MainWindow::removeSelectedMedia() {
    QListWidgetItem* item = assetList_->currentItem();
    if (!item) {
        return;
    }

    const QString path = item->data(Qt::UserRole).toString();
    const QString mediaType = item->data(Qt::UserRole + 1).toString();
    const int assetIndex = assetPaths_.indexOf(path);
    if (assetIndex < 0) {
        return;
    }

    delete assetList_->takeItem(assetList_->row(item));
    assetPaths_.removeAt(assetIndex);
    mediaTypes_.remove(path);
    peakCache_->cancel(path);
    if (sourceMonitor_->path() == path) {
        sourceMonitor_->clear();
        updateSourceMonitorVisibility();
    }
    timelineWidget_->removeMedia(path);
    book_.removeMedia(path);
    mediaFacts_.remove(path);
    proxies_->remove(path);
    if (videoPreview_->path() == path || videoPreview_->path() == ProxyFile::pathFor(path)) {
        videoPreview_->clear();
    } else if (mediaType == QStringLiteral("image") && !currentViewerShowsVideo_ &&
               fileNameValue_->text() == QFileInfo(path).fileName()) {
        setViewerImage({});
    }
    if (!assetList_->currentItem()) {
        updateInspector(QString(), QString(), 0, 0);
    }
    setProjectDirty(true);
}

// Another rate, range or rule for missing frames is another name.
void MainWindow::editSequence(const QString& path) {
    const QString changed = editSequenceDialog(this, path);
    if (!changed.isEmpty() && changed != path) {
        renameMedia({{path, changed}});
    }
}

void MainWindow::renameMedia(const QHash<QString, QString>& names) {
    const bool loading = std::exchange(loadingProject_, true);
    if (names.contains(sourceMonitor_->path())) {
        sourceMonitor_->clear();
        updateSourceMonitorVisibility();
    }
    if (TimelineProcessing processing = processing_; processing.effects.replaceMedia(names)) {
        setTimelineProcessing(processing, true);
    }
    timelineWidget_->replaceMedia(names);
    book_.replaceMedia(names);
    if (multicams_.replaceMedia(names)) {
        multicamPanel_->setGroups(multicams_);
    }
    for (int row = static_cast<int>(assetPaths_.size()) - 1; row >= 0; --row) {
        const QString path = assetPaths_.at(row);
        const auto name = names.constFind(path);
        if (name == names.cend()) {
            continue;
        }
        const QString type = mediaTypes_.take(path);
        const MediaFacts facts = mediaFacts_.take(path);
        mediaAlpha_.remove(path);
        proxies_->remove(path);
        if (mediaTypes_.contains(*name)) { // that file is in the bin already
            assetPaths_.removeAt(row);
            delete assetList_->takeItem(row);
            continue;
        }
        assetPaths_[row] = *name;
        mediaTypes_.insert(*name, type);
        mediaFacts_[*name].identity = facts.identity;
        assetList_->item(row)->setData(Qt::UserRole, *name);
        assetList_->item(row)->setText(MediaAddress::displayName(*name));
        loadMedia(row);
    }
    loadingProject_ = loading;
    if (const QListWidgetItem* item = assetList_->currentItem()) {
        const QString path = item->data(Qt::UserRole).toString();
        updateInspectorForMedia(path, mediaTypes_.value(path));
    }
    timelineWidget_->seekToFrame(timelineWidget_->playheadFrame());
    refreshViewersAfterPipelineChange();
    setProjectDirty(true);
}

void MainWindow::separateGraphNodes() {
    std::vector<std::pair<int, EffectStack>> updates;
    for (const TimelineClip& clip : timelineWidget_->clips()) {
        if (clip.effects) {
            EffectStack stack = *clip.effects;
            if (EffectNodeGraph::separate(stack)) {
                updates.emplace_back(clip.id, std::move(stack));
            }
        }
    }
    for (auto& [id, stack] : updates) {
        timelineWidget_->setClipEffects(id, std::make_shared<const EffectStack>(std::move(stack)));
    }
}

void MainWindow::moveTimelineEffectsIntoClips() {
    if (processing_.effects.isEmpty()) {
        return;
    }
    const EffectStack legacy = processing_.effects;
    std::vector<std::pair<int, EffectStack>> updates;
    for (const TimelineClip& clip : timelineWidget_->clips()) {
        if (!timelineWidget_->timeline().isVideoClip(clip)) {
            continue;
        }
        EffectStack stack = clip.effects ? *clip.effects : EffectStack();
        bool connected = false;
        const std::vector<int> path = legacy.renderPath(&connected);
        for (const int index : path) {
            EffectInstance instance = legacy.instances()[static_cast<std::size_t>(index)];
            instance.nodeId = 0;
            instance.placed = false;
            stack.append(std::move(instance));
        }
        updates.emplace_back(clip.id, std::move(stack));
    }
    for (auto& [id, stack] : updates) {
        timelineWidget_->setClipEffects(id, std::make_shared<const EffectStack>(std::move(stack)));
    }
    TimelineProcessing processing = processing_;
    processing.effects = EffectStack();
    setTimelineProcessing(processing, true);
    statusBar()->showMessage(
        tr("Timeline-wide effects were moved into the graph of each video clip."), 6000);
}

bool MainWindow::confirmDiscardChanges() {
    recording_->finish(); // a take is a change
    if (!projectDirty_) {
        return true;
    }
    QMessageBox prompt(this);
    prompt.setWindowTitle(tr("Unsaved Project"));
    prompt.setText(tr("Save changes to the current project?"));
    prompt.addButton(QMessageBox::Save);
    prompt.addButton(QMessageBox::Discard);
    prompt.addButton(QMessageBox::Cancel);
    prompt.setDefaultButton(QMessageBox::Save);
    prompt.exec();
    const QMessageBox::StandardButton selection =
        prompt.standardButton(prompt.clickedButton());
    if (selection == QMessageBox::Save) {
        return saveProject();
    }
    return selection == QMessageBox::Discard;
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (cinema_) {
        cinema_->end(); // the workspace is saved as the user arranged it
    }
    if (confirmDiscardChanges()) {
        saveWorkspace();
        event->accept();
    } else {
        event->ignore();
    }
}


// --- Timelines --------------------------------------------------------------------

TimelineTabs* MainWindow::createTimelineTabs() {
    TimelineTabs::Handlers handlers;
    handlers.open = [this](int index) { openTimeline(index); };
    handlers.add = [this] {
        auto record = std::make_shared<TimelineRecord>();
        record->settings = timelineSettings_;
        record->model.setFrameRate(timelineSettings_.frameRate);
        addTimeline(book_.open(), tr("Timeline 1"), std::move(record));
    };
    handlers.duplicate = [this](int index) {
        addTimeline(index, book_.name(index), index == book_.open() ? currentRecord() : book_.record(index));
    };
    handlers.rename = [this](int index, const QString& name) {
        book_.rename(index, name);
        timelinesChanged();
    };
    handlers.move = [this](int from, int to) {
        book_.move(from, to);
        timelinesChanged();
    };
    handlers.remove = [this](int index) { askRemoveTimeline(index); };
    return new TimelineTabs(std::move(handlers), timelineWidget_);
}

void MainWindow::timelinesChanged() {
    timelineTabs_->show(book_.names(), book_.open());
    setProjectDirty(true);
}

std::shared_ptr<const TimelineRecord> MainWindow::currentRecord() const {
    return std::make_shared<const TimelineRecord>(
        TimelineRecord{timelineWidget_->timeline(), timelineWidget_->targets(), timelineSettings_, processing_});
}

void MainWindow::addTimeline(int behind, const QString& name, std::shared_ptr<const TimelineRecord> record) {
    book_.insert(behind, name, std::move(record));
    openTimeline(behind + 1);
    timelinesChanged();
}

void MainWindow::askRemoveTimeline(int index) {
    if (book_.count() > 1 &&
        QMessageBox::question(this, tr("Delete Timeline"),
                              tr("Delete \"%1\" with everything on it? This cannot be undone.\nThe media stay in the project.").arg(book_.name(index)),
                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes) {
        removeTimeline(index);
    }
}

void MainWindow::removeTimeline(int index) {
    if (book_.count() < 2) {
        return;
    }
    if (index == book_.open()) {
        openTimeline(index + 1 < book_.count() ? index + 1 : index - 1);
    }
    book_.remove(index);
    timelinesChanged();
}

void MainWindow::openTimeline(int index) {
    if (index < 0 || index >= book_.count() || index == book_.open()) {
        return;
    }
    recording_->finish(); // the take belongs to the timeline it was made on
    TimelineBook::Parked next = book_.take(index);
    const TimelineSettings settings = timelineSettings_;
    const TimelineProcessing processing = processing_;
    TimelineWidget::State state = showTimeline(*next.record, std::move(next.history), next.zoom, next.scroll);
    book_.open(index, {std::make_shared<const TimelineRecord>(TimelineRecord{std::move(state.model), state.targets, settings, processing}),
                       std::move(state.history), state.zoom, state.scroll});
    timelineTabs_->show(book_.names(), book_.open());
    setProjectDirty(true); // the project opens where it was left
}

TimelineWidget::State MainWindow::showTimeline(const TimelineRecord& record, std::optional<TimelineHistory> history, double zoom,
                                               const QPoint& scroll) {
    const bool loading = std::exchange(loadingProject_, true);
    dropBackgroundResults();
    timelineMixer_->stop();
    timelineMixer_->setClips({});
    pinnedClipId_ = -1;
    preparedCutFrame_ = -1;
    sceneViewKey_.reset();
    TimelineWidget::State previous = timelineWidget_->exchange(
        {record.model, std::make_shared<const AudioMix>(record.processing.audioMix), record.targets, std::move(history), zoom, scroll});
    if (record.settings != timelineSettings_) {
        applyTimelineSettings(record.settings);
    } else {
        timelineWidget_->setTimecode(record.settings.dropFrame, record.settings.startTimecode);
    }
    setTimelineProcessing(record.processing, true);
    loadingProject_ = loading;
    return previous;
}

// --- Project ----------------------------------------------------------------------

ProjectSnapshot MainWindow::snapshot() const {
    ProjectSnapshot project;
    project.media.reserve(assetPaths_.size());
    for (const QString& path : assetPaths_) {
        MediaIdentity identity;
        if (const auto facts = mediaFacts_.constFind(path); facts != mediaFacts_.cend()) {
            identity = facts->identity;
        }
        project.media.append({path, mediaTypes_.value(path), std::move(identity)});
    }
    for (int index = 0; index < book_.count(); ++index) {
        project.timelines.push_back({book_.name(index), index == book_.open() ? currentRecord() : book_.record(index)});
    }
    project.open = book_.open();
    project.multicams = multicams_.toJson();
    project.scene3d = scene3dSettings_;
    return project;
}

// Of the open timeline and of every file it names, as they are now.
QByteArray MainWindow::exportIdentity() const {
    const ProjectDocument document = snapshot().toDocument(QString());
    const ProjectTimeline& timeline = document.current();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const std::function<void(const QJsonValue&)> files = [&](const QJsonValue& value) {
        if (value.isObject()) {
            const QJsonObject object = value.toObject();
            for (const QJsonValue& each : object) {
                files(each);
            }
        } else if (value.isArray()) {
            const QJsonArray array = value.toArray();
            for (const QJsonValue& each : array) {
                files(each);
            }
        } else if (const QString text = value.toString(); text.size() > 3 && text.size() < 1024 && (text.contains(QLatin1Char('/')) || text.contains(QLatin1Char('\\')))) {
            if (const QFileInfo file(text); file.isFile()) {
                hash.addData(QStringLiteral("%1|%2|%3").arg(text).arg(file.size()).arg(file.lastModified().toMSecsSinceEpoch()).toUtf8());
            }
        }
    };
    for (const QJsonObject& part : {QJsonObject{{QStringLiteral("clips"), timeline.clips}}, timeline.editing, timeline.settings, timeline.processing,
                                    QJsonObject{{QStringLiteral("multicams"), document.multicams}}, document.scene3d}) {
        hash.addData(QJsonDocument(part).toJson(QJsonDocument::Compact));
        files(part);
    }
    return hash.result();
}

bool MainWindow::saveProjectTo(const QString& path) {
    QString error;
    const bool written = writeProject(path, &error);
    if (!written) {
        QMessageBox::warning(this, tr("Could not save project"), error);
    }
    return written;
}

bool MainWindow::writeProject(const QString& path, QString* error) {
    if (!snapshot().toDocument(QFileInfo(path).completeBaseName()).save(path, error)) {
        return false;
    }
    projectPath_ = path;
    setProjectDirty(false);
    statusBar()->showMessage(tr("Project saved: %1").arg(QFileInfo(path).fileName()), 5000);
    return true;
}

bool MainWindow::saveProject() {
    return projectPath_.isEmpty() ? saveProjectAs() : saveProjectTo(projectPath_);
}

bool MainWindow::saveProjectAs() {
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Save Project"), projectPath_, ProjectDocument::fileDialogFilter());
    return !path.isEmpty() && saveProjectTo(ProjectDocument::withProjectExtension(path));
}

// Clip and node ids begin at 1 in every timeline: what was worked out for the last
// one would find a place in this one.
void MainWindow::dropBackgroundResults() {
    simulationController_->projectChanged();
    trackingController_->projectChanged();
    planarTrackingController_->projectChanged();
    cameraTrackingController_->projectChanged();
    captionPanel_->projectChanged();
    frameGrabber_->drop();
}

void MainWindow::newProject() {
    if (confirmDiscardChanges()) {
        showProject(emptyProject(), {});
    }
}

ProjectSnapshot MainWindow::emptyProject() {
    ProjectSnapshot project;
    TimelineRecord timeline;
    timeline.settings = TimelineSettings::lastAccepted();
    timeline.model.setFrameRate(timeline.settings.frameRate);
    project.timelines.push_back({{}, std::make_shared<const TimelineRecord>(std::move(timeline))});
    project.scene3d = Scene3DSettings::lastAccepted();
    return project;
}

void MainWindow::welcome() {
    if (!projectDirty_ && WelcomeDialog::wantedAtStart()) { // not over recovered work
        (new WelcomeDialog({[this] { playStudioDemo(); }, [this] { openProject(); }}, this))->open();
    }
}

bool MainWindow::playStudioDemo() {
    if (!confirmDiscardChanges()) {
        return false;
    }
    showProject(StudioDemo::project(), {});
    if (!cinema_) {
        cinema_ = new CinemaMode(this);
    }
    auto* const watch = new QTimer(cinema_);
    // It begins with its first picture: on a new computer the driver compiles for seconds.
    connect(watch, &QTimer::timeout, this, [this, begun = false]() mutable {
        if (!begun) {
            begun = imageViewer_->isUpToDate();
            if (begun) {
                timelineWidget_->togglePlayback();
            }
        } else if (!timelineWidget_->isPlaybackActive()) {
            cinema_->end();
        }
    });
    cinema_->begin(imageViewer_, [this, watch] {
        watch->stop(); // it would end the next one before it is gone
        watch->deleteLater();
        if (timelineWidget_->isPlaybackActive()) {
            timelineWidget_->togglePlayback();
        }
        statusBar()->showMessage(tr("The studio demo is open: double-click a clip to see its nodes, save it as a project of your own."), 12000);
    });
    timelineWidget_->seekToFrame(0);
    watch->start(50);
    return true;
}

void MainWindow::openProject() {
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open Project"), projectPath_,
        ProjectDocument::fileDialogFilter());
    if (!path.isEmpty()) {
        openProjectPath(path);
    }
}

std::optional<ProjectSnapshot> MainWindow::askedProject(const QString& path) {
    QString error;
    std::optional<ProjectSnapshot> project = readProject(path, &error);
    if (!project) {
        QMessageBox::warning(this, tr("Could not open project"), error);
    }
    return project;
}

std::optional<ProjectSnapshot> MainWindow::readProject(const QString& path, QString* error) {
    ProjectDocument document;
    if (!ProjectDocument::load(path, &document, error)) {
        return std::nullopt;
    }
    std::optional<ProjectSnapshot> project = ProjectSnapshot::read(document, error);
    if (!project) {
        return std::nullopt;
    }
    if (document.scene3d.isEmpty()) {
        project->scene3d = Scene3DSettings::lastAccepted(); // saved before they existed
    }
    return project;
}

bool MainWindow::openProjectPath(const QString& path) {
    std::optional<ProjectSnapshot> project = askedProject(path);
    if (!project || !confirmDiscardChanges()) {
        return false;
    }
    showProject(std::move(*project), path);
    statusBar()->showMessage(tr("Project opened: %1").arg(QFileInfo(path).fileName()), 5000);
    return true;
}

void MainWindow::showProject(ProjectSnapshot project, const QString& path) {
    loadingProject_ = true;
    sourceMonitor_->clear();
    updateSourceMonitorVisibility();
    videoPreview_->clear();
    proxies_->clear();
    peakCache_->cancelAll();
    timelineWidget_->clearMediaRegistry();
    assetList_->clear();
    assetPaths_.clear();
    mediaTypes_.clear();
    mediaFacts_.clear();
    mediaAlpha_.clear();
    partnerStills_.clear();
    adoptedMedia_.clear();
    setViewerImage({});
    applyScene3DSettings(project.scene3d);
    multicams_ = MulticamGroups::fromJson(project.multicams);
    // Copied clips know the groups only of the project they are from.
    timelineWidget_->setProjectKey(QRandomGenerator::global()->generate64() | 1U);

    const std::shared_ptr<const TimelineRecord> open = project.timelines[static_cast<std::size_t>(project.open)].record;
    book_.reset(std::move(project.timelines), project.open);
    timelineTabs_->show(book_.names(), book_.open());
    showTimeline(*open, std::nullopt, 0.0, {});
    moveTimelineEffectsIntoClips();
    separateGraphNodes();

    bool allThere = true;
    timelineWidget_->setCompletesSound(open->withoutSound);
    for (const ProjectMediaEntry& entry : project.media) {
        if (addMediaBinItem(entry.filePath, entry.type)) {
            mediaFacts_[entry.filePath].identity = entry.identity; // still known while the file is missing
            allThere = loadMedia(static_cast<int>(assetPaths_.size()) - 1) && allThere;
        }
    }

    timelineWidget_->setCompletesSound(false);
    multicamPanel_->setGroups(multicams_);
    projectPath_ = path;
    timelineWidget_->clearHistory();
    loadingProject_ = false;
    setProjectDirty(false);
    timelineWidget_->seekToFrame(timelineWidget_->playheadFrame()); // now that all media are known
    if (!allThere) {
        showMissingMedia();
    }
}

bool MainWindow::loadMedia(int row) {
    const QString path = assetPaths_.at(row);
    const QString type = mediaTypes_.value(path);
    bool there = ImageSequence::isOnDisk(path);
    if (there && type == QStringLiteral("image")) {
        const StillImageReader::Picture picture = StillImageReader::read(path);
        there = picture.ok();
        if (there) {
            registerStill(path, picture);

        }
    } else if (there && type == QStringLiteral("audio")) {
        registerAudioMedia(path);
    } else if (there) {
        timelineWidget_->registerVideoMedia(path, FrameRate(0, 1), 0);
        addProxyOf(path);
        probeVideoDuration(path);
    }
    markMissing(row, !there);
    return there;
}

void MainWindow::markMissing(int row, bool missing) {
    QListWidgetItem* item = assetList_->item(row);
    const QString path = item->data(Qt::UserRole).toString();
    item->setData(Qt::ForegroundRole, missing ? QVariant(QBrush(QColor(224, 108, 90))) : QVariant());
    item->setToolTip(missing ? tr("Missing: %1").arg(path) : path);
}

void MainWindow::showMissingMedia() {
    std::vector<MissingMedia> missing;
    for (const QString& path : assetPaths_) {
        if (!ImageSequence::isOnDisk(path)) {
            missing.push_back({path, mediaTypes_.value(path), mediaFacts_.value(path).identity});
        }
    }
    if (missing.empty()) {
        statusBar()->showMessage(tr("No media are missing."), 4000);
        return;
    }
    RelinkDialog dialog(std::move(missing), projectPath_.isEmpty() ? QString() : QFileInfo(projectPath_).absolutePath(), this);
    if (dialog.exec() == QDialog::Accepted) {
        renameMedia(dialog.names());
        statusBar()->showMessage(tr("%n media relinked.", nullptr, static_cast<int>(dialog.names().size())), 6000);
    }
}

// --- Autosave and recovery --------------------------------------------------------

void MainWindow::startAutosave(const QString& root) {
    Autosave::Host host;
    host.snapshot = [this] { return snapshot(); };
    host.project = [this] { return projectPath_; };
    host.busy = [this] { return loadingProject_ || timelineWidget_->isDragging(); };
    host.failed = [this](const QString& error) { statusBar()->showMessage(tr("Autosave failed: %1").arg(error), 10000); };
    autosave_ = std::make_unique<Autosave>(root, std::move(host));
    autosave_->setMinutes(SavingSettingsPage::loadMinutes(QSettings()));
}

void MainWindow::offerRecovery(const QString& crashReports) {
    const bool crashed = CrashReportsDialog::hasNew(crashReports);
    const std::vector<AutosaveStore::Recoverable> sessions = AutosaveStore::recoverable(autosave_->root());
    if (sessions.empty() && !crashed) {
        return;
    }
    QMessageBox question(this);
    question.setObjectName(QStringLiteral("recoveryQuestion"));
    question.setWindowTitle(tr("Yosu VFX ended unexpectedly"));
    QPushButton* recover = nullptr;
    if (sessions.empty()) {
        question.setText(tr("No unsaved edits were lost."));
    } else {
        const AutosaveStore::Recoverable& last = sessions.front();
        question.setText(tr("\"%1\" has edits that were not saved. They can be recovered as they were on %2.")
                             .arg(last.project.isEmpty() ? tr("Untitled") : QFileInfo(last.project).completeBaseName(),
                                  QLocale().toString(last.version.time, QLocale::ShortFormat)));
        recover = question.addButton(tr("Recover"), QMessageBox::AcceptRole);
        question.setDefaultButton(recover);
    }
    QPushButton* report = crashed ? question.addButton(tr("Show Crash Report"), QMessageBox::HelpRole) : nullptr;
    question.addButton(sessions.empty() ? tr("Close") : tr("Do Not Recover"), QMessageBox::RejectRole);
    if (report) { // to read it does not answer the question
        report->disconnect();
        connect(report, &QPushButton::clicked, &question, [this, crashReports] { CrashReportsDialog(crashReports, this).exec(); });
    }
    question.exec();
    if (sessions.empty()) {
        return;
    }
    // An older run that crashed as well is asked about at the next start.
    if (recover && question.clickedButton() == recover && openVersion(sessions.front().version.path, sessions.front().project)) {
        autosave_->saveNow(); // under this session, before the old one goes
        autosave_->finish();
    } else if (recover && question.clickedButton() == recover) {
        return; // it could not be read: it stays
    }
    AutosaveStore::forget(sessions.front());
}

bool MainWindow::openVersion(const QString& version, const QString& project) {
    std::optional<ProjectSnapshot> state = askedProject(version);
    if (!state || !confirmDiscardChanges()) {
        return false;
    }
    showProject(std::move(*state), project);
    setProjectDirty(true);
    statusBar()->showMessage(tr("Restored. Save the project to keep it."), 8000);
    return true;
}

QMenu* MainWindow::createVersionMenu(QMenu* parent) {
    auto* menu = new QMenu(tr("Restore Version"), parent);
    menu->setObjectName(QStringLiteral("restoreVersionMenu"));
    connect(menu, &QMenu::aboutToShow, this, [this, menu] {
        menu->clear();
        for (const AutosaveStore::Version& version : AutosaveStore::versions(autosave_ ? autosave_->root() : QString(), projectPath_)) {
            menu->addAction(QLocale().toString(version.time, QStringLiteral("ddd dd MMM yyyy  HH:mm:ss")), this,
                            [this, path = version.path] { openVersion(path, projectPath_); });
        }
        if (menu->isEmpty()) {
            menu->addAction(projectPath_.isEmpty() ? tr("Save the project first") : tr("No versions yet"))->setEnabled(false);
        }
    });
    return menu;
}
