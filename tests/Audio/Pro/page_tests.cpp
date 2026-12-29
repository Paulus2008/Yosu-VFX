// What the user sees and clicks: speaker boxes, equalizer curve and dynamics,
// windows of their own, the sound browser, loudness in the export dialogs, the
// output rows of the timeline and a recording from the switch in the header to
// the clip.

#include "MemoryInput.h"
#include "Suites.h"

#include "Support/MediaFixtures.h"
#include "Support/TestCheck.h"

#include "App/Audio/EqCurveView.h"
#include "App/Audio/ProcessingPanel.h"
#include "App/Audio/RecordController.h"
#include "App/Audio/SoundBrowser.h"
#include "App/Audio/SpatialPanel.h"
#include "App/Audio/SpatialViewport.h"
#include "App/Export/AudioExportDialog.h"
#include "App/Export/VideoExportOptionsDialog.h"
#include "App/Timeline/LiveLanes.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Timeline/TrackHeaders.h"
#include "App/Transport/TimelineAudioClock.h"
#include "App/Workspace/PopoutTabs.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QMenu>
#include <QLineEdit>
#include <QMimeData>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <set>
#include <thread>

using fxtest::check;
using fxtest::require;
using protests::MemoryInput;

namespace {

constexpr int Rate = 48000;

QString text(const char* value) { return QString::fromUtf8(value); }

template<typename Widget>
Widget* child(QWidget& parent, const char* name) {
    Widget* found = nullptr;
    for (QWidget* widget : parent.findChildren<QWidget*>(QLatin1String(name))) {
        found = found ? found : dynamic_cast<Widget*>(widget);
    }
    require(found != nullptr, text("Widget missing: ") + QLatin1String(name));
    return found;
}

template<typename Widget>
Widget* canvasOf(QWidget& parent) {
    for (QWidget* widget : parent.findChildren<QWidget*>()) {
        if (auto* match = dynamic_cast<Widget*>(widget)) {
            return match;
        }
    }
    require(false, text("A view is missing."));
    return nullptr;
}

void save(QWidget& widget, const char* name) {
    if (const QString directory = qEnvironmentVariable("FX_UI_GRAB"); !directory.isEmpty()) {
        widget.grab().save(QDir(directory).filePath(QLatin1String(name)));
    }
}

int channelOf(SpeakerLayout layout, const char* label) {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    for (int channel = 0; channel < info.channels; ++channel) {
        if (QLatin1String(info.speakers[static_cast<std::size_t>(channel)].label) == QLatin1String(label)) {
            return channel;
        }
    }
    require(false, text("No speaker ") + QLatin1String(label));
    return -1;
}

int bitOf(SpeakerLayout layout, const char* label) {
    return speakerLayoutInfo(layout).speakers[static_cast<std::size_t>(channelOf(layout, label))].maskBit;
}

// --- Speaker boxes --------------------------------------------------------------------

void testSpeakerBoxes() {
    std::printf("== speaker boxes\n");
    constexpr SpeakerLayout Layout = SpeakerLayout::Surround712;
    AudioMix mix;
    mix.setLayout(Layout);
    SpatialPanel panel;
    panel.setTracks({{5, text("Dialog")}, {6, text("Music")}});
    panel.setMix(mix);
    std::uint32_t silent = 0;
    panel.setSpeakerStatesHandler([&](const SpeakerStates& states) { silent = states.silent(); });
    panel.setChangedHandler([&](const AudioMix& changed) {
        mix = changed;
        panel.setMix(mix);
    });
    panel.resize(560, 560);
    panel.show();
    auto* view = canvasOf<SpatialViewport>(panel);
    const auto click = [&](const char* label, Qt::KeyboardModifiers keys = {}, Qt::MouseButton button = Qt::LeftButton) {
        QTest::mouseClick(view, button, keys, view->speakerBox(channelOf(Layout, label)).center().toPoint());
    };
    const auto sends = [&](int track) {
        std::set<int> bits;
        const AudioTrackMix strip = mix.track(track);
        for (const SpeakerSends::Send& send : strip.speakers.all()) {
            bits.insert(send.maskBit);
        }
        return bits;
    };
    const auto bits = [&](std::initializer_list<const char*> labels) {
        std::set<int> result;
        for (const char* label : labels) {
            result.insert(bitOf(Layout, label));
        }
        return result;
    };

    for (const bool perspective : {false, true}) {
        const QString where = perspective ? text("3D: ") : text("2D: ");
        view->setPerspective(perspective);
        // Every box is on screen and none hides another.
        for (int channel = 0; channel < speakerLayoutInfo(Layout).channels; ++channel) {
            check(view->rect().contains(view->speakerBox(channel).toAlignedRect()), where + QStringLiteral("box %1 is outside").arg(channel));
            for (int other = 0; other < channel; ++other) {
                check(!view->speakerBox(channel).contains(view->speakerBox(other).center()),
                      where + QStringLiteral("box %1 lies on box %2").arg(channel).arg(other));
            }
        }
        panel.selectTrack(5);
        const QImage before = view->grab().toImage();
        click("C");
        check(mix.track(5).mode == AudioTrackMode::Direct && sends(5) == bits({"C"}), where + text("a click sends the track to the centre"));
        check(view->grab().toImage() != before, where + text("the assignment is drawn"));
        click("LFE", Qt::ShiftModifier);
        click("Lss", Qt::ShiftModifier);
        check(sends(5) == bits({"C", "LFE", "Lss"}), where + text("Shift adds speakers"));
        click("C", Qt::ShiftModifier);
        check(sends(5) == bits({"LFE", "Lss"}), where + text("Shift again removes one"));
        click("R");
        check(sends(5) == bits({"R"}), where + text("a plain click is the only speaker"));
        // Pressing, dragging away and releasing is no click.
        const QPoint at = view->speakerBox(channelOf(Layout, "L")).center().toPoint();
        QTest::mousePress(view, Qt::LeftButton, {}, at);
        QTest::mouseMove(view, at + QPoint(60, 60));
        QTest::mouseRelease(view, Qt::LeftButton, {}, at + QPoint(60, 60));
        check(sends(5) == bits({"R"}), where + text("a drag is not a click"));

        panel.selectTrack(6);
        check(mix.track(6).mode == (perspective ? AudioTrackMode::Direct : AudioTrackMode::Stereo),
              where + text("the other track is as it was"));
        click("LFE");
        check(sends(6) == bits({"LFE"}) && sends(5) == bits({"R"}), where + text("only the chosen track is assigned"));
    }
    save(panel, "speakers-3d.png");

    // The same picture whichever way the assignment came: from the mixer too.
    panel.selectTrack(5);
    view->setPerspective(false);
    const QImage clicked = view->grab().toImage();
    AudioTrackMix strip = mix.track(5);
    strip.speakers.set(bitOf(Layout, "C"), -6.0F);
    mix.setTrack(5, strip);
    panel.setMix(mix);
    check(view->grab().toImage() != clicked, text("an assignment from elsewhere is mirrored"));

    // Right button: solo and mute for the ear, level of the send for the mix.
    const auto menu = [&](const char* label) {
        click(label, {}, Qt::RightButton);
        auto* found = panel.findChild<QMenu*>(QStringLiteral("speakerMenu"));
        require(found != nullptr, text("no menu on the speaker"));
        return found;
    };
    const auto choose = [&](const char* label, const char* action) {
        QMenu* const opened = menu(label);
        opened->findChild<QAction*>(QLatin1String(action))->trigger();
        opened->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    const AudioMix unchanged = mix;
    choose("L", "speakerMute");
    check(silent == 1U << channelOf(Layout, "L"), text("mute: %1").arg(silent));
    choose("L", "speakerMute");
    choose("C", "speakerSolo");
    const std::uint32_t all = (1U << speakerLayoutInfo(Layout).channels) - 1U;
    check((silent & all) == (all & ~(1U << channelOf(Layout, "C"))), text("solo silences the others: %1").arg(silent & all));
    choose("C", "speakerSolo");
    check((silent & all) == 0 && mix == unchanged, text("solo and mute are not part of the mix"));
    QMenu* const opened = menu("C");
    auto* level = opened->findChild<QDoubleSpinBox*>(QStringLiteral("speakerLevel"));
    require(level != nullptr, text("no level on a speaker the track goes to"));
    check(std::abs(level->value() + 6.0) < 0.01, text("the level that is set"));
    level->setValue(-3.5);
    check(std::abs(mix.track(5).speakers.gainDb(bitOf(Layout, "C")).value_or(0.0F) + 3.5F) < 0.01F, text("level of the send"));
    opened->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // Levels: shown at once, then falling.
    const QImage quiet = view->grab().toImage();
    std::array<float, MaxSpeakers> peaks{};
    peaks[static_cast<std::size_t>(channelOf(Layout, "Lss"))] = 0.7F;
    panel.setSpeakerLevels(peaks);
    check(view->grab().toImage() != quiet, text("the level of a box"));
    save(panel, "speakers-2d.png");
    for (int tick = 0; tick < 200; ++tick) {
        panel.setSpeakerLevels({});
    }
    check(view->grab().toImage() == quiet, text("silence again"));
}

// --- Equalizer, dynamics, sub, room -----------------------------------------------------

void testProcessingPanel() {
    std::printf("== processing panel\n");
    AudioMix mix;
    ProcessingPanel panel;
    int reports = 0;
    std::vector<std::pair<int, int>> auditions;
    panel.setTracks({{5, text("Dialog")}, {6, text("Music")}});
    panel.setChangedHandler([&](const AudioMix& changed) {
        mix = changed;
        ++reports;
    });
    panel.setAuditionHandler([&](int target, int band) { auditions.emplace_back(target, band); });
    panel.selectTrack(5);
    panel.resize(520, 900);
    panel.show();
    check(panel.target() == 5, text("the track that was chosen"));

    // Every field and switch reaches the mix and only the chosen track.
    const std::pair<const char*, double> fields[] = {
        {"gateThreshold", -42.0}, {"gateRange", -30.0}, {"gateAttack", 2.5}, {"gateHold", 95.0}, {"gateRelease", 220.0},
        {"compressorThreshold", -21.0}, {"compressorRatio", 5.5}, {"compressorAttack", 12.0}, {"compressorRelease", 340.0},
        {"compressorKnee", 9.0}, {"subOctave1", -4.0}, {"subOctave2", -9.0}, {"subDrive", 35.0}, {"subCrossover", 95.0},
        {"subMix", 60.0}, {"subLfe", -8.0}, {"roomSend", -12.0}};
    for (const auto& [name, value] : fields) {
        const AudioMix before = mix;
        child<QDoubleSpinBox>(panel, name)->setValue(value);
        check(!(mix == before) && mix.track(6) == AudioTrackMix(), text(name) + text(" does not reach the mix"));
        check(std::abs(child<QDoubleSpinBox>(panel, name)->value() - value) < 0.01, text(name) + text(" does not keep its value"));
    }
    for (const char* name : {"gateOn", "compressorOn", "compressorMakeup", "subOn", "roomByDistance"}) {
        const AudioMix before = mix;
        child<QToolButton>(panel, name)->click();
        check(!(mix == before), text(name) + text(" does not reach the mix"));
    }
    const auto strip = mix.track(5).strip;
    check(strip.gate.on && strip.compressor.on && strip.sub.on && std::abs(strip.compressor.ratio - 5.5F) < 0.01F &&
              std::abs(strip.sub.mix - 0.6F) < 0.001F && std::abs(strip.gate.thresholdDb + 42.0F) < 0.01F,
          text("the values are where they belong"));

    // A point of the curve is dragged with the mouse, Alt plays it alone.
    auto* curve = canvasOf<EqCurveView>(panel);
    const auto drag = [&](int band, const QPoint& by, Qt::KeyboardModifiers keys) {
        const QPoint from = curve->pointOf(band).toPoint();
        QTest::mousePress(curve, Qt::LeftButton, keys, from);
        QMouseEvent move(QEvent::MouseMove, QPointF(from + by), curve->mapToGlobal(QPointF(from + by)), Qt::NoButton, Qt::LeftButton, keys);
        QApplication::sendEvent(curve, &move);
        const bool audible = !auditions.empty() && auditions.back() == std::make_pair(5, band);
        QTest::mouseRelease(curve, Qt::LeftButton, keys, from + by);
        return audible;
    };
    const EqBand before = mix.track(5).strip.eq.bands[2];
    check(!drag(2, {40, -30}, {}), text("a plain drag plays everything"));
    const EqBand after = mix.track(5).strip.eq.bands[2];
    check(after.on && after.hz > before.hz && after.gainDb > before.gainDb + 1.0F,
          text("dragged band: %1 Hz %2 dB").arg(static_cast<double>(after.hz)).arg(static_cast<double>(after.gainDb)));
    check(child<QComboBox>(panel, "eqBand")->currentIndex() == 2 &&
              std::abs(child<QDoubleSpinBox>(panel, "eqGain")->value() - static_cast<double>(after.gainDb)) < 0.06,
          text("the fields follow the point"));
    check(drag(3, {-20, 20}, Qt::AltModifier) && auditions.back() == std::make_pair(5, -1), text("Alt: this band alone, until it is let go"));
    child<QComboBox>(panel, "eqShape")->setCurrentIndex(1);
    check(mix.track(5).strip.eq.bands[3].shape == EqBand::Shape::LowShelf, text("a bell becomes a shelf"));
    child<QComboBox>(panel, "eqBand")->setCurrentIndex(0);
    check(child<QComboBox>(panel, "eqSlope")->isVisible() && !child<QComboBox>(panel, "eqShape")->isVisible(), text("a cut has a slope"));
    child<QToolButton>(panel, "eqBandOn")->click();
    child<QComboBox>(panel, "eqSlope")->setCurrentIndex(2);
    child<QDoubleSpinBox>(panel, "eqHz")->setValue(80.0);
    const EqBand cut = mix.track(5).strip.eq.bands[0];
    check(cut.on && cut.slope == 48 && std::abs(cut.hz - 80.0F) < 0.1F, text("low cut"));
    child<QToolButton>(panel, "eqBandListen")->click();
    check(auditions.back() == std::make_pair(5, 0), text("Listen"));

    // The meters and the spectrum.
    const QImage still = panel.grab().toImage();
    AudioMixer::Levels levels;
    levels.reductions[5] = {0.25F, 0.5F};
    panel.setLevels(levels);
    std::vector<float> tone(8192);
    for (std::size_t index = 0; index < tone.size(); ++index) {
        tone[index] = 0.5F * std::sin(static_cast<float>(index) * 0.131F);
    }
    panel.addSamples(tone.data(), static_cast<int>(tone.size()), Rate);
    check(panel.grab().toImage() != still, text("reduction and spectrum are drawn"));
    save(panel, "processing-track.png");

    // The master: its own equalizer and the room; a track that goes away.
    child<QComboBox>(panel, "processingTarget")->setCurrentIndex(2);
    check(panel.target() == AudioMixer::Master && auditions.back().second == -1, text("another target ends the audition"));
    check(!child<QWidget>(panel, "gateSection")->isVisible() && child<QWidget>(panel, "roomSection")->isVisible(), text("the master has the room"));
    child<QComboBox>(panel, "roomKind")->setCurrentIndex(static_cast<int>(RoomKind::ConcreteTunnel));
    child<QDoubleSpinBox>(panel, "roomDecay")->setValue(1.5);
    child<QDoubleSpinBox>(panel, "roomPreDelay")->setValue(35.0);
    child<QDoubleSpinBox>(panel, "roomDamping")->setValue(70.0);
    check(mix.room().kind == RoomKind::ConcreteTunnel && std::abs(mix.room().decaySeconds - 1.5F) < 0.01F &&
              std::abs(mix.room().preDelayMs - 35.0F) < 0.01F && std::abs(mix.room().damping - 0.7F) < 0.001F,
          text("the room"));
    save(panel, "processing-master.png");
    const int before6 = reports;
    panel.setTracks({{6, text("Music")}});
    panel.selectTrack(6);
    panel.setTracks({});
    check(panel.target() == AudioMixer::Master && reports == before6, text("without tracks the master is left, and nothing was changed"));
}

// --- Windows, sounds, dialogs -------------------------------------------------------------

void testPopout() {
    std::printf("== pages in windows of their own\n");
    PopoutTabs tabs;
    auto* first = new QLabel(text("first"));
    auto* second = new QLabel(text("second"));
    tabs.addPage(first, text("First"));
    tabs.popOut(first);
    check(!tabs.isPoppedOut(first), text("the only page stays"));
    tabs.addPage(second, text("Second"));
    tabs.resize(300, 200);
    tabs.show();
    child<QToolButton>(tabs, "popoutButton")->click();
    check(tabs.isPoppedOut(first) && first->isVisible() && first->window() != tabs.window() && tabs.count() == 1, text("taken out"));
    first->window()->close();
    check(!tabs.isPoppedOut(first) && tabs.count() == 2 && tabs.widget(0) == first && first->isVisible() && first->window() == tabs.window(),
          text("closing brings it back to its place"));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    tabs.popOut(second); // and goes away with the tabs
}

void testSounds() {
    std::printf("== sound browser\n");
    SoundBrowser browser;
    int asked = 0;
    browser.setPreviewHandler([&] { ++asked; });
    browser.resize(360, 480);
    browser.show();
    auto* tree = child<QTreeWidget>(browser, "soundTree");
    auto* field = child<QLineEdit>(browser, "soundSearch");
    auto* note = child<QLabel>(browser, "soundNote");
    std::size_t sounds = 0;
    for (QTreeWidgetItemIterator each(tree); *each; ++each) {
        sounds += (*each)->flags().testFlag(Qt::ItemIsDragEnabled) ? 1U : 0U;
    }
    check(tree->topLevelItemCount() == SoundGroups && sounds == SoundCatalog.size(), text("%1 sounds").arg(sounds));
    const QTreeWidgetItem* const music = tree->topLevelItem(SoundGroups - 1);
    check(tree->topLevelItem(0)->text(0) == text("Sci-Fi & Energy") && tree->topLevelItem(5)->text(0) == text("Nature & Room Tones"), text("the categories in their order"));
    check(music->text(0) == text("Music & Scoring") && music->childCount() == 15 && music->child(0)->childCount() == 4, text("fifteen tracks, each with its four stems"));
    const auto click = [&](QTreeWidgetItem* on) {
        tree->scrollToItem(on);
        const QRect at = tree->visualItemRect(on);
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, {}, QPoint(std::min(at.center().x(), tree->viewport()->width() / 2), at.center().y()));
    };
    click(tree->topLevelItem(1)->child(2));
    check(browser.isPlaying() && asked == 1, text("a click plays it"));
    save(browser, "sounds.png");
    click(tree->topLevelItem(0)->child(0));
    check(browser.isPlaying() && asked == 2, text("another one takes over"));
    click(tree->topLevelItem(0)->child(0));
    check(!browser.isPlaying() && asked == 2, text("a second click stops it"));
    const std::unique_ptr<QMimeData> dragged(tree->model()->mimeData({tree->model()->index(2, 0, tree->model()->index(1, 0))}));
    require(dragged && dragged->hasUrls(), text("a dragged sound is a file"));
    check(QFile::exists(dragged->urls().front().toLocalFile()), text("the file is there"));

    // The search: best first, played and left by the keys.
    field->setFocus();
    QTest::keyClicks(field, text("gewitter"));
    require(tree->topLevelItemCount() > 0, text("the search finds something"));
    check(tree->currentItem() == tree->topLevelItem(0) && tree->topLevelItem(0)->text(0).contains(text("Thunder")), text("the best is marked"));
    check(note->text().contains(text("found")), note->text());
    save(browser, "sounds-search.png");
    QTest::keyClick(field, Qt::Key_Return);
    check(browser.isPlaying() && asked == 3, text("Enter plays it"));
    QTest::keyClick(field, Qt::Key_Down);
    check(tree->currentItem() == tree->topLevelItem(1) && browser.isPlaying(), text("Down goes on, the sound too"));
    QTest::keyClick(field, Qt::Key_Up);
    QTest::keyClick(field, Qt::Key_Return);
    check(!browser.isPlaying(), text("Enter stops it"));
    field->setText(text("event horizon"));
    check(tree->topLevelItem(0)->childCount() == 4, text("a track found brings its stems"));
    field->setText(text("qqzzxx"));
    check(tree->topLevelItemCount() == 0 && !note->text().isEmpty(), text("nothing fits, and it says so"));
    auto* kind = child<QComboBox>(browser, "soundKind");
    kind->setCurrentIndex(1);
    QTest::keyClick(field, Qt::Key_Escape);
    check(field->text().isEmpty() && kind->currentIndex() == 0 && tree->topLevelItemCount() == SoundGroups, text("Esc shows all"));
    kind->setCurrentIndex(2);
    check(tree->topLevelItemCount() == SoundGroups - 1, text("no empty category: all music loops"));
    kind->setCurrentIndex(0);
    child<QComboBox>(browser, "soundGroup")->setCurrentIndex(SoundGroups);
    check(tree->topLevelItemCount() == 1 && tree->topLevelItem(0)->childCount() == 15, text("only the music"));
}

void testDialogs() {
    std::printf("== loudness in the export dialogs\n");
    QTemporaryDir directory;
    AudioExportDialog audio({}, directory.path());
    VideoExportOptionsDialog video(directory.path(), QSize(1920, 1080));
    for (QComboBox* combo : {child<QComboBox>(audio, "audioExportLoudness"), child<QComboBox>(video, "exportAudioLoudness")}) {
        QStringList names;
        for (int index = 0; index < combo->count(); ++index) {
            names.append(combo->itemText(index));
        }
        check(combo->count() == 4 && combo->currentIndex() == 0, text("off to begin with: ") + names.join(QLatin1Char('|')));
        for (const char* target : {"-24", "-16", "-14"}) {
            check(names.join(QLatin1Char('|')).contains(QLatin1String(target)), text("missing: ") + QLatin1String(target));
        }
    }
}

// --- Timeline: output rows ------------------------------------------------------------------

LaneBin bin(int track, std::int64_t place, int channels, float level) {
    LaneBin result;
    result.trackId = track;
    result.bin = place;
    result.channels = channels;
    for (int channel = 0; channel < channels; ++channel) {
        result.low[static_cast<std::size_t>(channel)] = LaneBin::pack(-level);
        result.high[static_cast<std::size_t>(channel)] = LaneBin::pack(level);
    }
    return result;
}

void testLanes() {
    std::printf("== output rows\n");
    LiveLanes lanes;
    lanes.add(bin(5, 10, 6, 1.0F), Rate);
    lanes.add(bin(5, 11, 6, 0.5F), Rate);
    const std::int64_t at = 10 * LaneBin::Frames;
    check(std::abs(lanes.between(5, 3, at, at + 1).high - 1.0F) < 0.011F && !lanes.between(5, 3, at, at + 1).clipped,
          text("full scale is not over it"));
    check(!lanes.between(5, 3, 0, at).measured && !lanes.between(9, 0, at, at + 1).measured && !lanes.between(5, 0, -100, 0).measured &&
              !lanes.between(5, 0, at + 100000000, at + 100000001).measured,
          text("nothing where nothing was played"));
    lanes.add(bin(5, 12, 6, 1.01F), Rate);
    check(lanes.between(5, 0, at, at + 5000).clipped && lanes.meter(5, 0).clipped, text("over 0 dBFS is a clip"));
    for (int tick = 0; tick < 10; ++tick) {
        lanes.tick();
    }
    check(lanes.meter(5, 0).hold > 1.0F && lanes.meter(5, 0).level < 0.4F, text("the peak is held while the level falls"));
    for (int tick = 0; tick < 200; ++tick) {
        lanes.tick();
    }
    check(lanes.meter(5, 0).hold == 0.0F && lanes.meter(5, 0).clipped, text("the hold falls, the clip light stays"));
    lanes.clearClip(5, 0);
    check(!lanes.meter(5, 0).clipped && lanes.meter(5, 1).clipped, text("reset of one light"));
    lanes.add(bin(5, 10, 6, 0.2F), Rate);
    check(lanes.between(5, 3, at, at + 1).high < 0.3F, text("played again: the new sound counts"));
    lanes.add(bin(5, 10, 6, 0.2F), 44100);
    check(!lanes.between(5, 0, at + 2048, at + 2049).measured, text("another sample rate starts anew"));

    TimelineWidget timeline;
    timeline.resize(1100, 700);
    timeline.show();
    const int track = timeline.timeline().trackAt(TimelineTrackType::Audio, 0)->id;
    AudioMix mix;
    mix.setLayout(SpeakerLayout::Surround712);
    AudioTrackMix strip;
    timeline.setAudioMix(mix, false);
    timeline.setTrackExpanded(track, true);
    const int rows = timeline.rowMap().count();
    check(timeline.outputTracks().empty(), text("a stereo track has no speaker rows"));
    strip.setMode(AudioTrackMode::Direct, SpeakerLayout::Surround712);
    mix.setTrack(track, strip);
    timeline.setAudioMix(mix, false);
    check(timeline.rowMap().count() == rows + 10 && timeline.outputTracks() == std::vector<int>{track},
          text("7.1.2 has ten rows: %1").arg(timeline.rowMap().count() - rows));
    QWidget* const canvas = child<QWidget>(timeline, "timelineCanvas");
    const QImage empty = canvas->grab().toImage();
    std::vector<LaneBin> bins;
    for (int place = 0; place < 400; ++place) {
        bins.push_back(bin(track, place, 10, place > 200 && place < 230 ? 1.2F : 0.5F));
    }
    timeline.showOutputs(bins, Rate);
    const QImage drawn = canvas->grab().toImage();
    check(drawn != empty, text("the waveform is drawn"));
    int red = 0;
    for (int y = 0; y < drawn.height(); y += 2) {
        for (int x = TrackHeaders::Width + 2; x < drawn.width(); ++x) {
            red += drawn.pixelColor(x, y) == QColor(255, 72, 64) ? 1 : 0;
        }
    }
    check(red > 10, text("the clip is red: %1").arg(red));
    save(timeline, "lanes.png");
    timeline.setTrackExpanded(track, false);
    check(timeline.outputTracks().empty(), text("a closed track is not measured"));

    // Cost: one hour of the widest layout, then a picture of all of it.
    LiveLanes hour;
    const auto begin = std::chrono::steady_clock::now();
    constexpr int HourBins = 3600 * Rate / LaneBin::Frames;
    for (int place = 0; place < HourBins; ++place) {
        hour.add(bin(1, place, MaxSpeakers, 0.3F), Rate);
    }
    const auto filled = std::chrono::steady_clock::now();
    float sum = 0.0F;
    for (int channel = 0; channel < MaxSpeakers; ++channel) {
        for (int x = 0; x < 2000; ++x) {
            sum += hour.between(1, channel, x * 86400LL, (x + 1) * 86400LL).high;
        }
    }
    const double add = std::chrono::duration<double, std::micro>(filled - begin).count() / HourBins;
    const double draw = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - filled).count();
    std::printf("one bin of 10 speakers %.2f us, one hour at 2000 px in 10 rows %.1f ms [%d]\n", add, draw, sum > 0.0F ? 1 : 0);
    check(add < 20.0 && draw < 200.0, text("the rows are too slow"));
}

// --- Recording ------------------------------------------------------------------------------

// Plays into the memory input in real time, as a device does: silence, and a
// click whenever the timeline passes a whole half second.
class Speaker {
public:
    explicit Speaker(MemoryInput& input) : thread_([this, &input] {
        std::array<float, 480> block{};
        const auto begin = std::chrono::steady_clock::now();
        for (std::int64_t count = 0; !stop_; ++count) {
            std::this_thread::sleep_until(begin + std::chrono::milliseconds(10 * (count + 1)));
            block.fill(0.01F);
            const auto start = begin + std::chrono::milliseconds(10 * count); // of this block at the "microphone"
            if (const std::int64_t clickNs = click_.load(); clickNs != 0) {
                const auto at = std::chrono::steady_clock::time_point(std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::nanoseconds(clickNs)));
                const auto sample = std::chrono::duration_cast<std::chrono::nanoseconds>(at - start).count() * Rate / 1000000000;
                if (sample >= 0 && sample < static_cast<std::int64_t>(block.size())) {
                    block[static_cast<std::size_t>(sample)] = 0.9F;
                }
            }
            input.push(block.data(), static_cast<int>(block.size()));
        }
    }) {}
    ~Speaker() {
        stop_ = true;
        thread_.join();
    }
    void clickAt(std::chrono::steady_clock::time_point time) {
        click_ = std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
    }

private:
    std::atomic<bool> stop_{false};
    std::atomic<std::int64_t> click_{0};
    std::thread thread_;
};

// The clock of the program; remembers what it was told to play.
class WatchedClock final : public PlaybackClock {
public:
    explicit WatchedClock(AudioMixer* mixer) : clock_(mixer) {}
    void setFrameRate(const FrameRate& rate) override { clock_.setFrameRate(rate); }
    void prepare(const std::vector<TimelineClip>& clips) override {
        prepared = clips;
        clock_.prepare(clips);
    }
    void start(qint64 timelinePositionUs, double speed) override { clock_.start(timelinePositionUs, speed); }
    void scrub(qint64 timelinePositionUs) override { clock_.scrub(timelinePositionUs); }
    void stop() override { clock_.stop(); }
    qint64 positionUs() override { return clock_.positionUs(); }
    bool isAudioMaster() const override { return clock_.isAudioMaster(); }

    std::vector<TimelineClip> prepared;

private:
    TimelineAudioClock clock_;
};

void testRecordingOnTimeline() {
    std::printf("== recording on the timeline\n");
    QTemporaryDir directory;
    require(directory.isValid(), text("a folder"));
    AudioMixer mixer;
    mixer.setOutputEnabled(false); // its clock runs all the same
    TimelineWidget timeline;
    timeline.resize(1000, 600);
    timeline.show();
    WatchedClock clock(&mixer);
    timeline.setPlaybackClock(&clock);
    MemoryInput* input = nullptr;
    QString status;
    int imports = 0;
    RecordController::Host host;
    host.folder = [&] { return directory.filePath(text("Audio")); };
    host.import = [&](const QString& path) {
        ++imports;
        int rate = 0;
        int channels = 0;
        const std::vector<float> samples = fxtest::decodeAudioReference(path, &rate, &channels);
        timeline.registerAudioMedia(path, static_cast<qint64>(samples.size()) / channels * 1000 / rate);
        return path;
    };
    host.status = [&](const QString& message) { status = message; };
    RecordController control(&timeline, &mixer, host, std::make_unique<AudioRecorder>(std::make_unique<MemoryInput>(Rate, &input)));
    control.setPreRoll(0);
    const int track = timeline.timeline().trackAt(TimelineTrackType::Audio, 0)->id;
    QWidget* const canvas = child<QWidget>(timeline, "timelineCanvas");
    const auto pressArm = [&] {
        const VisualRowMap& rows = timeline.rowMap();
        const int row = rows.rowOfTrack(static_cast<int>(timeline.timeline().trackById(track) - timeline.timeline().tracks().data()));
        QTest::mouseClick(canvas, Qt::LeftButton, {},
                          QPoint(0, 36 + rows.topOf(row)) + TrackHeaders::rectOf(TrackHeaders::Part::Arm, rows.heightOf(row) - 2).center());
    };
    timeline.setTrackSwitch(track, TrackSwitch::Locked, true);
    pressArm();
    check(control.armedTrack() == -1 && !status.isEmpty(), text("a locked track is not armed"));
    timeline.setTrackSwitch(track, TrackSwitch::Locked, false);
    const QImage unarmed = canvas->grab().toImage();
    pressArm();
    require(control.armedTrack() == track, text("the switch arms the track"));
    check(canvas->grab().toImage() != unarmed, text("the switch shows it"));

    // A take on an empty timeline, with a click at a known place.
    {
        Speaker speaker(*input);
        control.toggle();
        require(QTest::qWaitFor([&] { return timeline.isPlaying() && mixer.positionUs() > 200000; }, 5000), text("the transport does not run"));
        // Clock and position belong together: read again if this thread was
        // interrupted in between.
        auto now = std::chrono::steady_clock::now();
        qint64 position = mixer.positionUs();
        while (std::chrono::steady_clock::now() - now > std::chrono::microseconds(200)) {
            now = std::chrono::steady_clock::now();
            position = mixer.positionUs();
        }
        speaker.clickAt(now + std::chrono::microseconds(700000 - position)); // heard at 0.7 s of the timeline
        const QImage early = canvas->grab().toImage();
        require(QTest::qWaitFor([&] { return mixer.positionUs() > 1100000; }, 5000), text("it stops too early"));
        check(canvas->grab().toImage() != early && timeline.clips().empty() && timeline.playheadFrame() > 20,
              text("the take grows on the timeline: %1").arg(timeline.playheadFrame()));
        save(timeline, "recording.png");
        control.toggle();
    }
    require(timeline.clips().size() == 1 && imports == 1, text("the take is a clip: ") + status);
    const TimelineClip clip = timeline.clips().front();
    check(clip.trackId == track && clip.sourceStartFrame == 0 && clip.startFrame == 0 && clip.durationFrames >= 24,
          text("clip at %1, %2 frames").arg(clip.startFrame).arg(clip.durationFrames));
    int rate = 0;
    int channels = 0;
    const std::vector<float> samples = fxtest::decodeAudioReference(QString::fromStdString(clip.sourcePath), &rate, &channels);
    std::size_t click = 0;
    for (std::size_t index = 0; index < samples.size(); ++index) {
        click = samples[index] > samples[click] ? index : click;
    }
    const double heard = timeline.frameRate().timeOfFrame(clip.startFrame).toMicroseconds() / 1e6 + static_cast<double>(click) / Rate;
    std::printf("a sound made at 0.7 s of the picture lies at %.4f s\n", heard);
    check(channels == 1 && rate == Rate && std::abs(heard - 0.7) < 0.005, text("the take is not in time: %1 s").arg(heard));
    timeline.undo();
    check(timeline.clips().empty(), text("a take is one step of undo"));
    timeline.redo();

    // Pre-roll: from before the punch, the clip begins at the punch; what lies
    // there is replaced from there on only.
    timeline.seekToFrame(12);
    control.setPreRoll(1);
    {
        Speaker speaker(*input);
        control.toggle();
        check(control.isActive() && !timeline.isPlaying(), text("there is no second before frame 12: it waits"));
        check(canvas->grab().toImage().pixelColor((canvas->width() + TrackHeaders::Width + 2) / 2, canvas->height() / 2 - 14).red() > 150,
              text("the countdown is on the timeline"));
        save(timeline, "countdown.png");
        require(QTest::qWaitFor([&] { return timeline.isPlaying() && mixer.positionUs() > 1000000; }, 6000), text("the pre-roll does not end"));
        // An edit meanwhile tells the mixer again what to play: still not
        // what the take replaces.
        clock.prepared.clear();
        require(timeline.setClipFadeFrames({{clip.id, {1, 0}}}), text("a fade while recording"));
        require(!clock.prepared.empty(), text("the edit does not reach the mixer"));
        for (const TimelineClip& heard : clock.prepared) {
            check(heard.trackId != track || heard.endFrame() <= 12, text("what is recorded over is heard again up to frame %1").arg(heard.endFrame()));
        }
        timeline.pausePlayback(); // the pause button ends a take as well
        require(QTest::qWaitFor([&] { return !control.isActive(); }, 1000), text("the pause does not end it"));
    }
    // What is left of the old one behind the take stays, too.
    std::vector<TimelineClip> placed = timeline.clips();
    std::sort(placed.begin(), placed.end(), [](const TimelineClip& a, const TimelineClip& b) { return a.startFrame < b.startFrame; });
    require(placed.size() >= 2, text("old and new clip: %1").arg(placed.size()));
    check(placed[1].startFrame == 12 && placed[0].endFrame() == 12 && placed[1].durationFrames >= 11 &&
              placed[0].sourcePath == clip.sourcePath && placed[1].sourcePath != clip.sourcePath &&
              (placed.size() == 2 || (placed[2].sourcePath == clip.sourcePath && placed[2].startFrame == placed[1].endFrame())),
          text("punch at %1, before it %2").arg(placed[1].startFrame).arg(placed[0].endFrame()));

    // Edges: stopped in the countdown, moved playhead, lost device.
    timeline.seekToFrame(0);
    control.setPreRoll(3);
    control.toggle();
    control.toggle();
    check(!control.isActive() && timeline.clips().size() == placed.size(), text("a countdown can be broken off"));
    control.setPreRoll(0);
    const std::size_t files = static_cast<std::size_t>(QDir(directory.filePath(text("Audio"))).entryList(QDir::Files).size());
    control.toggle();
    control.toggle();
    check(static_cast<std::size_t>(QDir(directory.filePath(text("Audio"))).entryList(QDir::Files).size()) == files,
          text("a take of nothing leaves no file"));
    {
        Speaker speaker(*input);
        control.toggle();
        require(QTest::qWaitFor([&] { return mixer.positionUs() > 700000; }, 5000), text("third take"));
        input->fail();
        require(QTest::qWaitFor([&] { return control.armedTrack() == -1; }, 1000), text("a lost device disarms"));
    }
    check(!control.isActive() && status.contains(text("unplugged")), text("and says so: ") + status);

    // The menu: inputs one by one and as a pair, monitoring, pre-roll.
    control.openMenu(track, canvas->mapToGlobal(QPoint(10, 10)));
    auto* menu = timeline.findChild<QMenu*>(QStringLiteral("recordMenu"));
    require(menu != nullptr, text("the menu"));
    QMenu* inputs = nullptr;
    for (QAction* action : menu->actions()) {
        inputs = action->text() == text("Memory") ? action->menu() : inputs;
    }
    require(inputs != nullptr, text("the device in the menu"));
    emit inputs->aboutToShow();
    QStringList names;
    for (QAction* action : inputs->actions()) {
        names.append(action->text());
    }
    check(names.contains(text("1")) && names.contains(text("2")) && names.contains(text("1 + 2")), names.join(QLatin1Char('|')));
    check(menu->findChild<QAction*>(QStringLiteral("recordMonitoring")) != nullptr &&
              menu->findChild<QMenu*>(QStringLiteral("recordPreRoll"))->actions().size() == 5, text("monitoring and pre-roll"));
    menu->close();
}

} // namespace

void protests::testPages() {
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("YosuTests"));
    QCoreApplication::setApplicationName(QStringLiteral("audio_dsp_pro_tests"));
    QSettings().clear();
    testSpeakerBoxes();
    testProcessingPanel();
    testPopout();
    testSounds();
    testDialogs();
    testLanes();
    testRecordingOnTimeline();
}
