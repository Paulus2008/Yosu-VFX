// The Audio page on screen (offscreen platform): track modes and layout in
// the mixer, the surround room (projection, drag, wheel, radius handle, keys,
// both views), the audio export dialog, and all of it together in the main
// window. FX_UI_GRAB=<directory> saves pictures of the page.

#include "Support/MediaFixtures.h"
#include "Support/TestCheck.h"

#include "App/Audio/AudioMixerPanel.h"
#include "App/Audio/OutputRoutingDialog.h"
#include "App/Audio/SpatialPanel.h"
#include "App/Audio/SpatialProjection.h"
#include "App/Audio/SpatialViewport.h"
#include "App/Audio/SpeakerLevelBar.h"
#include "App/Audio/SpeakerList.h"
#include "App/Export/AudioExportDialog.h"
#include "App/MainWindow.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineWidget.h"
#include "backend/Audio/Library/SoundCatalog.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDial>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPixmap>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>

#include <cmath>
#include <cstdio>

using fxtest::check;
using fxtest::require;

namespace {

QString text(const char* value) {
    return QString::fromUtf8(value);
}

template<typename Widget>
Widget* child(QWidget& parent, const char* name) {
    Widget* found = nullptr;
    // The panels have no Q_OBJECT, so findChild<SpatialViewport*>() is out.
    for (QWidget* widget : parent.findChildren<QWidget*>(QLatin1String(name))) {
        found = found ? found : dynamic_cast<Widget*>(widget);
    }
    require(found != nullptr, text("Widget missing: ") + QLatin1String(name));
    return found;
}

void save(QWidget& widget, const char* name) {
    const QString directory = qEnvironmentVariable("FX_UI_GRAB");
    if (!directory.isEmpty()) {
        widget.grab().save(QDir(directory).filePath(QLatin1String(name)));
    }
}

bool near(double a, double b, double tolerance = 0.02) {
    return std::abs(a - b) < tolerance;
}

void mouse(QWidget& widget, QEvent::Type type, const QPointF& at, Qt::KeyboardModifiers modifiers = {}) {
    QMouseEvent event(type, at, widget.mapToGlobal(at),
                      type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, modifiers);
    QApplication::sendEvent(&widget, &event);
}

void drag(QWidget& widget, const QPointF& from, const QPointF& to, Qt::KeyboardModifiers modifiers = {}) {
    mouse(widget, QEvent::MouseButtonPress, from, modifiers);
    for (int step = 1; step <= 4; ++step) {
        mouse(widget, QEvent::MouseMove, from + (to - from) * step / 4.0, modifiers);
    }
    mouse(widget, QEvent::MouseButtonRelease, to, modifiers);
}

void wheel(QWidget& widget, const QPointF& at, int notches) {
    QWheelEvent event(at, widget.mapToGlobal(at), {}, {0, notches * 120}, Qt::NoButton, {},
                      Qt::NoScrollPhase, false);
    QApplication::sendEvent(&widget, &event);
}

// --- 1. Projection ------------------------------------------------------------------

void testProjection() {
    std::printf("== projection\n");
    SpatialProjection view;
    view.size = QSizeF(400.0, 300.0);
    check(view.project(0.0, 1.0, 0.0).pixel.y() < 150.0 && view.project(1.0, 0.0, 0.0).pixel.x() > 200.0,
          text("From above, front is not up or right not right."));
    double worst = 0.0;
    for (const bool perspective : {false, true}) {
        view.perspective = perspective;
        for (const double yaw : {-120.0, 0.0, 25.0, 180.0}) {
            for (const double pitch : {15.0, 45.0, 89.0}) {
                view.yaw = yaw;
                view.pitch = pitch;
                for (const double x : {-1.0, 0.3, 1.0}) {
                    for (const double y : {-1.0, 0.1, 1.0}) {
                        const auto back = view.floorPoint(view.project(x, y, 0.2).pixel, 0.2);
                        worst = back ? std::max({worst, std::abs(back->x() - x), std::abs(back->y() - y)}) : 1.0;
                    }
                }
            }
        }
    }
    check(worst < 1e-6, text("A pixel does not lead back to its place (%1).").arg(worst));
    view.yaw = 0.0;
    view.pitch = 30.0;
    check(view.project(0.0, 1.0, 0.0).depth > view.project(0.0, -1.0, 0.0).depth &&
              view.project(0.0, 0.0, 1.0).pixel.y() < view.project(0.0, 0.0, 0.0).pixel.y() &&
              !view.floorPoint({200.0, -4000.0}, 0.0),
          text("The perspective view is upside down."));
}

// --- 2. Mixer -----------------------------------------------------------------------

void testOutputRouting() {
    OutputRoutingDialog dialog(std::vector<QString>{text("Main L"), text("Main R"), QString(), QString()}, {},
                               SpeakerLayout::Surround51);
    check(dialog.routing().empty(), text("Channels in their order need no routing."));
    const auto choose = [&](int channel, int index) {
        auto* const combo = dialog.findChild<QComboBox*>(QStringLiteral("routing%1").arg(channel));
        combo->setCurrentIndex(index);
        emit combo->activated(index);
    };
    auto* const fifth = child<QComboBox>(dialog, "routing5");
    check(fifth->currentIndex() == -1 && fifth->itemText(1) == text("1: Main L") && fifth->itemText(3) == text("3"),
          text("The outputs are not named."));
    choose(1, 2); // left on output 2: the right one moves to output 1
    check(dialog.routing()[0] == 1 && dialog.routing()[1] == 0 && dialog.routing()[4] == 4,
          text("Two channels share an output."));
    choose(3, 0);
    check(dialog.routing()[2] == -1 && child<QComboBox>(dialog, "routingFirst")->currentIndex() == -1,
          text("A channel cannot be left out."));
}

void testMixerPanel() {
    std::printf("== mixer panel\n");
    AudioMixerPanel panel;
    panel.setTracks({{5, text("A1")}, {6, text("A2")}});
    AudioMix mix;
    int changes = 0;
    panel.setChangedHandler([&](const AudioMix& changed) { mix = changed; ++changes; });
    AudioTrackMix strip;
    strip.spatial.edit(0, {0.4F, 0.2F, 0.1F, 0.3F}, false);
    AudioMix start;
    start.setTrack(6, strip);
    panel.setMix(start);
    check(changes == 0, text("Showing a mix changes it."));
    auto* second = child<QWidget>(panel, "mixerStrip_6");
    auto* mode = child<QComboBox>(*second, "mixerMode");
    auto* pan = child<QWidget>(*second, "mixerPan");
    check(mode->currentIndex() == 0 && pan->isEnabled(), text("A new track is not in Stereo mode."));
    mode->setCurrentIndex(1);
    check(mix.track(6).mode == AudioTrackMode::Surround && mix.track(5).mode == AudioTrackMode::Stereo &&
              pan->isEnabled(), text("The mode does not reach the mix."));
    // In the room the pan dial is the place from left to right.
    auto* dial = static_cast<QDial*>(pan);
    check(dial->value() == 40, text("The pan dial does not show the place in the room."));
    dial->setValue(-50);
    check(near(mix.track(6).spatial.at(0).x, -0.5) && near(mix.track(6).spatial.at(0).y, 0.2),
          text("The pan dial does not move the track in the room."));
    panel.setMix(start);
    mode->setCurrentIndex(1);
    child<QAbstractButton>(*second, "mixerMute")->click();
    check(mix.track(6).mute && mix.track(6).spatial == strip.spatial &&
              mix.track(6).mode == AudioTrackMode::Surround,
          text("Another control of the strip loses the position."));
    auto* layout = child<QComboBox>(panel, "mixerLayout");
    auto* monitor = child<QComboBox>(panel, "mixerMonitor");
    check(monitor->isEnabled(), text("The monitor of the source cannot be chosen."));
    layout->setCurrentIndex(layout->findText(text("7.1.2")));
    check(mix.layout() == SpeakerLayout::Surround712 && monitor->isEnabled(),
          text("The layout does not reach the mix."));
    int before = changes;
    AudioMixer::Monitoring heard;
    int told = 0;
    panel.setMonitoringHandler([&](const AudioMixer::Monitoring& chosen) { heard = chosen; ++told; });
    monitor->setCurrentIndex(1);
    check(heard.mode == AudioMixer::MonitorMode::Binaural && changes == before,
          text("Monitoring must not change the mix."));

    // Fader: a value while there are no keys, then keys at the playhead.
    auto* fader = child<QSlider>(*second, "mixerFader");
    auto* gainKey = child<QAbstractButton>(*second, "mixerGainKey");
    fader->setValue(-200);
    check(near(mix.track(6).gain.at(500), -20.0) && !mix.track(6).gain.isAnimated() && !gainKey->isChecked(),
          text("The fader does not reach the mix."));
    gainKey->click();
    panel.setPlayhead(20);
    fader->setValue(0);
    check(mix.track(6).keyFrames(AudioTrackMix::Keys::Gain) == std::vector<std::int64_t>{0, 20} && gainKey->isChecked(),
          text("The fader sets no key at the playhead."));
    panel.setPlayhead(10);
    check(fader->value() > -200 && fader->value() < 0 && !gainKey->isChecked(),
          text("The fader does not follow its keys."));
    panel.setPlayhead(0);

    // LFE send: a dial while there are no keys, then keys at the playhead.
    auto* send = child<QDial>(*second, "mixerLfe");
    auto* key = child<QAbstractButton>(*second, "mixerLfeKey");
    auto* sendValue = child<QLabel>(*second, "mixerLfeValue");
    const auto sent = [&] { return mix.track(6).lfeSend; };
    check(!send->isHidden() && send->value() == send->minimum() && sendValue->text() == text("LFE -inf"),
          text("A new track sends to the LFE."));
    send->setValue(-120);
    check(near(sent().at(0), -12.0) && !sent().isAnimated(), text("The LFE dial does not reach the mix."));
    key->click();
    panel.setPlayhead(24);
    check(sent().hasKey(0) && !key->isChecked(), text("The LFE key is not set, or shown where there is none."));
    send->setValue(0);
    panel.setPlayhead(12);
    check(sent().hasKey(24) && send->value() > -120 && send->value() < 0,
          text("The LFE dial does not follow its keys."));
    child<QAbstractButton>(*second, "mixerSolo")->click();
    check(sent().hasKey(24) && mix.track(6).solo, text("Another control loses the LFE keys."));

    // Mastering: filter, limiter, loudness.
    auto* filter = child<QComboBox>(panel, "mixerLfeFilter");
    auto* limiter = child<QComboBox>(panel, "mixerLimiter");
    check(filter->isEnabled() && limiter->currentText() == text("-1 dBTP") && filter->currentText() == text("120 Hz"),
          text("A new project has no limiter at -1 dBTP or LFE filter at 120 Hz."));
    filter->setCurrentIndex(1);
    limiter->setCurrentIndex(2);
    check(mix.lfeFilter() == LfeFilter::Hz80 && mix.limiterCeiling() == -2.0F,
          text("Filter or limiter do not reach the mix."));
    limiter->setCurrentIndex(0);
    check(!mix.limiterCeiling(), text("The limiter cannot be switched off."));
    before = changes;
    bool reset = false;
    panel.setLoudnessResetHandler([&] { reset = true; });
    child<QAbstractButton>(panel, "mixerLoudnessReset")->click();
    heard.hrtfFile = text("?");
    panel.findChild<QAction*>(text("mixerHrtfStandard"))->trigger();

    // The output: the list is asked when the menu opens.
    auto* output = child<QToolButton>(panel, "mixerOutput");
    const QString system = output->text();
    int asked = 0;
    panel.setOutputLists([&] {
        ++asked;
        return std::vector<DirectOutput::Device>{{text("id-10"), text("Ten outputs")}};
    }, [](const QString&) { return std::vector<QString>(18); });
    check(asked == 0, text("The devices are listed before anybody asks."));
    emit output->menu()->aboutToShow();
    QList<QAction*> entries = output->menu()->actions();
    const auto assign = [&] { return output->menu()->findChild<QAction*>(text("mixerAssignOutputs")); };
    check(asked == 1 && entries.size() == 7 && entries.first()->isChecked() && !entries.at(2)->isChecked() &&
              !assign()->isEnabled(),
          text("The output menu is wrong."));
    // Every speaker of 7.1.2 is listed there and in the master strip, with its
    // level and its output.
    const auto levelOf = [](QWidget& list, const char* label) {
        return child<SpeakerLevelBar>(list, QByteArray("speakerLevel").append(label).constData())->shownDb();
    };
    {
        AudioMixer::Levels moving;
        moving.layout = SpeakerLayout::Surround712;
        auto* const inMenu = child<SpeakerList>(*output->menu(), "outputMenuSpeakers");
        auto* const inStrip = child<SpeakerList>(panel, "speakerList");
        const std::array<const char*, 10> labels{"L", "R", "C", "LFE", "Lb", "Rb", "Lss", "Rss", "Ltf", "Rtf"};
        for (std::size_t channel = 0; channel < labels.size(); ++channel) {
            moving.master.fill(0.0F);
            moving.master[channel] = 1.0F;
            panel.setLevels(moving);
            for (QWidget* const list : std::initializer_list<QWidget*>{inMenu, inStrip}) {
                check(near(levelOf(*list, labels[channel]), 0.0), text("The level of %1 does not arrive.").arg(QLatin1String(labels[channel])));
            }
        }
        check(child<QToolButton>(*inMenu, "speakerOutputLss")->text() == text("Headphones"), text("It is not said what the speakers are heard on."));
        SpeakerStates told;
        panel.setSpeakerStatesHandler([&](const SpeakerStates& states) { told = states; });
        child<QAbstractButton>(*inStrip, "speakerSoloRss")->click();
        check(told.soloed == 1U << 7 && told.isSilent(0) && !told.isSilent(7), text("The solo of a speaker does not arrive."));
        panel.setSpeakerStates({1U << 2, 0});
        check(child<QAbstractButton>(*inMenu, "speakerMuteC")->isChecked() && !child<QAbstractButton>(*inStrip, "speakerSoloRss")->isChecked(),
              text("The lists do not show what the room says."));
        panel.setSpeakerStates({});
    }
    entries.at(2)->trigger();
    check(heard.output.device.id == text("id-10") && output->text() == text("Ten outputs"), text("The device is not picked."));
    check(heard.mode == AudioMixer::MonitorMode::Downmix && monitor->currentIndex() == 0,
          text("The headphones of one device are on for another one."));
    monitor->setCurrentIndex(1); // stays while only the outputs change
    emit output->menu()->aboutToShow();
    entries = output->menu()->actions();
    check(entries.at(2)->isChecked(), text("The picked device is not marked."));
    // The mix on outputs 9 to 18, through the dialog behind the last entry.
    QTimer::singleShot(0, &panel, [&] {
        auto* const dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        check(dialog != nullptr, text("No dialog for the outputs."));
        auto* const first = child<QComboBox>(*dialog, "routingFirst");
        AudioMixer::Levels loud;
        loud.layout = SpeakerLayout::Surround712;
        loud.master[8] = 0.5F;
        panel.setLevels(loud);
        check(near(child<SpeakerLevelBar>(*dialog, "routingLevel9")->shownDb(), -6.02), text("The dialog shows no levels."));
        check(first->count() == 18 && first->currentIndex() == 0, text("The outputs are not in a row."));
        first->setCurrentIndex(8);
        emit first->activated(8);
        dialog->accept();
    });
    assign()->trigger();
    const std::vector<int> routing = heard.output.routing;
    check(routing.size() == 10 && routing.front() == 8 && routing.back() == 17 &&
              heard.output.device.id == text("id-10") && heard.mode == AudioMixer::MonitorMode::Binaural,
          text("The outputs are not assigned."));
    AudioMixer::Levels direct;
    direct.layout = direct.output = SpeakerLayout::Surround712;
    panel.setLevels(direct);
    check(child<QToolButton>(panel, "speakerOutputL")->text() == text("Output 9") && child<QToolButton>(panel, "speakerOutputRtf")->text() == text("Output 18"),
          text("The assigned outputs are not shown."));
    entries.first()->trigger();
    check(heard.output.device.id.isEmpty() && output->text() == system, text("The system output does not come back."));
    check(reset && told == 6 && heard.hrtfFile.isEmpty() && changes == before, text("Reset or head do not arrive, or change the mix."));

    AudioMixer::Levels levels;
    levels.layout = SpeakerLayout::Surround712;
    levels.master[9] = 0.5F;
    levels.sources[6].count = 6; // a bed
    levels.limiterGain = 0.5F;
    levels.loudness = {-23.04F, -20.0F, -1.0F};
    panel.setLevels(levels);
    auto* source = child<QToolButton>(*second, "mixerSource");
    check(source->text() == text("Bed, 6 ch") && !source->menu()->actions().at(2)->isEnabled() &&
              child<QLabel>(panel, "mixerIntegrated")->text() == text("-23.0 LUFS") &&
              child<QLabel>(panel, "mixerTruePeak")->text() == text("-1.0 dBTP") &&
              child<QLabel>(panel, "mixerReduction")->text() == text("-6.0 dB"),
          text("Bed, loudness or reduction are not shown."));
    // Nine channels can be both; the user has the last word.
    levels.sources[6].count = 9;
    levels.sources[6].ambisonicOrder = 2;
    panel.setLevels(levels);
    check(source->text() == text("Ambisonics, order 2") && source->menu()->actions().at(2)->isEnabled(), text("The sound field is not shown."));
    source->menu()->actions().at(1)->trigger();
    panel.setLevels(levels);
    check(source->text() == text("Bed, 9 ch") && mix.track(6).multichannel == MultichannelKind::Speakers,
          text("The choice of speakers does not arrive."));
    source->menu()->actions().at(3)->trigger();
    panel.setLevels(levels);
    check(source->text() == text("3D object, 9 ch") && mix.track(6).multichannel == MultichannelKind::Object &&
              AudioMix::fromJson(mix.toJson()) == mix, text("The choice of a 3D object does not arrive."));
    levels.sources.clear();
    panel.setLevels(levels);
    check(source->isHidden(), text("The source is shown without a clip."));
    panel.grab(); // paints ten bars
    // Without an LFE there is nothing to send to.
    layout->setCurrentIndex(layout->findText(text("9.0")));
    check(send->parentWidget()->isHidden() && !filter->isEnabled(), text("9.0 offers an LFE."));
}

// --- 3. Room ------------------------------------------------------------------------

void testSpatialPanel() {
    std::printf("== surround room\n");
    SpatialPanel panel;
    panel.resize(420, 420);
    panel.setTracks({{5, text("A1")}, {6, text("A2")}, {7, text("A3")}});
    panel.show();
    auto* room = child<SpatialViewport>(panel, "spatialViewport");
    auto* combo = child<QComboBox>(panel, "spatialTrack");
    check(combo->count() == 3 && combo->isEnabled(), text("Not every audio track can be placed in the room."));

    // A Stereo track: a drag takes it into the room, with a key at the playhead.
    {
        AudioMix taken;
        panel.setChangedHandler([&](const AudioMix& changed) { taken = changed; });
        panel.setPlayhead(12);
        const QPointF from = room->projection().project(AudioTrackMix().spatial.at(0)).pixel;
        drag(*room, from, room->projection().project(-0.6, 0.4, 0.0).pixel);
        const AudioTrackMix strip = taken.track(5);
        check(strip.mode == AudioTrackMode::Surround && !strip.spatial.isAnimated() &&
                  near(strip.spatial.at(12).x, -0.6),
              text("A Stereo track is not taken into the room, or gets a key without Auto-Key."));
        // The key button alone does the same.
        panel.setMix({});
        panel.selectTrack(6);
        child<QAbstractButton>(panel, "spatialKey")->click();
        check(taken.track(6).mode == AudioTrackMode::Surround && taken.track(6).spatial.hasKey(12) &&
                  taken.track(5).mode == AudioTrackMode::Stereo,
              text("The key button does not take a Stereo track into the room."));
        for (const auto* control : panel.findChildren<QWidget*>()) {
            check(control->isEnabled(), text("Disabled: %1").arg(control->objectName()));
        }
        panel.setPlayhead(0);
    }

    AudioMix mix;
    mix.setLayout(SpeakerLayout::Surround51);
    AudioTrackMix surround;
    surround.mode = AudioTrackMode::Surround;
    surround.spatial.edit(0, {-0.5F, 0.5F, 0.0F, 0.2F}, false);
    mix.setTrack(6, surround);
    surround.spatial.edit(0, {0.5F, -0.5F, 0.5F, 0.0F}, false);
    mix.setTrack(7, surround);
    int changes = 0;
    panel.setChangedHandler([&](const AudioMix& changed) { mix = changed; ++changes; });
    panel.setMix(mix);
    check(combo->count() == 3 && combo->currentText() == text("A2") && changes == 0,
          text("The tracks are not listed."));
    const auto position = [&](int track, double frame = 0.0) { return mix.track(track).spatial.at(frame); };
    const auto pixel = [&](int track, double frame = 0.0) {
        return room->projection().project(position(track, frame)).pixel;
    };

    // From above: drag, select, wheel, radius handle.
    const auto view = [&] { return room->projection(); };
    drag(*room, pixel(6), view().project(0.6, 0.2, 0.0).pixel);
    check(near(position(6).x, 0.6) && near(position(6).y, 0.2) && near(position(6).radius, 0.2),
          text("A drag does not move the track."));
    drag(*room, pixel(7), pixel(7) + QPointF(9999.0, 0.0));
    check(combo->currentText() == text("A3") && position(7).x == 1.0F && near(position(7).z, 0.5),
          text("A drag out of the room does not end at the wall."));
    wheel(*room, pixel(7), 4);
    check(near(position(7).radius, 0.2) && near(position(6).radius, 0.2),
          text("The wheel does not change the radius."));
    const QPointF handle = SpatialViewport::radiusHandle(view(), position(7));
    drag(*room, handle, handle - QPointF(0.1 * view().unit(), 0.0));
    check(near(position(7).radius, 0.1, 0.03), text("The radius handle does not work."));
    child<QDoubleSpinBox>(panel, "spatialZ")->setValue(0.25);
    check(near(position(7).z, 0.25, 1e-6) && position(7).x == 1.0F, text("The height field does not work."));

    // Keys: Auto-Key writes all four values; a move between two keys adds one.
    auto* autoKey = child<QAbstractButton>(panel, "spatialAutoKey");
    auto* key = child<QAbstractButton>(panel, "spatialKey");
    autoKey->click();
    drag(*room, pixel(7), view().project(-0.8, 0.0, 0.0).pixel);
    panel.setPlayhead(48);
    drag(*room, pixel(7, 48), view().project(0.8, 0.0, 0.0).pixel);
    check(mix.track(7).spatial.keyFrames() == std::vector<std::int64_t>{0, 48} &&
              near(position(7, 24).x, 0.0) && key->isChecked(),
          text("Auto-Key does not set keys at the playhead."));
    autoKey->click();
    panel.setPlayhead(24);
    drag(*room, pixel(7, 24), view().project(0.0, 0.5, 0.0).pixel);
    check(!autoKey->isChecked() && mix.track(7).spatial.keyFrames() == std::vector<std::int64_t>{0, 48} && !key->isChecked() &&
              near(position(7, 24).y, 0.5) && near(position(7, 0).y, 0.5) && near(position(7, 48).y, 0.5),
          text("Without Auto-Key a drag does not move the path as a whole."));
    int sought = -1;
    panel.setSeekHandler([&](int frame) { sought = frame; });
    child<QAbstractButton>(panel, "spatialNextKey")->click();
    check(sought == 48, text("Next key goes to %1.").arg(sought));
    key->click();
    check(mix.track(7).spatial.hasKey(24), text("The key button sets no key."));
    key->click();
    check(!mix.track(7).spatial.hasKey(24), text("The key button removes no key."));

    // Perspective: over the floor, up with Shift, orbit in the empty room.
    child<QAbstractButton>(panel, "spatialPerspective")->click();
    autoKey->click();
    const SpatialPosition start = position(7, 24);
    drag(*room, pixel(7, 24), view().project(0.3, 0.4, start.z).pixel);
    check(near(position(7, 24).x, 0.3) && near(position(7, 24).y, 0.4) && near(position(7, 24).z, start.z),
          text("The drag in perspective misses."));
    drag(*room, pixel(7, 24), pixel(7, 24) - QPointF(0.0, 40.0), Qt::ShiftModifier);
    check(position(7, 24).z > start.z + 0.1F && near(position(7, 24).x, 0.3),
          text("Shift does not lift the track."));
    const double yaw = view().yaw;
    const AudioMix unturned = mix;
    drag(*room, {4.0, 4.0}, {60.0, 20.0});
    check(view().yaw != yaw && mix == unturned, text("Dragging the room does not turn the view alone."));
    save(panel, "spatial-perspective.png");
    child<QAbstractButton>(panel, "spatialPerspective")->click();
    save(panel, "spatial-top.png");
    child<QAbstractButton>(panel, "spatialClearKeys")->click();
    check(!mix.track(7).spatial.isAnimated(), text("Clear leaves keys."));

    // While playing, every frame repaints: it must be far below a frame.
    mix.setLayout(SpeakerLayout::Surround712);
    for (const int track : {5, 6, 7}) {
        AudioTrackMix moving;
        moving.mode = AudioTrackMode::Surround;
        for (int index = 0; index < 50; ++index) {
            moving.spatial.edit(index * 10, {std::sin(index * 1.0F), std::cos(index * 1.0F), 0.5F, 0.3F}, true);
        }
        mix.setTrack(track, moving);
    }
    panel.setMix(mix);
    child<QAbstractButton>(panel, "spatialPerspective")->click();
    QElapsedTimer timer;
    timer.start();
    constexpr int Frames = 100;
    QPixmap canvas(room->size());
    for (int frame = 0; frame < Frames; ++frame) {
        panel.setPlayhead(frame);
        room->render(&canvas);
    }
    const double each = timer.nsecsElapsed() / 1e6 / Frames;
    std::printf("3 moving tracks with 50 keys: %.2f ms per frame\n", each);
    check(each < 8.0, text("The room paints too slowly: %1 ms.").arg(each));

    // A sound field has no place in the room; the fields turn it.
    panel.setPlayhead(0);
    child<QAbstractButton>(panel, "spatialAutoKey")->setChecked(false);
    combo->setCurrentIndex(combo->findText(text("A3")));
    const SpatialTrack placed = mix.track(7).spatial;
    SourceChannels field;
    field.count = 4;
    field.ambisonicOrder = 1;
    panel.setSources({{7, field}});
    auto* turn = child<QDoubleSpinBox>(panel, "spatialX");
    check(combo->currentText() == text("A3") && turn->maximum() == 360.0 && turn->value() == 0.0 &&
              child<QDoubleSpinBox>(panel, "spatialRadius")->isHidden(),
          text("The fields do not show the rotation."));
    turn->setValue(90.0);
    child<QAbstractButton>(panel, "spatialKey")->click();
    panel.setPlayhead(10);
    child<QAbstractButton>(panel, "spatialAutoKey")->setChecked(true);
    child<QDoubleSpinBox>(panel, "spatialY")->setValue(-20.0);
    check(mix.track(7).rotation.at(0.0) == SoundfieldRotation{90.0F, 0.0F, 0.0F} &&
              mix.track(7).rotation.at(10.0) == SoundfieldRotation{90.0F, -20.0F, 0.0F} &&
              mix.track(7).spatial == placed,
          text("The rotation does not arrive, or the position changes."));
    panel.setSources({}); // a gap: nothing plays
    check(turn->maximum() == 360.0, text("A gap makes the sound field an object."));
    panel.setSources({{7, SourceChannels()}});
    check(turn->maximum() == 1.0 && child<QDoubleSpinBox>(panel, "spatialRadius")->isVisible(),
          text("The position does not come back."));
}

// --- 4. Export dialog ----------------------------------------------------------------

void testExportDialog(const QDir& directory, const QString& source) {
    std::printf("== export dialog\n");
    TimelineAudio audio;
    TimelineClip clip;
    clip.id = 1;
    clip.trackId = 5;
    clip.sourcePath = source.toStdString();
    clip.durationFrames = 48;
    audio.timeline = TimelineModel::of({clip});
    audio.mix.setLayout(SpeakerLayout::Surround712);
    audio.totalFrames = 48;
    audio.trackNames = {{5, text("A1")}};
    AudioExportDialog dialog(audio, directory.path());
    auto* codec = child<QComboBox>(dialog, "audioExportCodec");
    auto* bits = child<QComboBox>(dialog, "audioExportBitDepth");
    auto* rate = child<QComboBox>(dialog, "audioExportSampleRate");
    auto* layout = child<QComboBox>(dialog, "audioExportLayout");
    check(dialog.format().codec == AudioExportCodec::Wav && dialog.format().bitDepth == 24 &&
              dialog.format().sampleRate == 48000 && dialog.format().layout == SpeakerLayout::Surround712,
          text("The dialog does not start with the project layout as WAV."));
    dialog.setOutputPath(directory.filePath(text("Mix 1.2")));
    check(dialog.outputPath() == directory.filePath(text("Mix 1.2.wav")), text("Wrong suffix: ") + dialog.outputPath());
    codec->setCurrentIndex(codec->findText(text("Opus")));
    check(!bits->isEnabled() && rate->count() == 1 && layout->count() == 1 &&
              dialog.format().layout == SpeakerLayout::Stereo &&
              dialog.outputPath() == directory.filePath(text("Mix 1.2.opus")),
          text("Opus does not limit the choices."));
    save(dialog, "audio-export-opus.png");
    codec->setCurrentIndex(0);
    check(bits->isEnabled() && dialog.format().bitDepth == 24 && layout->count() == 2,
          text("Going back to WAV loses the choices."));
    auto* stems = child<QCheckBox>(dialog, "audioExportStems");
    codec->setCurrentIndex(codec->findText(text("ADM"), Qt::MatchStartsWith));
    check(!stems->isEnabled() && layout->count() == 1 && dialog.format().codec == AudioExportCodec::Adm &&
              dialog.format().layout == SpeakerLayout::Surround712 && dialog.outputPath().endsWith(text(".wav")),
          text("ADM does not fix layout and stems."));
    save(dialog, "audio-export-adm.png");
    codec->setCurrentIndex(0);
    layout->setCurrentIndex(0);
    stems->setChecked(true);
    child<QAbstractButton>(dialog, "audioExportStart")->click();
    check(QTest::qWaitFor([&] { return dialog.succeeded(); }, 10000),
          child<QLabel>(dialog, "audioExportStatus")->text());
    check(child<QLabel>(dialog, "audioExportStatus")->text().contains(text("LUFS")),
          text("The export does not say how loud it is."));
    save(dialog, "audio-export-done.png");
    const fxtest::AudioStreamInfo info = fxtest::probeAudio(directory.filePath(text("Mix 1.2.wav")));
    check(info.channels == 10 && near(info.seconds, 2.0) &&
              QFile::exists(directory.filePath(text("Mix 1.2 - A1.wav"))),
          text("The exported file is wrong: %1 channels, %2 s.").arg(info.channels).arg(info.seconds));
}

// --- 5. Main window ------------------------------------------------------------------

void testMainWindow(const QDir& directory, const QString& source) {
    std::printf("== main window\n");
    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    TimelineWidget* timeline = nullptr;
    for (QWidget* widget : window.findChildren<QWidget*>()) {
        timeline = timeline ? timeline : dynamic_cast<TimelineWidget*>(widget);
    }
    require(timeline != nullptr, text("No timeline."));
    check(window.findChild<QAction*>(text("exportAudioAction")) != nullptr &&
              window.findChild<QAction*>(text("exportVideoAction")) != nullptr,
          text("The export actions are missing."));
    QJsonArray clips;
    for (const int track : {5, 6}) {
        clips.append(QJsonObject{{text("id"), track}, {text("trackId"), track},
                                 {text("source"), source}, {text("startFrame"), 0},
                                 {text("durationFrames"), 96}, {text("sourceStartFrame"), 0}});
    }
    QString error;
    require(timeline->loadClips(clips, &error), error);
    child<QAbstractButton>(window, "page_audio")->click();
    auto* mixer = child<QWidget>(window, "audioMixerPanel");
    auto* panel = child<QWidget>(window, "spatialPanel");
    check(mixer->isVisible() && panel->isVisible(), text("The Audio page does not show mixer and room."));

    // The mode in the mixer opens the track in the room; both edit one mix.
    auto* strip = child<QWidget>(window, "mixerStrip_6");
    child<QComboBox>(*strip, "mixerMode")->setCurrentIndex(1);
    auto* layout = child<QComboBox>(window, "mixerLayout");
    layout->setCurrentIndex(layout->findText(text("7.1.2")));
    auto* chosen = child<QComboBox>(window, "spatialTrack");
    check(chosen->count() == 4, text("The room does not offer every audio track."));
    chosen->setCurrentIndex(1);
    child<QDial>(*strip, "mixerLfe")->setValue(-60);
    child<QAbstractButton>(*panel, "spatialAutoKey")->click();
    child<QDoubleSpinBox>(*panel, "spatialX")->setValue(-0.9);
    timeline->seekToFrame(48);
    child<QDoubleSpinBox>(*panel, "spatialX")->setValue(0.9);
    child<QDoubleSpinBox>(*panel, "spatialZ")->setValue(0.8);
    child<QDoubleSpinBox>(*panel, "spatialRadius")->setValue(0.3);
    timeline->seekToFrame(24);
    check(near(child<QDoubleSpinBox>(*panel, "spatialX")->value(), 0.0),
          text("The room does not follow the playhead."));
    // The mixer after the room: the position stays.
    child<QAbstractButton>(*strip, "mixerSolo")->click();
    check(near(child<QDoubleSpinBox>(*panel, "spatialX")->value(), 0.0) &&
              child<QAbstractButton>(*panel, "spatialNextKey")->isEnabled(),
          text("The mixer loses the keys of the room."));
    QApplication::processEvents();
    save(window, "audio-page-top.png");
    child<QAbstractButton>(*panel, "spatialPerspective")->click();
    QTest::qWait(100); // the meters take the bus of the new layout
    save(window, "audio-page-3d.png");

    // Direct in the mixer, the processing beside the room and in a window of
    // its own, a bundled sound dropped into the project, the record button.
    child<QComboBox>(*strip, "mixerMode")->setCurrentIndex(2);
    timeline->setTrackExpanded(6, true);
    check(timeline->outputTracks() == std::vector<int>{6}, text("A direct track has no rows for its speakers."));
    auto* const tabs = child<QTabWidget>(window, "audioTabs");
    auto* const target = child<QComboBox>(window, "processingTarget");
    tabs->setCurrentIndex(1);
    target->setCurrentIndex(target->findData(6));
    child<QAbstractButton>(window, "compressorOn")->click();
    child<QDoubleSpinBox>(window, "compressorRatio")->setValue(8.0);
    child<QAbstractButton>(*strip, "mixerSolo")->click(); // an edit from the other side
    check(near(child<QDoubleSpinBox>(window, "compressorRatio")->value(), 8.0) &&
              child<QAbstractButton>(window, "compressorOn")->isChecked(),
          text("The mixer loses the compressor."));
    timeline->undo();
    timeline->undo();
    timeline->undo();
    check(!child<QAbstractButton>(window, "compressorOn")->isChecked() || !near(child<QDoubleSpinBox>(window, "compressorRatio")->value(), 8.0),
          text("Undo does not reach the processing."));
    save(window, "audio-page-processing.png");
    child<QAbstractButton>(*tabs, "popoutButton")->click();
    QTest::qWait(80); // one round of the meters with the page in its own window
    check(child<QWidget>(window, "popoutWindow")->isVisible() && tabs->count() == 2, text("The page has no window of its own."));
    child<QWidget>(window, "popoutWindow")->close();
    const QString sound = soundPath(SoundCatalog.front());
    check(window.importMediaPaths({sound}) == sound && timeline->mediaInfo(sound) && timeline->mediaInfo(sound)->audio,
          text("A bundled sound does not get into the project."));
    check(child<QAbstractButton>(window, "pageBarRecord")->isEnabled(), text("No record button."));
}

} // namespace

int main(int argc, char* argv[]) {
    // Settings of the test never touch the user's.
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    AppTheme::apply(application);
    QTemporaryDir temporary;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    const QDir directory(temporary.path());
    const QString source = directory.filePath(text("tone.wav"));
    fxtest::ToneFileSpec tone;
    tone.container = text("wav");
    tone.audioCodec = text("pcm_s16le");
    tone.withVideo = false;
    tone.seconds = 5.0;
    QString error;
    require(fxtest::writeToneFile(source, tone, &error), error);
    testProjection();
    testMixerPanel();
    testOutputRouting();
    testSpatialPanel();
    testExportDialog(directory, source);
    testMainWindow(directory, source);
    return fxtest::finish("audio_page_tests");
}
