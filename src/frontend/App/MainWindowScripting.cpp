#include "MainWindow.h"

#include "Audio/RecordController.h"
#include "Export/VideoExport.h"
#include "Project/TimelineTabs.h"
#include "Scripting/GraphScript.h"
#include "Scripting/RenderJobs.h"
#include "Scripting/ScriptArguments.h"
#include "Scripting/ScriptConsole.h"
#include "Scripting/ScriptRunner.h"
#include "Scripting/TimelineScript.h"
#include "Simulation/SimulationController.h"
#include "Workspace/ScrollPanel.h"
#include "backend/Files/ProgramFiles.h"
#include "backend/ImageIO/ImageSequence.h"

#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDockWidget>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QStandardPaths>
#include <QStatusBar>
#include <QUrl>

#include <utility>

// Python scripts: the menu, the console, and the project as they see it.

namespace {

QString userScripts() { return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/Scripts"); }

const char* stateName(RenderJobs::State state) {
    switch (state) {
    case RenderJobs::State::Waiting: return "waiting";
    case RenderJobs::State::Running: return "running";
    case RenderJobs::State::Done: return "done";
    case RenderJobs::State::Failed: return "failed";
    case RenderJobs::State::Cancelled: break;
    }
    return "cancelled";
}

} // namespace

void MainWindow::createScripting(QMenu* menu) {
    ScriptRunner::Host runner;
    runner.answer = [this](const QString& call, const QJsonObject& arguments, QString* error) { return answerScript(call, arguments, error); };
    runner.print = [this](const QString& text, bool error) {
        scriptConsole_->print(text, error);
        if (error) {
            showScriptConsole();
        }
    };
    runner.stateChanged = [this] { scriptConsole_->showState(scripts_->isRunning(), ScriptRunner::python()); };
    scripts_ = new ScriptRunner(std::move(runner), this);
    renderJobs_ = std::make_unique<RenderJobs>([this](const RenderJobs::Job& job) {
        const QString file = QFileInfo(job.path).fileName();
        switch (job.state) {
        case RenderJobs::State::Running: statusBar()->showMessage(tr("Exporting %1 …").arg(file)); break;
        case RenderJobs::State::Done: statusBar()->showMessage(tr("Video exported: %1").arg(file), 6000); break;
        case RenderJobs::State::Failed: statusBar()->showMessage(tr("%1 could not be exported: %2").arg(file, job.message), 10000); break;
        default: statusBar()->clearMessage(); break;
        }
    });

    ScriptConsole::Host console;
    console.run = [this](const QString& code) { scripts_->run(code); };
    console.openFile = [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Run Script"), userScripts(), tr("Python scripts (*.py)"));
        if (!path.isEmpty()) {
            scripts_->runFile(path);
        }
    };
    console.stop = [this] { scripts_->stop(); };
    console.choosePython = [this] {
        const QString program = QFileDialog::getOpenFileName(this, tr("Choose Python"), QFileInfo(ScriptRunner::python()).path(),
#ifdef _WIN32
                                                             tr("Python (python.exe)"));
#else
                                                             tr("Python (python3*)"));
#endif
        if (!program.isEmpty()) {
            scripts_->stop(); // the next script starts the new one
            ScriptRunner::choosePython(program);
            scriptConsole_->showState(false, program);
        }
    };
    scriptConsole_ = new ScriptConsole(std::move(console), this);
    scriptDock_ = new QDockWidget(tr("Script Console"), this);
    scriptDock_->setObjectName(QStringLiteral("scriptDock"));
    scriptDock_->setWidget(new ScrollPanel(ScrollPanel::Kind::Panel, scriptConsole_, scriptDock_));
    if (!restoreDockWidget(scriptDock_)) {
        addDockWidget(Qt::BottomDockWidgetArea, scriptDock_);
        scriptDock_->hide();
    }
    connect(scriptDock_, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (visible) {
            scriptConsole_->showState(scripts_->isRunning(), ScriptRunner::python());
        }
    });
    menu->setObjectName(QStringLiteral("scriptMenu"));
    connect(menu, &QMenu::aboutToShow, this, [this, menu] { fillScriptMenu(menu); });
    fillScriptMenu(menu); // an empty menu does not open on macOS
}

void MainWindow::showScriptConsole() {
    scriptDock_->show();
    scriptDock_->raise();
}

// Those of the user, of the project (a folder Scripts beside its file) and of the program.
void MainWindow::fillScriptMenu(QMenu* menu) {
    menu->clear();
    menu->addAction(tr("Script Console"), this, [this] { showScriptConsole(); })->setObjectName(QStringLiteral("scriptConsoleAction"));
    menu->addAction(tr("Open Scripts Folder"), this, [this] {
        if (!QDir().mkpath(userScripts()) || !QDesktopServices::openUrl(QUrl::fromLocalFile(userScripts()))) {
            statusBar()->showMessage(tr("Nothing opens %1.").arg(QDir::toNativeSeparators(userScripts())), 5000);
        }
    });
    const auto section = [this, menu](const QString& title, const QString& folder) {
        const QFileInfoList files = QDir(folder).entryInfoList({QStringLiteral("*.py")}, QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase);
        if (folder.isEmpty() || files.isEmpty()) {
            return;
        }
        menu->addSection(title);
        for (const QFileInfo& file : files) {
            QAction* const action = menu->addAction(file.completeBaseName().replace(QLatin1Char('&'), QStringLiteral("&&")), this, [this, path = file.absoluteFilePath()] {
                scripts_->runFile(path);
            });
            action->setToolTip(QDir::toNativeSeparators(file.absoluteFilePath()));
        }
    };
    section(tr("Your Scripts"), userScripts());
    section(tr("Project"), projectPath_.isEmpty() ? QString() : QFileInfo(projectPath_).dir().filePath(QStringLiteral("Scripts")));
    section(tr("Examples"), ProgramFiles::resource(QStringLiteral("scripting")));
}

// One question of a script. What can take long goes on in the background (exports);
// the rest costs what the same command of the user does.
QJsonValue MainWindow::answerScript(const QString& call, const QJsonObject& values, QString* error) {
    const ScriptArguments of(values);
    // Another one than the open one is opened first, as in the tabs.
    const auto openIndex = [this, &of] {
        const int index = of.whole("index", 0, book_.count() - 1, book_.open());
        openTimeline(index);
        return index;
    };
    const auto clip = [this, &of]() -> const TimelineClip& {
        const TimelineClip* found = timelineWidget_->timeline().clipById(of.whole("clip"));
        if (!found || !timelineWidget_->timeline().isVideoClip(*found)) {
            throw ScriptError{tr("There is no such clip with a picture.")};
        }
        return *found;
    };
    const auto mayDiscard = [this, &of] {
        if (projectDirty_ && !of.on("discard", false)) {
            throw ScriptError{tr("The project has changes that are not saved. Save it, or say discard_changes=True.")};
        }
        recording_->finish();
    };

    using Answer = std::function<QJsonValue()>;
    struct Call {
        const char* name;
        bool changes; // not while the user is in the middle of something
        Answer answer;
    };
    const Call calls[] = {
        {"project.info", false, [&]() -> QJsonValue {
             QJsonArray media;
             for (const QString& path : std::as_const(assetPaths_)) {
                 const std::optional<SourceRange> source = timelineWidget_->sourceOf(path);
                 const FrameRate rate = source ? source->rate : FrameRate(0, 1);
                 media.append(QJsonObject{{QStringLiteral("path"), path},
                                          {QStringLiteral("type"), mediaTypes_.value(path)},
                                          {QStringLiteral("frames"), source && rate.isValid() ? source->duration : 0},
                                          {QStringLiteral("rate"), rate.isValid() ? QJsonValue(rate.framesPerSecond()) : QJsonValue()}});
             }
             return QJsonObject{{QStringLiteral("name"), projectPath_.isEmpty() ? tr("Untitled") : QFileInfo(projectPath_).completeBaseName()},
                                {QStringLiteral("path"), projectPath_},
                                {QStringLiteral("changed"), projectDirty_},
                                {QStringLiteral("media"), media},
                                {QStringLiteral("timelines"), QJsonArray::fromStringList(book_.names())},
                                {QStringLiteral("open"), book_.open()}};
         }},
        {"project.open", true, [&]() -> QJsonValue {
             QString why;
             std::optional<ProjectSnapshot> project = readProject(of.text("path"), &why);
             if (!project) {
                 throw ScriptError{why};
             }
             mayDiscard();
             showProject(std::move(*project), of.text("path"));
             return true;
         }},
        {"project.new", true, [&]() -> QJsonValue {
             mayDiscard();
             showProject(emptyProject(), {});
             return true;
         }},
        {"project.save", true, [&]() -> QJsonValue {
             QString path = of.text("path", {});
             path = path.isEmpty() ? projectPath_ : ProjectDocument::withProjectExtension(path);
             if (path.isEmpty()) {
                 throw ScriptError{tr("The project has no file yet: say where to save it.")};
             }
             QString why;
             if (!writeProject(path, &why)) {
                 throw ScriptError{why};
             }
             return true;
         }},
        {"project.import", true, [&]() -> QJsonValue {
             QStringList paths;
             for (const QJsonValue& path : of.value("paths").toArray()) {
                 if (!ImageSequence::isOnDisk(path.toString())) {
                     throw ScriptError{tr("%1 does not exist.").arg(path.toString())};
                 }
                 paths.append(path.toString());
             }
             QJsonArray names;
             for (const QString& path : ImageSequence::grouped(paths)) {
                 QString why;
                 const QString name = importMediaPath(path, &why);
                 if (name.isEmpty()) {
                     throw ScriptError{why};
                 }
                 names.append(name);
             }
             return names;
         }},
        {"project.undo", true, [&]() -> QJsonValue { stepHistory(false); return true; }},
        {"project.redo", true, [&]() -> QJsonValue { stepHistory(true); return true; }},
        {"timeline.info", true, [&]() -> QJsonValue {
             openIndex();
             QJsonObject info = TimelineScript::describe(timelineWidget_->timeline());
             const FrameRate& rate = timelineWidget_->frameRate();
             info.insert(QStringLiteral("rate"), QJsonArray{static_cast<double>(rate.num), static_cast<double>(rate.den)});
             info.insert(QStringLiteral("size"), QJsonArray{timelineSettings_.resolution.width(), timelineSettings_.resolution.height()});
             return info;
         }},
        {"timeline.open", true, [&]() -> QJsonValue { return openIndex(); }},
        {"timeline.create", true, [&]() -> QJsonValue {
             auto record = std::make_shared<TimelineRecord>();
             record->settings = timelineSettings_;
             if (of.has("rate")) {
                 const std::vector<int> rate = of.wholes("rate", 1, 1'000'000);
                 if (rate.size() != 2) {
                     throw ScriptError{tr("\"rate\" is a fraction such as (24000, 1001).")};
                 }
                 record->settings.frameRate = FrameRate(rate[0], rate[1]);
             }
             if (of.has("size")) {
                 const std::vector<int> size = of.wholes("size", TimelineSettings::MinimumDimension, TimelineSettings::MaximumDimension);
                 if (size.size() != 2) {
                     throw ScriptError{tr("\"size\" is (width, height).")};
                 }
                 record->settings.resolution = QSize(size[0], size[1]);
             }
             if (!record->settings.isValid()) {
                 throw ScriptError{tr("A timeline cannot have this rate or size.")};
             }
             record->model.setFrameRate(record->settings.frameRate);
             const int behind = book_.count() - 1;
             addTimeline(behind, of.text("name"), std::move(record));
             return behind + 1;
         }},
        {"timeline.rename", true, [&]() -> QJsonValue {
             book_.rename(of.whole("index", 0, book_.count() - 1), of.text("name"));
             timelinesChanged();
             return true;
         }},
        {"timeline.remove", true, [&]() -> QJsonValue {
             if (book_.count() < 2) {
                 throw ScriptError{tr("The last timeline stays.")};
             }
             removeTimeline(of.whole("index", 0, book_.count() - 1));
             return true;
         }},
        {"timeline.seek", true, [&]() -> QJsonValue {
             openIndex();
             timelineWidget_->pausePlayback();
             timelineWidget_->seekToFrame(of.whole("frame", 0));
             return true;
         }},
        {"timeline.edit", true, [&]() -> QJsonValue {
             openIndex();
             QJsonArray results;
             timelineWidget_->applyEdit(of.text("name"), [&](TimelineModel& timeline) {
                 results = TimelineScript::edit(timeline, of.value("edits").toArray(),
                                                [this](const QString& path) { return timelineWidget_->sourceOf(path); });
                 return true;
             });
             refreshEffectPanels();
             return results;
         }},
        {"timeline.track", true, [&]() -> QJsonValue {
             openIndex();
             const QString what = of.text("do");
             if (what == QLatin1String("add")) {
                 const int id = timelineWidget_->addTrack(of.text("type") == QLatin1String("audio") ? TimelineTrackType::Audio : TimelineTrackType::Video);
                 return QString::fromStdString(timelineWidget_->timeline().trackById(id)->name);
             }
             const int track = TimelineScript::trackOf(timelineWidget_->timeline(), of.value("track"));
             bool done = false;
             if (what == QLatin1String("remove")) {
                 done = timelineWidget_->removeTrack(track);
             } else if (what == QLatin1String("rename")) {
                 done = timelineWidget_->renameTrack(track, of.text("name"));
             } else if (what == QLatin1String("switch")) {
                 const QString name = of.text("switch");
                 timelineWidget_->setTrackSwitch(track, name == QLatin1String("locked") ? TrackSwitch::Locked : name == QLatin1String("solo") ? TrackSwitch::Solo : TrackSwitch::Muted,
                                                 of.on("on"));
                 done = true;
             }
             if (!done) {
                 throw ScriptError{tr("The track is locked, or it is the last one of its kind.")};
             }
             return true;
         }},
        {"graph.info", true, [&]() -> QJsonValue {
             openIndex();
             const TimelineClip& of = clip();
             return GraphScript::describe(of.effects ? *of.effects : EffectStack());
         }},
        {"graph.edit", true, [&]() -> QJsonValue {
             openIndex();
             const TimelineClip& edited = clip();
             if (timelineWidget_->timeline().isTrackLocked(edited.trackId)) {
                 throw ScriptError{tr("The track is locked.")};
             }
             EffectStack graph = edited.effects ? *edited.effects : EffectStack();
             const int id = edited.id;
             const QJsonArray results = GraphScript::edit(graph, of.value("edits").toArray(), edited.sourceStartFrame);
             timelineWidget_->applyEdit(of.text("name"), [&](TimelineModel& timeline) {
                 return timeline.setClipEffects(id, graph.isDefault() ? nullptr : std::make_shared<const EffectStack>(graph));
             });
             refreshEffectPanels();
             refreshViewersAfterPipelineChange();
             return results;
         }},
        {"catalog.effects", false, [&]() -> QJsonValue { return GraphScript::catalog(); }},
        {"catalog.codecs", false, [&]() -> QJsonValue {
             QJsonArray codecs;
             for (const ExportCodecSpec& spec : exportCodecs()) {
                 QJsonArray depths;
                 for (const int depth : spec.bitDepths) {
                     depths.append(depth);
                 }
                 codecs.append(QJsonObject{{QStringLiteral("id"), spec.id},
                                           {QStringLiteral("name"), spec.label},
                                           {QStringLiteral("containers"), QJsonArray::fromStringList(spec.containers)},
                                           {QStringLiteral("bit_depths"), depths},
                                           {QStringLiteral("alpha"), spec.alphaSupported}});
             }
             return codecs;
         }},
        {"render.start", true, [&]() -> QJsonValue {
             openIndex();
             const QFileInfo file(of.text("path"));
             VideoExportRequest request = exportRequest();
             request.format.codec = exportCodecFromId(of.text("codec"));
             const ExportCodecSpec& codec = exportCodecSpec(request.format.codec);
             if (codec.id != of.text("codec")) {
                 throw ScriptError{tr("There is no codec \"%1\"; yosu.codecs() lists them.").arg(of.text("codec"))};
             }
             request.format.container = file.suffix().toLower();
             if (!codec.containers.contains(request.format.container)) {
                 throw ScriptError{tr("%1 goes into: %2").arg(codec.label, codec.containers.join(QStringLiteral(", ")))};
             }
             if (!file.dir().exists() || file.isDir()) {
                 throw ScriptError{tr("The folder %1 does not exist.").arg(QDir::toNativeSeparators(file.path()))};
             }
             if (renderJobs_->isWritten(file.absoluteFilePath())) {
                 throw ScriptError{tr("Another job writes this file.")};
             }
             if (assetPaths_.contains(file.absoluteFilePath(), Qt::CaseInsensitive)) {
                 throw ScriptError{tr("This file is a medium of the project.")};
             }
             if (request.totalFrames <= 0) {
                 throw ScriptError{tr("There are no timeline frames to export.")};
             }
             request.format.resolution = timelineSettings_.resolution;
             if (of.has("size")) {
                 const std::vector<int> size = of.wholes("size", ExportFormat::MinimumDimension, ExportFormat::MaximumDimension);
                 if (size.size() != 2) {
                     throw ScriptError{tr("\"size\" is (width, height).")};
                 }
                 request.format.resolution = QSize(size[0], size[1]);
             }
             request.format.bitDepth = of.whole("bit_depth", 8, 32, codec.bitDepths.first());
             if (!codec.bitDepths.contains(request.format.bitDepth)) {
                 throw ScriptError{tr("%1 does not have %2 bits.").arg(codec.label).arg(request.format.bitDepth)};
             }
             request.format.alpha = of.on("alpha", false);
             request.format.audio.layout = request.audioMix.layout();
             if (const QVector<ExportAudioCodec>& sounds = exportAudioCodecs(request.format.container); !sounds.isEmpty()) {
                 request.format.audio.codec = sounds.first();
                 bool known = !of.has("audio");
                 for (const ExportAudioCodec sound : sounds) {
                     if (!known && exportAudioCodecSpec(sound).id == of.text("audio")) {
                         request.format.audio.codec = sound;
                         known = true;
                     }
                 }
                 if (!known) {
                     throw ScriptError{tr("%1 does not carry the sound \"%2\".").arg(request.format.container, of.text("audio"))};
                 }
             }
             request.color.outputColorSpace = of.text("colour_space", {});
             if (!request.color.outputColorSpace.isEmpty() && !ColorManagement::instance().colorSpaces().contains(request.color.outputColorSpace)) {
                 throw ScriptError{tr("There is no color space \"%1\".").arg(request.color.outputColorSpace)};
             }
             if (const int open = simulationController_->unbakedFor(request); open > 0) {
                 throw ScriptError{tr("%n simulation(s) must be baked first.", nullptr, open)};
             }
             if (of.on("in_parts", true)) {
                 request.identity = exportIdentity();
                 request.parts = of.whole("parts", 0, VideoExportRequest::MostParts, 0);
             }
             return renderJobs_->add(std::move(request), file.absoluteFilePath());
         }},
        {"render.info", false, [&]() -> QJsonValue {
             const std::optional<RenderJobs::Job> job = renderJobs_->job(of.whole("job"));
             if (!job) {
                 throw ScriptError{tr("There is no such job.")};
             }
             return QJsonObject{{QStringLiteral("state"), QLatin1String(stateName(job->state))},
                                {QStringLiteral("path"), job->path},
                                {QStringLiteral("message"), job->message},
                                {QStringLiteral("progress"), job->state == RenderJobs::State::Done ? 1.0 : static_cast<double>(job->frames) / static_cast<double>(std::max<qint64>(1, job->total))}};
         }},
        {"render.cancel", false, [&]() -> QJsonValue { return renderJobs_->cancel(of.whole("job")); }},
    };
    try {
        for (const Call& each : calls) {
            if (call != QLatin1String(each.name)) {
                continue;
            }
            if (each.changes && (QApplication::activeModalWidget() || timelineWidget_->isDragging())) {
                throw ScriptError{tr("Yosu VFX is busy: a dialog is open, or something is being dragged.")};
            }
            return each.answer();
        }
        throw ScriptError{tr("There is no call \"%1\".").arg(call)};
    } catch (const ScriptError& reason) {
        *error = reason.text.isEmpty() ? tr("This is not possible.") : reason.text;
    }
    return {};
}
