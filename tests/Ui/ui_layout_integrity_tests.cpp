// The layout guard: the main window with all its pages, at 1280 x 720 and
// 2560 x 1440, with the standard font and with one of 150 %. In every state
// LayoutInspector looks for overlaps, clipped texts and children that leave
// their parent, and the window must still shrink to 1280 x 720. A finding
// names state, widget and missing pixels.
//
//   FX_UI_GRAB=<directory>   saves a picture of every state
//   FX_UI_LAYOUT_ALL=1       lists every finding, not only the worst per widget

#include "LayoutInspector.h"
#include "Support/MediaFixtures.h"
#include "Support/StartingTracks.h"
#include "Support/SystemFont.h"
#include "Support/TestCheck.h"
#include "Support/TimelineClicks.h"

#include "App/Color/ColorPanel.h"
#include "App/Export/ExportCheckDialog.h"
#include "App/Effects/EffectNodeGraph.h"
#include "App/Effects/EffectParameterEditor.h"
#include "App/Effects/EffectsPanel.h"
#include "App/MainWindow.h"
#include "App/Conform/ConformDialog.h"
#include "App/Effects/Cryptomatte/CryptomattePanel.h"
#include "Support/GraphBuild.h"
#include "App/Media/SequenceDialog.h"
#include "App/Effects/EffectNodeLayout.h"
#include "App/Simulation/LifeCurvePanel.h"
#include "App/Simulation/SimulationPanel.h"
#include "App/Theme/AppTheme.h"
#include "App/Theme/UiMetrics.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Welcome/WelcomeDialog.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Catalog/TextValues.h"
#include "backend/Effects/Templates/StackTemplates.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFile>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTreeWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <vector>

using fxtest::check;
using fxtest::require;

namespace {

constexpr QSize Smallest(1280, 720);
constexpr QSize Largest(2560, 1440);

QString text(const char* value) { return QString::fromUtf8(value); }

template<typename Widget>
Widget* descendant(QWidget& root) {
    for (QWidget* widget : root.findChildren<QWidget*>()) {
        if (auto* match = dynamic_cast<Widget*>(widget)) {
            return match;
        }
    }
    require(false, text("A part of the main window is missing."));
    return nullptr;
}

template<typename Object>
Object* named(QObject& root, const char* name) {
    auto* found = root.findChild<Object*>(QLatin1String(name));
    require(found != nullptr, text("Missing: ") + QLatin1String(name));
    return found;
}

// Posted layout requests may post more: until nothing moves any more.
void settle() {
    for (int round = 0; round < 4; ++round) {
        QApplication::processEvents();
        QApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    }
}

// Collects the findings of a run; the same one in many states counts once,
// with the state where most is missing.
class Report {
public:
    void take(const QString& state, const std::vector<LayoutInspector::Finding>& findings) {
        ++states_;
        for (const LayoutInspector::Finding& finding : findings) {
            const auto [at, isNew] = worst_.try_emplace({finding.widget, finding.rule}, Entry{state, finding.missing, 1});
            if (!isNew) {
                ++at->second.states;
                if (finding.missing > at->second.missing) {
                    at->second.state = state;
                    at->second.missing = finding.missing;
                }
            }
            if (qEnvironmentVariableIsSet("FX_UI_LAYOUT_ALL")) {
                std::printf("  %s: %s: %s, %d px\n", qPrintable(state), qPrintable(finding.widget),
                            qPrintable(finding.rule), finding.missing);
            }
        }
    }
    void finish() const {
        for (const auto& [key, entry] : worst_) {
            check(false, QStringLiteral("[%1] %2: %3, %4 px missing (%5 states)")
                             .arg(entry.state, key.first, key.second).arg(entry.missing).arg(entry.states));
        }
        std::printf("%d states inspected\n", states_);
    }

private:
    struct Entry {
        QString state;
        int missing;
        int states;
    };
    std::map<std::pair<QString, QString>, Entry> worst_;
    int states_ = 0;
};

class Session {
public:
    Session(Report& report, const QString& scale, const QString& picture, const QString& video, const QString& sequence)
        : report_(report), scale_(scale), video_(video), sequence_(sequence), window_(std::make_unique<MainWindow>()) {
        window_->resize(Largest);
        window_->show();
        timeline_ = descendant<TimelineWidget>(*window_);
        effects_ = descendant<EffectsPanel>(*window_);
        window_->importMediaPaths({picture, video});
        QJsonArray clips;
        for (const int start : {0, 96}) {
            clips.append(QJsonObject{{text("source"), picture}, {text("trackId"), fxtest::FirstVideoTrack},
                                     {text("startFrame"), start}, {text("durationFrames"), 96},
                                     {text("sourceStartFrame"), 0}});
        }
        QString error;
        require(timeline_->loadClips(clips, &error), error);
        timeline_->seekToFrame(0);
        settle();
    }

    void run() {
        for (const QSize& size : {Largest, Smallest}) {
            size_ = size;
            pages();
            gradeTools();
            audioTracks();
            bottomDock();
            sidePanels();
            inspectors();
            captions();
            scripts();
            everyNode();
            shrinks(text("end"));
        }
        dialogs();
    }

private:
    void look(const QString& state, bool popups = false) {
        window_->resize(size_);
        settle();
        const QString name = QStringLiteral("%1 %2x%3 %4").arg(scale_).arg(size_.width()).arg(size_.height()).arg(state);
        std::vector<LayoutInspector::Finding> findings = LayoutInspector::inspect(*window_);
        if (!findings.empty()) {
            // The meters go on every 33 ms and may have named other outputs just
            // now, with the layout still to follow. What is wrong stays wrong.
            const std::size_t before = findings.size();
            settle();
            findings = LayoutInspector::inspect(*window_);
            std::printf("  %s: %d finding(s), %d once the layout has followed\n", qPrintable(name), static_cast<int>(before), static_cast<int>(findings.size()));
        }
        report_.take(name, findings);
        if (popups) {
            report_.take(name, LayoutInspector::inspectPopups(*window_));
        }
        const QString directory = qEnvironmentVariable("FX_UI_GRAB");
        if (!directory.isEmpty()) {
            QString file = name;
            window_->grab().save(QDir(directory).filePath(file.replace(QLatin1Char(' '), QLatin1Char('_')) +
                                                          QStringLiteral(".png")));
        }
        shrinks(state);
    }

    // No state may push the window open: neither its layout nor the window
    // itself may ask for more than the smallest supported size.
    void shrinks(const QString& state) {
        const QSize asked = window_->minimumSizeHint().expandedTo(window_->minimumSize());
        const QSize before = window_->size();
        window_->resize(Smallest);
        settle();
        const QSize reached = window_->size();
        window_->resize(before);
        settle();
        std::vector<LayoutInspector::Finding> findings;
        const int across = std::max(asked.width(), reached.width()) - Smallest.width();
        const int down = std::max(asked.height(), reached.height()) - Smallest.height();
        if (across > 0) {
            findings.push_back({text("MainWindow"), text("cannot shrink to 1280 px"), across});
        }
        if (down > 0) {
            findings.push_back({text("MainWindow"), text("cannot shrink to 720 px in height"), down});
        }
        report_.take(QStringLiteral("%1 %2").arg(scale_, state), findings);
    }

    void open(const char* page) {
        named<QAbstractButton>(*window_, page)->click();
        settle();
    }

    void pages() {
        for (const char* page : {"page_edit", "page_color", "page_effects", "page_audio"}) {
            open(page);
            look(QLatin1String(page), true);
        }
        open("page_effects");
        auto* curves = named<QAbstractButton>(*window_, "effectCurves");
        curves->click();
        look(text("page_effects with curves"), true);
        curves->click();
    }

    // Every tool of the Color page: neutral, and with stages side by side, each
    // kind of window, a key and a table with a long name.
    void gradeTools() {
        open("page_color");
        auto* panel = static_cast<ColorPanel*>(named<QWidget>(*window_, "colorPanel"));
        auto* tabs = named<QTabWidget>(*panel, "gradeTools");
        for (int tool = 0; tool < tabs->count(); ++tool) {
            tabs->setCurrentIndex(tool);
            look(QStringLiteral("grade, neutral, tool %1").arg(tool), true);
        }
        ColorGrade grade;
        const CubeLut::Handle table = CubeLut::parse(QByteArray("LUT_3D_SIZE 2\n") + QByteArray("0.5 0.5 0.5\n").repeated(8),
                                                     text("Kodak 2383 print, D65, for the cinema master"));
        require(table != nullptr, text("Test table"));
        for (const GradeWindow::Kind kind : {GradeWindow::Kind::Circle, GradeWindow::Kind::Rectangle, GradeWindow::Kind::Path, GradeWindow::Kind::Gradient}) {
            GradeStage stage;
            stage.name = text("Skin of the actor on the left");
            stage.parallel = grade.stages.size() == 2 || grade.stages.size() == 3;
            stage.window = GradeWindow::of(kind);
            stage.qualifier.enabled = true;
            stage.lut.table = table;
            grade.stages.push_back(stage);
        }
        const TimelineClip& clip = timeline_->clips().front();
        timeline_->setClipGrade(clip.id, std::make_shared<const ColorGrade>(grade));
        settle();
        require(panel->grade().stages.size() == grade.stages.size(), text("The Color page does not show the clip."));
        for (int stage = 0; stage < static_cast<int>(grade.stages.size()); ++stage) {
            panel->selectStage(stage);
            for (int tool = 0; tool < tabs->count(); ++tool) {
                tabs->setCurrentIndex(tool);
                look(QStringLiteral("grade, stage %1, tool %2").arg(stage).arg(tool), stage == 1);
            }
        }
        tabs->setCurrentIndex(0);
        panel->selectStage(0);
        timeline_->setClipGrade(timeline_->clips().front().id, nullptr);
        settle();
    }

    std::vector<int> audioTrackIds() const {
        std::vector<int> ids;
        for (const TimelineTrack& track : timeline_->timeline().tracks()) {
            if (track.type == TimelineTrackType::Audio) {
                ids.push_back(track.id);
            }
        }
        return ids;
    }

    void setAudioTracks(std::size_t count) {
        std::vector<int> ids = audioTrackIds();
        for (; ids.size() < count; ids = audioTrackIds()) {
            timeline_->addTrack(TimelineTrackType::Audio);
        }
        for (; ids.size() > count; ids = audioTrackIds()) {
            timeline_->removeTrack(ids.back());
        }
        settle();
        require(audioTrackIds().size() == count, text("The audio tracks could not be set up."));
    }

    // 4 -> 16 -> 2 tracks; each time a track goes from Stereo to Surround (3D)
    // and back, in the widest speaker layout, so every control appears.
    void audioTracks() {
        open("page_audio");
        for (const std::size_t count : {std::size_t{4}, std::size_t{16}, std::size_t{2}, std::size_t{4}}) {
            setAudioTracks(count);
            const QString tracks = QStringLiteral("audio, %1 tracks").arg(count);
            look(tracks);
            const int track = audioTrackIds().front();
            auto* strip = window_->findChild<QWidget*>(QStringLiteral("mixerStrip_%1").arg(track));
            require(strip != nullptr, text("The mixer has no strip for a track."));
            auto* mode = named<QComboBox>(*strip, "mixerMode");
            auto* layout = named<QComboBox>(*window_, "mixerLayout");
            const int stereo = layout->currentIndex();
            mode->setCurrentIndex(1);
            look(tracks + text(", Surround (3D)"));
            for (int index = 0; index < layout->count(); ++index) {
                layout->setCurrentIndex(index);
                look(tracks + QStringLiteral(", Surround (3D), bus %1").arg(layout->currentText()));
            }
            mode->setCurrentIndex(2);
            timeline_->setTrackExpanded(track, true);
            look(tracks + text(", Direct, with speaker rows"));
            timeline_->setTrackExpanded(track, false);
            layout->setCurrentIndex(stereo);
            mode->setCurrentIndex(0);
            look(tracks + text(", Stereo again"));
        }
        processing();
    }

    // Equalizer and dynamics of a track and of the master, the sounds; each
    // page in the tabs and in a window of its own.
    void processing() {
        auto* tabs = named<QTabWidget>(*window_, "audioTabs");
        auto* target = named<QComboBox>(*window_, "processingTarget");
        const int track = target->findData(audioTrackIds().front());
        for (int page = 0; page < tabs->count(); ++page) {
            tabs->setCurrentIndex(page);
            for (const int shown : {track, target->count() - 1}) {
                target->setCurrentIndex(shown);
                const QString state = QStringLiteral("audio tab %1, %2").arg(page).arg(target->currentText());
                look(state, true);
                named<QAbstractButton>(*tabs, "popoutButton")->click();
                auto* own = named<QWidget>(*window_, "popoutWindow");
                settle();
                report_.take(state + text(", own window ") + scale_, LayoutInspector::inspect(*own));
                look(state + text(", taken out"));
                own->close();
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
                settle();
                require(tabs->count() == 3 && tabs->currentIndex() == page, text("The page is not back in its place."));
            }
        }
        auto* search = named<QLineEdit>(*window_, "soundSearch");
        for (const char* query : {"rain", "event horizon", "gewitter", "zzqx"}) {
            search->setText(QString::fromLatin1(query));
            look(text("sound search ") + QString::fromLatin1(query));
        }
        search->clear();
        tabs->setCurrentIndex(0);
    }

    void bottomDock() {
        auto* dock = named<QDockWidget>(*window_, "timelineDock");
        for (const char* page : {"page_edit", "page_color", "page_effects", "page_audio"}) {
            open(page);
            const int height = dock->height();
            window_->resizeDocks({dock}, {size_.height()}, Qt::Vertical);
            look(QLatin1String(page) + text(", bottom dock maximized"));
            window_->resizeDocks({dock}, {1}, Qt::Vertical);
            look(QLatin1String(page) + text(", bottom dock smallest"));
            window_->resizeDocks({dock}, {height}, Qt::Vertical);
            look(QLatin1String(page) + text(", bottom dock restored"));
        }
    }

    // Source monitor, the inspector with a selected transition, scopes.
    void sidePanels() {
        open("page_edit");
        auto* bin = named<QListWidget>(*window_, "projectMediaBin");
        require(bin->count() > 0, text("The media bin is empty."));
        emit bin->itemActivated(bin->item(0));
        look(text("source monitor"), true);
        named<QAbstractButton>(*window_, "sourceClose")->click();

        const int second = timeline_->clips().back().id;
        timeline_->applyTimelineEffect({TimelineEffect::Kind::Transition, TransitionKind::Wipe}, second,
                                       ClipEdge::Start);
        timeline_->selectEdgeEffect({second, ClipEdge::Start, true});
        settle();
        named<QDockWidget>(*window_, "inspectorDock")->raise();
        require(named<QWidget>(*window_, "edgeEffectAngle")->isVisible(), text("The inspector shows no transition."));
        look(text("inspector with a wipe"), true);

        auto* scopes = named<QAction>(*window_, "scopesAction");
        open("page_color");
        scopes->trigger();
        named<QDockWidget>(*window_, "scopesDock")->raise();
        settle();
        named<QAbstractButton>(*window_, "scopeGrabStill")->click();
        look(text("scopes"), true);
        scopes->trigger();
        auto* effects = named<QAbstractButton>(*window_, "leftPanel_effects");
        effects->click();
        look(text("effects library"));
        named<QAbstractButton>(*window_, "leftPanel_media")->click();
    }

    // The inspector of a video, of a sound with six channels in the room and of
    // every title; the list of the titles.
    void inspectors() {
        open("page_edit");
        const QJsonArray before = TimelineJson::clips(timeline_->timeline());
        const auto show = [this](int trackId) {
            const QJsonObject clip{{text("source"), video_}, {text("trackId"), trackId}, {text("startFrame"), 0},
                                   {text("durationFrames"), 24}, {text("sourceRate"), text("24")}, {text("sourceFrameCount"), 24}};
            QString error;
            require(timeline_->loadClips({clip}, &error), error);
            settle();
            fxtest::clickClip(*timeline_, timeline_->clips().front());
            named<QDockWidget>(*window_, "inspectorDock")->raise();
            settle();
        };
        auto* inspector = named<QWidget>(*window_, "clipInspector");
        show(fxtest::FirstVideoTrack);
        named<QToolButton>(*named<QWidget>(*inspector, "clipLookEditor"), "keyframe_positionX")->click();
        require(named<QWidget>(*inspector, "clipRetimeEditor")->isVisibleTo(inspector) &&
                    named<QWidget>(*inspector, "clipCurves")->isVisibleTo(inspector), text("The inspector shows no video."));
        look(text("inspector, video"), true);

        show(audioTrackIds().front());
        auto* matrix = named<QWidget>(*inspector, "clipChannelMute5");
        require(QTest::qWaitFor([&] { return matrix->isVisibleTo(inspector); }, 10000), text("The inspector shows no channels."));
        auto* panner = named<QWidget>(*named<QWidget>(*inspector, "clipTrackEditor"), "parameter_mode")->findChild<QComboBox*>();
        panner->setCurrentIndex(1);
        look(text("inspector, sound"), true);
        panner->setCurrentIndex(0);

        for (const StackTemplates::Entry& title : StackTemplates::all()) {
            require(timeline_->loadClips({}), text("An empty timeline"));
            require(timeline_->addCompositionClip(fxtest::FirstVideoTrack, 0, title.id) >= 0, title.id);
            settle();
            const std::vector<EffectInstance>& nodes = timeline_->clips().front().effects->instances();
            const bool words = std::any_of(nodes.begin(), nodes.end(), [](const EffectInstance& node) { return TextValues::isTitle(node.effectId); });
            require(named<QWidget>(*inspector, "clipTitleEditor")->isVisibleTo(inspector) == words, title.id + text(": the text in the inspector"));
            look(text("inspector, ") + title.id, true);
        }
        named<QAbstractButton>(*window_, "leftPanel_effects")->click();
        named<QAbstractButton>(*window_, "timelineEffectsCategory_title")->click();
        look(text("titles"), true);
        named<QAbstractButton>(*window_, "timelineEffectsCategory_template")->click();
        look(text("templates"), true);
        named<QAbstractButton>(*window_, "timelineEffectsCategory_transition")->click();
        look(text("transitions"), true);
        named<QAbstractButton>(*window_, "leftPanel_media")->click();
        QString error;
        require(timeline_->loadClips(before, &error), error);
        settle();
    }

    // The parameters of every node of the catalog.
    void everyNode() {
        open("page_effects");
        for (const EffectCategory category : effectCategories()) {
            for (const EffectDefinition* effect : EffectCatalog::instance().inCategory(category)) {
                EffectStack stack;
                stack.append(effect->id());
                effects_->setStack(stack);
                effects_->selectNode(0);
                settle();
                report_.take(QStringLiteral("%1 %2 px, node %3").arg(scale_).arg(size_.width()).arg(effect->id()),
                             LayoutInspector::inspect(*effects_));
            }
        }
        // Values that show others than the defaults do.
        for (const auto& [effect, values] : std::vector<std::pair<const char*, std::vector<std::pair<const char*, float>>>>{
                 {"scene3d.render", {{"engine", 1.0F}}}, {"scene3d.light", {{"type", 4.0F}, {"shadows", 1.0F}}}, {"scene3d.mesh", {{"transmission", 1.0F}}}}) {
            EffectStack stack;
            fxtest::add(stack, effect, values);
            effects_->setStack(stack);
            effects_->selectNode(0);
            look(QStringLiteral("page_effects with %1, all values").arg(QLatin1String(effect)));
        }
        // Chosen objects, with names as long as they come.
        EffectStack matte;
        fxtest::add(matte, "keying.cryptomatte");
        effects_->setStack(matte);
        effects_->selectNode(0);
        auto* objects = dynamic_cast<CryptomattePanel*>(named<QWidget>(*effects_, "cryptomattePanel"));
        require(objects != nullptr, text("The panel of a Cryptomatte node"));
        objects->setNode(text("CryptoObject;1a2b3c4d=/world/set/a%20rather%20long%20path/of/an/object_with_a_name_001;5e6f7081="), {text("CryptoObject00"), text("CryptoMaterial00")});
        look(text("page_effects with chosen objects"));
        // The bake of a container in each of its states, and the graph inside of it.
        EffectStack container;
        container.append(text("simulation.subnet"));
        effects_->setStack(container);
        effects_->selectNode(0);
        auto* bake = static_cast<SimulationPanel*>(named<QWidget>(*effects_, "simulationPanel"));
        bake->show();
        const QString status = text("1200 frames, 4096.0 MB. An edit that changes the simulation makes it a preview again.");
        bake->setRunning(1199, 1200, status);
        look(text("simulation, baking"));
        using Badge = SimulationPanel::Badge;
        const int id = container.instances().front().nodeId;
        for (const auto& [badge, node] : {std::pair{Badge::NotBaked, NodeContent::Live}, {Badge::Stale, NodeContent::Stale}, {Badge::Baking, NodeContent::Baking},
                                          {Badge::FrozenMissing, NodeContent::Stale}, {Badge::Frozen, NodeContent::Frozen}, {Badge::Ready, NodeContent::Baked}}) {
            bake->setIdle({badge, true, true, status});
            effects_->graph()->setCacheStates({{id, node}});
            look(QStringLiteral("simulation, %1").arg(SimulationPanel::nameOf(badge)));
        }
        effects_->graph()->openContainer(container.instances().front().nodeId);
        look(text("simulation, inside"));
        // The nodes of a liquid with all their values.
        int above = -1;
        for (const char* liquid : {"liquidSource", "liquidForce", "liquidCollision", "liquidSolver", "liquidSurface", "whitewater"}) {
            const int node = effects_->createNode(QStringLiteral("simulation.%1").arg(QLatin1String(liquid)), {300, 500});
            require(node >= 0 && node != above, "a node of the liquid inside");
            above = node;
            effects_->selectNode(node);
            look(QStringLiteral("simulation, %1").arg(QLatin1String(liquid)));
        }
        // The curves over the life of a particle, with keys and stops, one of them chosen.
        const int age = container.nodesIn(id).empty() ? -1 : effects_->createNode(text("simulation.particleAge"), {300, 300});
        require(age >= 0, "a ParticleAge node inside");
        effects_->selectNode(age);
        look(text("life curves, empty"));
        auto* life = static_cast<LifeCurvePanel*>(named<QWidget>(*effects_, "lifeCurvePanel"));
        life->setText(text("scale=0:0.2,0.5:12.5,1:0;spin=0:-100,1:100;ramp=0:4:2:1,0.6:1:0.2:0,1:0:0:0"));
        for (int curve = 0; curve < 5; ++curve) {
            named<QComboBox>(*life, "lifeCurve")->setCurrentIndex(curve);
            for (QWidget* parent = life->parentWidget(); parent; parent = parent->parentWidget()) { // it lies below the values
                if (auto* area = qobject_cast<QScrollArea*>(parent)) {
                    QApplication::processEvents();
                    area->ensureWidgetVisible(life);
                }
            }
            look(QStringLiteral("life curve %1").arg(curve));
        }
        effects_->graph()->openContainer(0);
        bake->hide();
        // With shapes and strokes in their lists, one selected, and the bar of
        // tools over the viewer.
        for (const char* id : {"mask.bezier", "composite.rotopaint", "blur.zdefocus"}) {
            EffectStack stack;
            stack.append(QLatin1String(id));
            RotoDocument document;
            document.layers.push_back({text("Left arm, in front")});
            for (int i = 0; i < 6; ++i) {
                document.shapes.emplace_back(BezierPath::ellipse(0.5F, 0.5F, 0.1F, 0.2F).shapes[0]);
                RotoStroke stroke;
                stroke.points = {{0.2F, 0.3F}, {0.6F, 0.4F}};
                stroke.tool = i % 2 == 0 ? RotoStroke::Tool::Clone : RotoStroke::Tool::Paint;
                document.strokes.push_back(std::move(stroke));
            }
            stack.setRoto(0, std::make_shared<const RotoDocument>(std::move(document)));
            effects_->setStack(stack);
            effects_->selectNode(0);
            settle();
            for (QTreeWidget* tree : effects_->findChildren<QTreeWidget*>()) {
                if (QTreeWidgetItem* layer = tree->isVisibleTo(effects_) ? tree->topLevelItem(0) : nullptr; layer && layer->childCount() > 0) {
                    tree->setCurrentItem(layer->child(0));
                }
            }
            look(text("page_effects with ") + QLatin1String(id), true);
        }
        effects_->setStack({});
        settle();
    }

    // The captions: none, and many with one chosen, in the panel and on the timeline.
    void captions() {
        open("page_edit");
        named<QAction>(*window_, "captionsAction")->trigger();
        auto* dock = named<QDockWidget>(*window_, "captionDock");
        dock->raise();
        look(text("captions, none"), true);
        CaptionTrack track;
        for (int i = 0; i < 40; ++i) {
            track.captions.push_back({i * 20, i * 20 + 15, text("A caption that is as long as they may be,\nand its second line")});
        }
        timeline_->setCaptions(track, text("Captions"));
        timeline_->selectCaption(1);
        look(text("captions, one chosen"), true);
        timeline_->setCaptions({}, text("Captions"));
        dock->hide();
        settle();
    }

    void scripts() {
        open("page_edit");
        named<QAction>(*window_, "scriptConsoleAction")->trigger();
        auto* dock = named<QDockWidget>(*window_, "scriptDock");
        look(text("script console"), true);
        dock->hide();
        settle();
    }

    // The dialog that `open` shows, in every tab and with every codec.
    template<typename Open>
    void dialog(const QString& name, Open open) {
        bool seen = false;
        QTimer::singleShot(0, window_.get(), [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) {
                return;
            }
            seen = true;
            const QString state = scale_ + QStringLiteral(" dialog ") + name;
            const auto inspect = [&](const QString& what) {
                settle();
                dialog->resize(dialog->minimumSizeHint());
                settle();
                report_.take(state + what, LayoutInspector::inspect(*dialog));
                report_.take(state + what, LayoutInspector::inspectPopups(*dialog));
            };
            auto* tabs = dialog->findChild<QTabWidget*>();
            for (int tab = 0; tab < (tabs ? tabs->count() : 1); ++tab) {
                if (tabs) {
                    tabs->setCurrentIndex(tab);
                }
                inspect({});
            }
            if (auto* codecs = dialog->findChild<QComboBox*>(QStringLiteral("exportCodec"))) {
                for (int codec = 0; codec < codecs->count(); ++codec) {
                    codecs->setCurrentIndex(codec);
                    inspect(text(", ") + codecs->currentText());
                }
            }
            dialog->reject();
        });
        open();
        check(seen, text("This dialog did not open: ") + name);
    }

    void dialogs() {
        for (const char* action : {"settingsAction", "exportVideoAction", "exportAudioAction", "aboutAction", "controlSurfacesAction", "openFxAction"}) {
            dialog(QLatin1String(action), [&] { named<QAction>(*window_, action)->trigger(); });
        }
        dialog(text("picture sequence"), [&] { editSequenceDialog(window_.get(), sequence_); });
        // A cut whose clips are all offline, with long names.
        QTemporaryDir folder;
        const QString list = folder.filePath(text("cut.edl"));
        QFile file(list);
        require(file.open(QIODevice::WriteOnly) && file.write("TITLE: Reel 4\n001 A001C001_230101_R1AB V C 01:00:01:00 01:00:02:00 01:00:00:00 01:00:01:00\n"
                                                              "* FROM CLIP NAME: a rather long name of the second unit take 12 circled.mov\n"
                                                              "002 B001 K V 012 01:00:01:00 01:00:02:00 01:00:01:00 01:00:02:00\n") > 0, text("A cut list"));
        file.close();
        ConformDialog conform({list, {}, TimelineSettings(), true}, window_.get());
        require(QTest::qWaitFor([&] { return !conform.isBusy(); }, 10000), text("The cut list is read"));
        dialog(text("conform"), [&] { conform.exec(); });
        dialog(text("welcome"), [&] { (new WelcomeDialog({}, window_.get()))->exec(); });
        // Stays open beside the window.
        named<QAction>(*window_, "videoOutputAction")->trigger();
        auto* output = named<QDialog>(*window_, "videoOutputDialog");
        output->resize(output->minimumSizeHint());
        settle();
        report_.take(scale_ + text(" dialog video output"), LayoutInspector::inspect(*output));
        output->close();
        settle();
        // Before an export, with everything there is to find.
        auto request = std::make_shared<VideoExportRequest>();
        TimelineClip gone;
        gone.sourcePath = "C:/shots/a rather long folder name/of the second unit/take 12 circled.mov";
        gone.trackId = fxtest::FirstVideoTrack;
        gone.startFrame = 10;
        gone.durationFrames = 10;
        request->timeline = TimelineModel::of({gone});
        request->totalFrames = 40;
        ExportCheckDialog check(request, 3, window_.get());
        check.QDialog::show();
        require(QTest::qWaitFor([&] { return named<QListWidget>(check, "exportCheckList")->count() == 4; }, 10000), text("The findings before an export"));
        check.resize(check.minimumSizeHint());
        settle();
        report_.take(scale_ + text(" dialog check before export"), LayoutInspector::inspect(check));
    }

    Report& report_;
    QString scale_;
    QString video_;
    QString sequence_;
    QSize size_ = Largest;
    std::unique_ptr<MainWindow> window_;
    TimelineWidget* timeline_ = nullptr;
    EffectsPanel* effects_ = nullptr;
};

// Every node of the catalog in one chain: as wide as its longest text, its
// texts inside and apart, the nodes apart from each other.
void testNodes(Report& report, const QString& scale) {
    EffectStack stack;
    for (const EffectCategory category : effectCategories()) {
        for (const EffectDefinition* effect : EffectCatalog::instance().inCategory(category)) {
            stack.append(effect->id());
        }
    }
    EffectNodeGraph::autoPlace(stack);
    EffectNodeGraph graph;
    graph.setStack(stack, -1);
    QFont bold = graph.font();
    bold.setBold(true);
    const double lineHeight = QFontMetricsF(graph.font()).height();
    std::vector<LayoutInspector::Finding> findings;
    const auto missing = [&findings](const QString& node, const char* rule, double pixels) {
        if (pixels > 0.5) {
            findings.push_back({node, QString::fromLatin1(rule), static_cast<int>(std::ceil(pixels))});
        }
    };
    const auto inspect = [&](int container) {
        graph.openContainer(container);
        std::vector<QRectF> bodies{graph.nodeBody(EffectStack::MediaIn), graph.nodeBody(EffectStack::MediaOut)};
        for (const int index : stack.nodesIn(container)) {
            const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
            const EffectDefinition* effect = EffectCatalog::instance().find(node.effectId);
            const QString name = QStringLiteral("node ") + node.effectId;
            const QRectF body = graph.nodeBody(node.nodeId);
            const std::vector<QRectF> texts = graph.textAreas(node.nodeId);
            if (!node.effectId.isEmpty() && effect && !effect->usesMedia()) {
                // The drawn title is the whole name, beside the bypass dot.
                const double title = QFontMetricsF(bold).horizontalAdvance(effect->name());
                missing(name, "title elided", texts.empty() ? title : title - texts.front().width() - 1.0);
                missing(name, "title wider than the node", title + lineHeight - body.width());
            }
            for (std::size_t i = 0; i < texts.size(); ++i) {
                missing(name, "text leaves the node on the right", texts[i].right() - body.right());
                missing(name, "text leaves the node at the bottom", texts[i].bottom() - body.bottom());
                for (std::size_t j = i + 1; j < texts.size(); ++j) {
                    missing(name, "texts overlap", (texts[i] & texts[j]).width());
                }
            }
            for (const QRectF& other : bodies) {
                missing(name, "nodes overlap", (body & other).width());
            }
            bodies.push_back(body);
        }
    };
    // The main graph, and what lies in its container.
    inspect(0);
    for (const EffectInstance& node : stack.instances()) {
        if (!stack.nodesIn(node.nodeId).empty()) {
            inspect(node.nodeId);
        }
    }
    report.take(scale + QStringLiteral(" node graph"), findings);
}

// Placing: nodes of an older project (narrow, all in one pitch) move apart once,
// a node added between two makes room, a long name widens its node.
void testPlacing() {
    const auto disjoint = [](const EffectStack& stack) {
        EffectNodeGraph graph;
        graph.setStack(stack, -1);
        std::vector<QRectF> bodies{graph.nodeBody(EffectStack::MediaIn), graph.nodeBody(EffectStack::MediaOut)};
        for (const EffectInstance& node : stack.instances()) {
            bodies.push_back(graph.nodeBody(node.nodeId));
        }
        for (std::size_t a = 0; a < bodies.size(); ++a) {
            for (std::size_t b = a + 1; b < bodies.size(); ++b) {
                if (bodies[a].intersects(bodies[b])) {
                    return false;
                }
            }
        }
        return true;
    };
    EffectStack old;
    old.setMediaInPosition(0, 0);
    int column = 1;
    for (const EffectDefinition* effect : EffectCatalog::instance().inCategory(EffectCategory::Scene3D)) {
        old.setPosition(old.addUnconnected(EffectStack::instanceOf(effect->id())), static_cast<float>(column++ * 120), 0);
    }
    old.setMediaOutPosition(static_cast<float>(column * 120), 0);
    check(!disjoint(old), text("The old places overlap to begin with."));
    check(EffectNodeGraph::separate(old) && disjoint(old), text("Overlapping nodes of a project move apart."));
    const EffectStack settled = old;
    check(!EffectNodeGraph::separate(old) && old == settled, text("Nodes apart stay where they are."));

    EffectStack chain;
    chain.append(text("blur.gaussian"));
    EffectNodeGraph::autoPlace(chain);
    chain.append(text("scene3d.cameraTracker"));
    chain.append(text("scene3d.objectTracker"));
    EffectNodeGraph::autoPlace(chain);
    check(disjoint(chain), text("A node added to a placed graph makes room."));

    EffectInstance media = EffectStack::instanceOf(text("composite.media"));
    media.media = text("D:/shots/A001_C004_1223XY_001_a_very_long_file_name_of_a_camera.mov");
    EffectStack named;
    const int index = named.addUnconnected(std::move(media));
    EffectNodeGraph::autoPlace(named);
    EffectNodeGraph graph;
    graph.setStack(named, -1);
    const int endpoint = named.instances()[static_cast<std::size_t>(index)].nodeId;
    QFont bold = graph.font();
    bold.setBold(true);
    const double title = QFontMetricsF(bold).horizontalAdvance(text("A001_C004_1223XY_001_a_very_long_file_name_of_a_camera.mov"));
    check(graph.nodeBody(endpoint).width() > title && graph.textAreas(endpoint).front().width() >= title - 1.0 && disjoint(named),
          text("A long file name widens its node."));
}

// The graph of every template, also inside of its containers: nothing on top of each other,
// and wires run to the right.
void testTemplatesPlaced() {
    for (const StackTemplates::Entry& each : StackTemplates::all()) {
        EffectStack stack = StackTemplates::stack(each.id, QSize(1920, 1080), FrameRate{24, 1}, 0);
        EffectNodeGraph::autoPlace(stack);
        EffectNodeGraph graph;
        graph.setStack(stack, -1);
        std::vector<int> graphs{0};
        for (const EffectInstance& node : stack.instances()) {
            if (!stack.nodesIn(node.nodeId).empty()) {
                graphs.push_back(node.nodeId);
            }
        }
        for (const int container : graphs) {
            graph.openContainer(container);
            std::vector<QRectF> bodies{graph.nodeBody(EffectStack::MediaIn)};
            if (container == 0) {
                bodies.push_back(graph.nodeBody(EffectStack::MediaOut));
            }
            bool forward = true;
            for (const int index : stack.nodesIn(container)) {
                const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
                const QRectF body = graph.nodeBody(node.nodeId);
                check(std::none_of(bodies.begin(), bodies.end(), [&](const QRectF& other) { return other.intersects(body); }),
                      text("%1: %2 stands on another node.").arg(each.id, node.effectId));
                bodies.push_back(body);
                for (int port = 0; port < node.portCount(); ++port) {
                    const int source = EffectStack::nodeOfEndpoint(node.inputAt(port));
                    forward = forward && (source <= 0 || graph.nodeBody(source).right() < body.left());
                }
            }
            check(forward, text("%1: a wire runs back.").arg(each.id));
        }
    }
}

// A number shows as many digits as it needs and takes as many.
void testNumbers() {
    const EffectDefinition* solver = EffectCatalog::instance().find(text("simulation.liquidSolver"));
    EffectParameterEditor editor;
    std::vector<float> changed;
    editor.setChangedHandler([&](const std::vector<float>& values) { changed = values; });
    editor.setEffect(solver, {EffectStack::instanceOf(solver->id()).values});
    const QList<QDoubleSpinBox*> boxes = editor.findChildren<QDoubleSpinBox*>();
    const auto found = std::find_if(boxes.begin(), boxes.end(), [](const QDoubleSpinBox* box) { return std::abs(box->value() - 0.0125) < 1e-6; });
    if (found == boxes.end()) {
        check(false, text("Particle Separation begins with 0.0125 m."));
        return;
    }
    QDoubleSpinBox* box = *found;
    const auto shows = [&](double value, const QString& wanted) {
        box->setValue(value);
        check(box->cleanText() == box->locale().toString(wanted.toDouble(), 'f', static_cast<int>(wanted.size() - wanted.indexOf(QLatin1Char('.')) - 1)),
              text("%1 is shown as %2").arg(value).arg(box->cleanText()));
    };
    shows(0.0125, text("0.0125"));
    shows(0.0025, text("0.0025"));
    shows(1.25, text("1.25"));
    shows(12.3456, text("12.35"));
    box->setValue(12.3456);
    box->interpretText();
    check(box->value() == 12.3456, text("Looking at a number does not round it."));
    check(std::any_of(changed.begin(), changed.end(), [](float v) { return v == 12.3456F; }), text("The whole number arrives."));
}

// What the layout costs while working; printed, not judged.
void measure() {
    EffectStack stack;
    for (int round = 0; round < 2; ++round) {
        for (const EffectCategory category : effectCategories()) {
            for (const EffectDefinition* effect : EffectCatalog::instance().inCategory(category)) {
                stack.append(effect->id());
            }
        }
    }
    EffectNodeGraph::autoPlace(stack);
    EffectNodeGraph graph;
    graph.resize(1600, 900);
    graph.show();
    QElapsedTimer time;
    constexpr int Rounds = 20;
    time.start();
    for (int round = 0; round < Rounds; ++round) {
        graph.setStack(stack, -1);
    }
    const double build = static_cast<double>(time.nsecsElapsed()) / 1e6 / Rounds;
    graph.frameAll();
    settle();
    QImage target(graph.size(), QImage::Format_ARGB32_Premultiplied);
    time.restart();
    for (int round = 0; round < Rounds; ++round) {
        QPainter painter(&target);
        graph.render(&painter);
    }
    const double paint = static_cast<double>(time.nsecsElapsed()) / 1e6 / Rounds;
    const QFont font = QApplication::font();
    const QString label = text("Follow Current Frame");
    constexpr int Calls = 100000;
    qint64 sum = 0;
    time.restart();
    for (int call = 0; call < Calls; ++call) {
        sum += UiMetrics::textWidth(font, label);
    }
    std::printf("UiMetrics::textWidth: %.2f us (%d px)\n", static_cast<double>(time.nsecsElapsed()) / 1e3 / Calls,
                static_cast<int>(sum / Calls));
    std::printf("%d nodes: rebuild %.2f ms, paint %.2f ms\n", stack.size(), build, paint);
}

} // namespace

void testCategoryIcons() {
    for (int category = 0; category <= static_cast<int>(EffectCategory::Plugin); ++category) {
        const QString file = QStringLiteral(":/workspace/category-%1.svg").arg(effectCategoryId(static_cast<EffectCategory>(category)));
        check(QFile::exists(file), QStringLiteral("no icon %1").arg(file));
    }
}

int main(int argc, char* argv[]) {
    // Settings of the test never touch the user's.
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    fxtest::useSystemFont();
    AppTheme::apply(application);
    QTemporaryDir temporary;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    const QString picture = QDir(temporary.path()).filePath(text("A001_C004_1223XY_001.png"));
    QImage image(640, 360, QImage::Format_RGB32);
    image.fill(QColor(90, 120, 150));
    require(image.save(picture), text("Test picture"));
    const QString sequence = QDir(temporary.path()).filePath(text("A003_C002_1223AB_001.%04d.png"));
    for (const int number : {1001, 1002, 1005}) {
        require(image.save(QDir(temporary.path()).filePath(QStringLiteral("A003_C002_1223AB_001.%1.png").arg(number))), text("Test sequence"));
    }
    const QString video = QDir(temporary.path()).filePath(text("A002_C011_1223ZZ_001.mov"));
    fxtest::ToneFileSpec spec;
    spec.container = text("mov");
    spec.audioCodec = text("pcm_s16le");
    spec.channels = 6;
    QString error;
    require(fxtest::writeToneFile(video, spec, &error), error);

    testCategoryIcons();
    Report report;
    const QFont standard = QApplication::font();
    for (const int percent : {100, 150}) {
        QFont font = standard;
        font.setPointSizeF(standard.pointSizeF() * percent / 100.0);
        QApplication::setFont(font);
        const QString scale = QStringLiteral("%1 %").arg(percent);
        std::printf("== font %s, %d px high\n", qPrintable(scale), QFontMetrics(font).height());
        testNodes(report, scale);
        testPlacing();
        testTemplatesPlaced();
        testNumbers();
        Session(report, scale, picture, video, sequence).run();
    }
    QApplication::setFont(standard);
    measure();
    report.finish();
    return fxtest::finish("ui_layout_integrity_tests");
}
