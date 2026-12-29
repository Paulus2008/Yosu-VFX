// The inspector of the selected clip and the titles.
//
//  Inspector every group on a picture, a sound with several channels and a
//           transition: values, reset, keys, undo as one step
//  Titles   every preset by drag and drop onto a track and into the node graph,
//           editable at once, saved and opened again
//
//   FX_UI_GRAB=<directory>   saves the inspector

#include "Support/MediaFixtures.h"
#include "Support/StartingTracks.h"
#include "Support/SystemFont.h"
#include "Support/TestCheck.h"
#include "Support/TimelineClicks.h"

#include "App/Effects/EffectNodeGraph.h"
#include "App/Effects/EffectsPanel.h"
#include "App/Effects/TimelineEffectsLibrary.h"
#include "App/Inspector/ClipInspector.h"
#include "App/MainWindow.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineEffectRules.h"
#include "App/Timeline/TimelineWidget.h"
#include "backend/Effects/Catalog/ClipLook.h"
#include "backend/Effects/Catalog/TextValues.h"
#include "backend/Effects/Templates/StackTemplates.h"
#include "backend/Footage/FootageReader.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"
#include "backend/RenderCore/Frames/VideoFrameProcessing.h"

#include <QAbstractScrollArea>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

using namespace fxtest;

namespace {

constexpr int RulerHeight = 36; // of the timeline

QString text(const char* value) { return QString::fromUtf8(value); }

// --- The window ---------------------------------------------------------------

template<typename Object>
Object* named(QObject& root, const char* name) {
    auto* found = root.findChild<Object*>(QLatin1String(name));
    require(found != nullptr, text("Missing: ") + QLatin1String(name));
    return found;
}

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

bool dropOn(QWidget* target, const QPointF& at, const QMimeData& data) {
    QDragEnterEvent enter(at, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &enter);
    QDragMoveEvent move(at, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &move);
    QDropEvent drop(at, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &drop);
    QApplication::processEvents();
    return enter.isAccepted() && drop.isAccepted();
}

class Window {
public:
    Window(const QString& still, const QString& video, QDir shots) : still_(still), video_(video), shots_(std::move(shots)) {
        window_.resize(1920, 1080);
        window_.show();
        timeline_ = descendant<TimelineWidget>(window_);
        inspector_ = named<QWidget>(window_, "clipInspector");
        effects_ = descendant<EffectsPanel>(window_);
        window_.importMediaPaths({still, video});
        QApplication::processEvents();
    }

    void run() {
        picture();
        slowKeys();
        channels();
        transition();
        titles();
    }

private:
    QWidget* editor(const char* name) { return named<QWidget>(*inspector_, name); }
    QDoubleSpinBox* box(const char* group, const char* parameter) {
        auto* row = editor(group)->findChild<QWidget*>(QStringLiteral("parameter_") + QLatin1String(parameter));
        require(row != nullptr, text("The inspector has no ") + QLatin1String(parameter));
        return row->findChild<QDoubleSpinBox*>();
    }
    const TimelineClip& selected() const {
        const TimelineClip* clip = timeline_->timeline().selectedClip();
        require(clip != nullptr, text("No clip is selected."));
        return *clip;
    }
    float look(int index) const {
        const TimelineClip& clip = selected();
        const EffectInstance node = clip.look ? *clip.look : ClipLook::blank(timeline_->timeline().isVideoClip(clip));
        const int frame = timeline_->playheadFrame() - clip.startFrame + clip.sourceStartFrame;
        return node.valuesAt(frame)[static_cast<std::size_t>(index)];
    }
    void selectFirst() { clickClip(*timeline_, timeline_->clips().front()); }
    // Longer than edits of one control are joined into one step.
    static void pause() { QTest::qWait(750); }
    void grab(const char* name) {
        if (shots_.path() != text(".")) {
            inspector_->grab().save(shots_.filePath(QLatin1String(name)));
        }
    }
    void load(const QJsonArray& clips) {
        QString error;
        require(timeline_->loadClips(clips, &error), error);
        timeline_->seekToFrame(0);
        QApplication::processEvents();
    }
    static QJsonObject clip(const QString& source, int track, int start, int frames, int from = 0) {
        return {{text("source"), source}, {text("trackId"), track}, {text("startFrame"), start}, {text("durationFrames"), frames},
                {text("sourceStartFrame"), from},
                // As a saved project has it: 3 s at 24 fps.
                {text("sourceRate"), source.endsWith(text(".mov")) ? text("24") : QString()}, {text("sourceFrameCount"), 72}};
    }

    void picture() {
        load({clip(video_, FirstVideoTrack, 0, 40)});
        selectFirst();
        timeline_->seekToFrame(10);
        QApplication::processEvents();
        require(inspector_->isVisibleTo(&window_) && editor("clipLookEditor")->isVisibleTo(&window_) &&
                    editor("clipRetimeEditor")->isVisibleTo(&window_) && !editor("clipFadeEditor")->isVisibleTo(&window_) &&
                    !editor("clipTitleEditor")->isVisibleTo(&window_),
                text("A video shows Transform, Cropping, Composite and Retime."));

        // Every number of the look reaches the clip and comes back by a double-click.
        const std::pair<const char*, int> numbers[]{
            {"positionX", ClipLook::PositionX}, {"positionY", ClipLook::PositionY}, {"scaleX", ClipLook::ScaleX}, {"rotation", ClipLook::Rotation},
            {"anchorX", ClipLook::AnchorX}, {"anchorY", ClipLook::AnchorY}, {"cropLeft", ClipLook::CropLeft}, {"cropRight", ClipLook::CropRight},
            {"cropTop", ClipLook::CropTop}, {"cropBottom", ClipLook::CropBottom}, {"cropSoftness", ClipLook::CropSoftness}, {"opacity", ClipLook::Opacity}};
        for (const auto& [name, index] : numbers) {
            const float standard = look(index);
            QDoubleSpinBox* field = box("clipLookEditor", name);
            const double target = field->value() > field->minimum() + 1.0 ? field->value() - 1.0 : (field->minimum() + field->maximum()) / 2.0;
            field->setValue(target);
            check(look(index) != standard, QStringLiteral("%1 does not reach the clip.").arg(QLatin1String(name)));
            QWidget* slider = nullptr;
            for (QWidget* each : field->parentWidget()->findChildren<QWidget*>()) {
                slider = each->inherits("QSlider") ? each : slider;
            }
            require(slider != nullptr, text("No slider"));
            QTest::mouseDClick(slider, Qt::LeftButton);
            check(look(index) == standard, QStringLiteral("A double-click does not reset %1.").arg(QLatin1String(name)));
        }
        // Linked scales follow each other; flips and the 19 modes are there.
        box("clipLookEditor", "scaleX")->setValue(box("clipLookEditor", "scaleX")->value() * 0.5);
        const LayerLook half = ClipLook::pictureAt(*selected().look, 10, QSize(1920, 1080));
        check(half.isPlaced(), text("A smaller clip is placed."));
        for (const char* flip : {"toggle_flipX", "toggle_flipY", "toggle_scaleLink"}) {
            auto* toggle = editor("clipLookEditor")->findChild<QCheckBox*>(QLatin1String(flip));
            require(toggle != nullptr, QLatin1String(flip));
            toggle->click();
        }
        check(look(ClipLook::FlipX) == 1.0F && look(ClipLook::FlipY) == 1.0F && look(ClipLook::ScaleLink) == 0.0F, text("Toggles"));
        auto* modes = editor("clipLookEditor")->findChild<QWidget*>(text("parameter_blend"))->findChild<QComboBox*>();
        require(modes && modes->count() == MergeModeCount, text("All blend modes of the Merge node"));
        modes->setCurrentIndex(static_cast<int>(MergeMode::Screen));
        check(look(ClipLook::Blend) == static_cast<float>(MergeMode::Screen), text("Blend mode"));

        // A drag is one step back.
        pause();
        const float before = look(ClipLook::PositionX);
        for (int i = 1; i <= 20; ++i) {
            box("clipLookEditor", "positionX")->setValue(i * 5.0);
        }
        check(look(ClipLook::PositionX) == 100.0F, text("Position after the drag"));
        timeline_->undo();
        check(look(ClipLook::PositionX) == before, text("Twenty values in a row are one step back."));
        timeline_->redo();
        check(look(ClipLook::PositionX) == 100.0F, text("Redo"));

        // Keys: diamond, second value elsewhere, the curve editor shows them.
        auto* diamond = editor("clipLookEditor")->findChild<QToolButton*>(text("keyframe_positionX"));
        require(diamond != nullptr, text("No key button"));
        diamond->click();
        timeline_->seekToFrame(30);
        QApplication::processEvents();
        box("clipLookEditor", "positionX")->setValue(300.0);
        const KeyframeTrack* keys = selected().look->animation.track(ClipLook::PositionX);
        require(keys && keys->keys().size() == 2 && keys->at(10) && keys->at(30), text("Two keys at the frames of the playhead"));
        check(editor("clipCurves")->isVisibleTo(&window_), text("The curve editor shows the keys."));
        check(diamond->text() == QString(QChar(0x25C6)), text("The diamond is full on a key."));
        timeline_->seekToFrame(20);
        QApplication::processEvents();
        check(std::abs(box("clipLookEditor", "positionX")->value() - 200.0) < 0.1 && diamond->text() == QString(QChar(0x25C7)),
              text("Between the keys the inspector follows the playhead."));

        // Retime: twice as fast is half as long.
        pause();
        box("clipRetimeEditor", "speed")->setValue(200.0);
        check(selected().retime.speedPermille == 2000 && selected().durationFrames == 20, QStringLiteral("Double speed: %1 frames").arg(selected().durationFrames));
        editor("clipRetimeEditor")->findChild<QCheckBox*>(text("toggle_reverse"))->click();
        check(selected().retime.reverse, text("Reverse"));
        // Trackers and mattes read the frames the viewer shows.
        FootageReader::Options reader;
        reader.timelineRate = timeline_->frameRate();
        reader.sourceRate = selected().sourceRate;
        reader.sourceFrameCount = selected().sourceFrameCount;
        reader.retime = selected().retime;
        for (int frame = selected().startFrame; frame < selected().endFrame(); ++frame) {
            const auto shown = mapToSourceFrame(selected().sourceTimeAt(frame, reader.timelineRate), reader.sourceRate,
                                                reader.conversion, reader.sourceFrameCount);
            require(FootageReader::sourceFrameOf(reader, frame - selected().startFrame + selected().sourceStartFrame) == shown.frame,
                    text("A tracker reads another frame than the viewer shows."));
        }
        const QJsonArray saved = TimelineJson::clips(timeline_->timeline());
        const TimelineClip kept = selected();
        load(saved);
        check(timeline_->clips().front().retime == kept.retime && timeline_->clips().front().look && *timeline_->clips().front().look == *kept.look,
              text("The project keeps look and retime."));
        selectFirst();
        QApplication::processEvents();
        QStringList facts;
        for (int i = 0; i < 6; ++i) {
            facts.push_back(named<QLabel>(*inspector_, qPrintable(QStringLiteral("clipFact%1").arg(i)))->text());
        }
        std::printf("source: %s\n", qPrintable(facts.join(text(" | "))));
        check(!facts[0].isEmpty() && !facts[1].isEmpty() && !facts[2].isEmpty() && !facts[3].isEmpty(), text("Resolution, codec, colour, rate"));
        grab("inspector_picture.png");

        // What showing a clip costs: it happens at every frame of the playback.
        QElapsedTimer timer;
        timer.start();
        constexpr int Rounds = 200;
        for (int i = 0; i < Rounds; ++i) {
            timeline_->seekToFrame(i % 20);
        }
        std::printf("seek with inspector: %.2f ms\n", static_cast<double>(timer.nsecsElapsed()) / 1e6 / Rounds);
    }

    // Half speed: two frames show one picture of the file, but not one look.
    void slowKeys() {
        QJsonObject slow = clip(video_, FirstVideoTrack, 0, 40);
        slow.insert(text("retime"), QJsonObject{{text("speedPermille"), 500}});
        load({slow});
        selectFirst();
        timeline_->seekToFrame(0);
        QApplication::processEvents();
        const auto opacity = [this] {
            const VideoFrameDescriptor* frame = window_.shownVideoFrame();
            return frame && frame->processing ? frame->processing->composition.primary.look.opacity : -1.0F;
        };
        editor("clipLookEditor")->findChild<QToolButton*>(text("keyframe_opacity"))->click();
        timeline_->seekToFrame(1);
        QApplication::processEvents();
        box("clipLookEditor", "opacity")->setValue(25.0);
        timeline_->seekToFrame(0);
        require(QTest::qWaitFor([&opacity] { return opacity() == 1.0F; }, 10000), text("The viewer shows the first frame."));
        const qint64 picture = window_.shownVideoFrame()->ptsUs;
        timeline_->seekToFrame(1);
        QApplication::processEvents();
        check(opacity() == 0.25F && window_.shownVideoFrame()->ptsUs == picture, text("The same picture, composed for the next frame."));
        timeline_->seekToFrame(0);
        QApplication::processEvents();
        check(opacity() == 1.0F, text("And back."));
    }

    void channels() {
        load({clip(video_, FirstAudioTrack, 0, 40)});
        selectFirst();
        QApplication::processEvents();
        require(editor("clipFadeEditor")->isVisibleTo(&window_) && editor("clipTrackEditor")->isVisibleTo(&window_) &&
                    editor("clipChannelMatrix")->isVisibleTo(&window_) && !editor("clipRetimeEditor")->isVisibleTo(&window_),
                text("A sound shows volume, fades, its track and its channels."));
        box("clipLookEditor", "volume")->setValue(-12.0);
        check(look(ClipLook::Volume) == -12.0F, text("Volume"));
        box("clipFadeEditor", "clipFadeIn")->setValue(8.0);
        box("clipFadeEditor", "clipFadeOut")->setValue(6.0);
        check(selected().fadeInFrames == 8 && selected().fadeOutFrames == 6, text("Fades"));
        // The file is analysed in the background; the inspector follows.
        const auto boxes = [this] {
            int count = 0;
            for (int channel = 0; channel < 16; ++channel) {
                auto* mute = inspector_->findChild<QCheckBox*>(QStringLiteral("clipChannelMute%1").arg(channel));
                count += mute && mute->isVisibleTo(&window_) ? 1 : 0;
            }
            return count;
        };
        check(QTest::qWaitFor([&boxes] { return boxes() == 6; }, 10000), QStringLiteral("5.1 has six channels, not %1").arg(boxes()));
        named<QCheckBox>(*inspector_, "clipChannelMute3")->click();
        check(named<QCheckBox>(*inspector_, "clipChannelMute3")->isChecked(), text("The LFE is muted."));
        auto* panner = editor("clipTrackEditor")->findChild<QWidget*>(text("parameter_mode"))->findChild<QComboBox*>();
        panner->setCurrentIndex(1);
        QApplication::processEvents();
        for (const char* room : {"roomX", "roomY", "roomZ", "radius"}) {
            box("clipTrackEditor", room)->setValue(0.5);
            check(box("clipTrackEditor", room)->isVisibleTo(&window_) && box("clipTrackEditor", room)->value() == 0.5, QLatin1String(room));
        }
        check(!box("clipTrackEditor", "pan")->isVisibleTo(&window_), text("In the room there is no pan."));
        grab("inspector_sound.png");
        panner->setCurrentIndex(0);
        named<QCheckBox>(*inspector_, "clipChannelMute3")->click();
    }

    void transition() {
        load({clip(video_, FirstVideoTrack, 0, 30), clip(video_, FirstVideoTrack, 30, 30, 15)});
        const int second = timeline_->clips().back().id;
        timeline_->applyTimelineEffect({TimelineEffect::Kind::Transition, TransitionKind::Wipe}, second, ClipEdge::Start);
        timeline_->selectEdgeEffect({second, ClipEdge::Start, true});
        QApplication::processEvents();
        const auto style = [&]() -> const TransitionStyle& { return timeline_->timeline().clipById(second)->transition; };
        auto* alignment = named<QComboBox>(window_, "edgeEffectAlignment");
        require(alignment->count() == 3 && alignment->isVisibleTo(&window_), text("Center, start and end at the cut"));
        alignment->setCurrentIndex(1);
        check(style().alignment == TransitionAlignment::StartAtCut, text("Start at Cut"));
        alignment->setCurrentIndex(2);
        check(style().alignment == TransitionAlignment::EndAtCut, text("End at Cut"));
        alignment->setCurrentIndex(0);
        named<QDoubleSpinBox>(window_, "edgeEffectAngle")->setValue(45.0);
        named<QDoubleSpinBox>(window_, "edgeEffectSoftness")->setValue(20.0);
        check(style().shape.turn != 0.0F && style().shape.softness > 0.0F, text("Angle and softness"));
        timeline_->undo();
        timeline_->redo();
        QApplication::processEvents();
        check(style().shape.softness > 0.0F, text("Redo of a transition"));
    }

    void titles() {
        load({});
        auto* library = descendant<TimelineEffectsLibrary>(window_);
        QListWidget* list = library->listOf(TimelineEffectsLibrary::Category::Title);
        std::vector<StackTemplates::Entry> titles;
        std::copy_if(StackTemplates::all().begin(), StackTemplates::all().end(), std::back_inserter(titles),
                     [](const StackTemplates::Entry& each) { return StackTemplates::isTitle(each.group); });
        require(library->entryCount(TimelineEffectsLibrary::Category::Title) == static_cast<int>(titles.size()), text("Every title is in the library"));
        QWidget* canvas = timeline_->findChild<QWidget*>(text("timelineCanvas"));
        std::size_t next = 0;
        for (int row = 0; row < list->count(); ++row) {
            if (list->item(row)->data(Qt::UserRole).toString().isEmpty()) {
                continue; // a heading
            }
            const StackTemplates::Entry& title = titles[next++];
            const std::unique_ptr<QMimeData> data(list->model()->mimeData({list->model()->index(row, 0)}));
            require(data && data->hasFormat(QLatin1String(TimelineTemplateMimeType)), text("A title can be dragged."));
            load({});
            const QPointF at(143, timeline_->rowMap().topOf(0) + RulerHeight + 20);
            require(dropOn(canvas, at, *data) && timeline_->clips().size() == 1, text("Dropped on a video track"));
            const TimelineClip& clip = selected();
            const EffectStack expected = StackTemplates::stack(title.id,
                                                             timeline_->stillMedia().value(QLatin1String(TimelineWidget::CompositionSource)).size(),
                                                             timeline_->frameRate());
            require(TimelineWidget::isComposition(clip.sourcePath) && clip.effects && *clip.effects == expected, text("The clip has the stack of the title."));
            check(TimelineWidget::clipName(clip) != text("Composition"), text("A title is called by its words."));

            // At once in the inspector ...
            require(editor("clipTitleEditor")->isVisibleTo(&window_), text("The inspector shows the text."));
            pause();
            auto* words = named<QPlainTextEdit>(*editor("clipTitleEditor"), "parameterWords");
            words->setPlainText(text("Neuer Titel\nÄÖÜ €"));
            auto* fonts = named<QComboBox>(*editor("clipTitleEditor"), "parameterFont");
            require(fonts->count() > 1, text("The fonts of the system"));
            fonts->setCurrentIndex(fonts->count() - 1);
            box("clipTitleEditor", "size")->setValue(64.0);
            const auto node = [this]() -> const EffectInstance& {
                for (const EffectInstance& each : selected().effects->instances()) {
                    if (TextValues::isTitle(each.effectId)) {
                        return each;
                    }
                }
                require(false, text("No text"));
                return selected().effects->instances().front();
            };
            const auto sizeOf = [](const EffectInstance& title) {
                std::size_t at = 0;
                for (const EffectParameter& parameter : EffectCatalog::instance().find(title.effectId)->parameters()) {
                    if (parameter.id == text("size")) {
                        break;
                    }
                    at += static_cast<std::size_t>(parameter.floatCount());
                }
                return title.values[at];
            };
            check(node().text == text("Neuer Titel\nÄÖÜ €") && node().font == fonts->currentText() && sizeOf(node()) == 64.0F,
                  text("Words, font and size reach the clip."));
            // ... and in the node graph.
            const EffectStack& shown = effects_->stack();
            check(shown.size() == selected().effects->size() &&
                      std::any_of(shown.instances().begin(), shown.instances().end(), [&](const EffectInstance& each) { return each.text == node().text; }),
                  text("The effects panel shows the same."));
            const QJsonArray saved = TimelineJson::clips(timeline_->timeline());
            const EffectStack kept = *selected().effects;
            load(saved);
            check(timeline_->clips().front().effects && *timeline_->clips().front().effects == kept, text("The project keeps the title."));

            // Into the graph of a clip: its nodes, no new clip.
            load({clip_(still_)});
            QApplication::processEvents();
            const int nodes = effects_->stack().size();
            require(dropOn(effects_->graph()->viewport(), QPointF(120, 80), *data), text("Dropped into the node graph"));
            check(effects_->stack().size() == nodes + expected.size() && timeline_->clips().size() == 1 &&
                      timeline_->clips().front().effects->size() == expected.size(),
                  text("The nodes of the title are in the graph."));
        }

        // A template goes the same way; a lower third has two texts.
        QListWidget* templates = library->listOf(TimelineEffectsLibrary::Category::Template);
        QListWidgetItem* lowerThird = nullptr;
        for (int row = 0; row < templates->count(); ++row) {
            QListWidgetItem* item = templates->item(row);
            const bool heading = item->data(Qt::UserRole).toString().isEmpty();
            check(heading != item->flags().testFlag(Qt::ItemIsDragEnabled), text("Only templates can be dragged, headings not."));
            lowerThird = item->data(Qt::UserRole).toString() == text("template.lowerThird.bar") ? item : lowerThird;
        }
        require(lowerThird != nullptr && library->entryCount(TimelineEffectsLibrary::Category::Template) + static_cast<int>(titles.size()) == static_cast<int>(StackTemplates::all().size()),
                text("Every template is in the library."));
        load({});
        const std::unique_ptr<QMimeData> data(templates->model()->mimeData({templates->indexFromItem(lowerThird)}));
        require(data && dropOn(canvas, QPointF(143, timeline_->rowMap().topOf(0) + RulerHeight + 20), *data) && timeline_->clips().size() == 1,
                text("A template dropped on a video track"));
        QApplication::processEvents();
        check(named<QComboBox>(*inspector_, "clipTitleNode")->count() == 2, text("A lower third has two texts."));
        grab("inspector_title.png");
    }
    static QJsonObject clip_(const QString& source) { return clip(source, FirstVideoTrack, 0, 40); }

    QString still_;
    QString video_;
    QDir shots_;
    MainWindow window_;
    TimelineWidget* timeline_ = nullptr;
    QWidget* inspector_ = nullptr;
    EffectsPanel* effects_ = nullptr;
};

} // namespace

int main(int argc, char* argv[]) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    useSystemFont();
    QFontDatabase::addApplicationFont(QDir(qEnvironmentVariable("WINDIR", "C:/Windows")).filePath(text("Fonts/arial.ttf")));
    AppTheme::apply(application);
    QTemporaryDir temporary;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    const QDir shots(qEnvironmentVariable("FX_UI_GRAB"));
    const QDir directory(temporary.path());
    const QString still = directory.filePath(text("still.png"));
    QImage image(640, 360, QImage::Format_RGB32);
    image.fill(QColor(90, 120, 150));
    require(image.save(still), text("Test picture"));
    const QString video = directory.filePath(text("video.mov"));
    ToneFileSpec spec;
    spec.container = text("mov");
    spec.audioCodec = text("pcm_s16le");
    spec.channels = 6;
    spec.seconds = 3.0;
    QString error;
    require(writeToneFile(video, spec, &error), error);

    Window(still, video, shots).run();
    return finish("inspector_and_titles_tests");
}
