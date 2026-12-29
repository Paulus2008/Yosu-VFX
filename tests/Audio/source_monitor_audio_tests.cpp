// The way of a sound through the real window: heard in the source monitor
// (play, J-K-L, scrubbing, stereo and headphone monitoring), cut into the
// timeline with F9 and F10, moved through the room with keys, heard there and
// in the mixdown. Both players play on a device in memory, so what is checked
// are the samples a listener would get, at real speed.

#include "App/Export/TimelineAudioMix.h"
#include "App/MainWindow.h"
#include "App/SourceMonitor/SourceMonitor.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineWidget.h"
#include "Support/MediaFixtures.h"
#include "Support/StartingTracks.h"
#include "Support/MemoryOutput.h"
#include "backend/Audio/Stream/OfflineMix.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDial>
#include <QDoubleSpinBox>
#include <QListWidget>
#include <QSettings>
#include <QSlider>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {

constexpr int Rate = 48000;
constexpr double Tone = 1000.0;

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::exit(1);
    }
}

template <typename Widget>
Widget* named(QWidget& window, const char* name) {
    auto* widget = static_cast<Widget*>(window.findChild<QWidget*>(QString::fromLatin1(name)));
    require(widget != nullptr, name);
    return widget;
}

// What a device was given, with its channels.
struct Heard {
    std::vector<float> samples;
    int channels = 2;

    fxtest::ToneAnalysis channel(int index, double hz = Tone) const {
        return fxtest::analyseChannel(samples, channels, index, Rate, hz, hz * 1.5);
    }
    // The loudest channel but the LFE.
    int loudest() const {
        int best = 0;
        for (int index = 1; index < channels; ++index) {
            if (index != 3 && channel(index).rms > channel(best).rms) {
                best = index;
            }
        }
        return best;
    }
};

struct Player {
    AudioMixer* mixer = nullptr;
    std::shared_ptr<fxtest::MemoryOutput::Record> device = std::make_shared<fxtest::MemoryOutput::Record>();

    void plugIn(AudioMixer* player, int channels) {
        mixer = player;
        mixer->setDirectOutputForTesting(std::make_unique<fxtest::MemoryOutput>(channels, device));
        mixer->setDirectDevice(QString());
        mixer->setDirectDevice(fxtest::MemoryOutput::id());
        require(mixer->isDirect(), "the player takes the device in memory");
    }
    bool sounds() const { return device->running; }
    // The next `milliseconds` as heard, without the first moment.
    Heard listen(int milliseconds) const {
        require(QTest::qWaitFor([&] { return sounds(); }, 5000), "the output starts");
        device->take();
        next(150);
        return next(milliseconds);
    }
    // So much of what the device gets, however long that takes.
    Heard next(int milliseconds) const {
        Heard heard{{}, device->playChannels};
        const auto wanted = static_cast<std::size_t>(Rate / 1000 * milliseconds * heard.channels);
        require(QTest::qWaitFor([&] {
            const std::vector<float> more = device->take();
            heard.samples.insert(heard.samples.end(), more.begin(), more.end());
            return heard.samples.size() >= wanted;
        }, 10000), "the device gets sound");
        return heard;
    }
};

struct Fixture {
    MainWindow window;
    TimelineWidget* timeline = named<TimelineWidget>(window, "timelineWidget");
    SourceMonitor* source = named<SourceMonitor>(window, "sourceMonitor");
    Player sourcePlayer;
    Player timelinePlayer;

    Fixture() {
        window.resize(1600, 1000);
        window.show();
        QApplication::setActiveWindow(&window);
    }
    void open(const QString& path) {
        for (auto* list : window.findChildren<QListWidget*>()) {
            for (int row = 0; row < list->count(); ++row) {
                if (list->item(row)->data(Qt::UserRole).toString() == path) {
                    emit list->itemActivated(list->item(row));
                    return;
                }
            }
        }
        require(false, "media bin item");
    }
    // K alone, as a tap.
    void stop() {
        QTest::keyPress(source, Qt::Key_K);
        QTest::keyRelease(source, Qt::Key_K);
    }
};

void isTone(const Heard& heard, const char* what) {
    for (const int channel : {0, 1}) {
        const fxtest::ToneAnalysis tone = heard.channel(channel);
        std::printf("%s, channel %d: rms %.3f, 1 kHz %.3f\n", what, channel, tone.rms, tone.expectedToneRatio);
        require(tone.rms > 0.05 && tone.expectedToneRatio > 0.6, what);
    }
}

// Play, J-K-L and scrubbing give the tone, and the output closes after it.
void testSource(Fixture& app, const QString& tone, const QString& surround) {
    // The mixer comes with the first sound: its device is swapped before the
    // system's has played anything.
    app.open(surround);
    app.source->setFocus();
    QTest::keyClick(app.source, Qt::Key_L);
    auto* mixer = app.window.findChild<QObject*>(QStringLiteral("sourceMixer"));
    require(mixer != nullptr, "the source monitor has a mixer");
    app.sourcePlayer.plugIn(static_cast<AudioMixer*>(mixer), 2);
    app.stop();
    app.source->seek(0);

    // 5.1 on two outputs: a downmix for speakers, both ears for headphones.
    named<QComboBox>(app.window, "mixerMonitor")->setCurrentIndex(0);
    require(app.sourcePlayer.mixer->monitorMode() == AudioMixer::MonitorMode::Downmix, "speakers reach the source monitor");
    QTest::keyClick(app.source, Qt::Key_L);
    Heard heard = app.sourcePlayer.listen(400);
    require(heard.channel(0, 440.0).expectedToneRatio > 0.8 && heard.channel(1, 440.0).expectedToneRatio < 0.1,
            "speakers: the left channel is on the left");
    app.stop();
    app.source->seek(0);
    named<QComboBox>(app.window, "mixerMonitor")->setCurrentIndex(1);
    require(app.sourcePlayer.mixer->monitorMode() == AudioMixer::MonitorMode::Binaural, "headphones reach the source monitor");
    require(QTest::qWaitFor([&] { return app.sourcePlayer.mixer->isBinauralReady(); }, 10000), "the head is loaded");
    QTest::keyClick(app.source, Qt::Key_L);
    heard = app.sourcePlayer.listen(400);
    require(heard.channel(1, 440.0).rms > 0.01 && heard.channel(1, 440.0).expectedToneRatio > 0.01,
            "headphones: the right ear hears the left speaker too");
    app.stop();
    named<QComboBox>(app.window, "mixerMonitor")->setCurrentIndex(0);

    app.open(tone);
    app.source->setFocus();
    QTest::keyClick(app.source, Qt::Key_L);
    isTone(app.sourcePlayer.listen(500), "source at 1x");
    require(app.sourcePlayer.mixer->isAudioMaster(), "the sound is the clock of the source monitor");
    QTest::keyClick(app.source, Qt::Key_L);
    require(app.source->playbackSpeed() == 2.0, "L twice");
    isTone(app.sourcePlayer.listen(400), "source at 2x");
    app.stop();
    require(app.source->playbackSpeed() == 0.0 && !app.sourcePlayer.sounds(), "K ends the sound");
    app.source->seek(80);
    QTest::keyClick(app.source, Qt::Key_J);
    isTone(app.sourcePlayer.listen(500), "source backward");
    app.stop();
    // Scrubbing: a short loop at every frame, silence soon after the last one.
    require(QTest::qWaitFor([&] { return !app.sourcePlayer.sounds(); }, 5000), "K ends the sound");
    app.sourcePlayer.device->take();
    Heard scrubbed;
    for (int step = 0; step < 24; ++step) {
        QTest::keyClick(app.source, Qt::Key_Right);
        const Heard more = app.sourcePlayer.next(40);
        if (step >= 12) { // the first places are read from the file while they pass
            scrubbed.samples.insert(scrubbed.samples.end(), more.samples.begin(), more.samples.end());
        }
    }
    require(scrubbed.channel(0).rms > 0.03 && scrubbed.channel(0).expectedToneRatio > 0.4, "scrubbing is heard");
    require(QTest::qWaitFor([&] { return !app.sourcePlayer.sounds(); }, 2000), "after scrubbing the output is free");
}

// In, Out, F9 and F10.
void testEdits(Fixture& app) {
    app.source->seek(12);
    QTest::keyClick(app.source, Qt::Key_I);
    app.source->seek(59);
    QTest::keyClick(app.source, Qt::Key_O);
    QTest::keyClick(app.source, Qt::Key_F9);
    QTest::keyClick(app.source, Qt::Key_F10);
    std::vector<TimelineClip> sounds;
    for (const TimelineClip& clip : app.timeline->clips()) {
        if (clip.trackId == fxtest::FirstAudioTrack) {
            sounds.push_back(clip);
        }
    }
    require(sounds.size() == 2 && app.timeline->totalFrames() == 96 && sounds[0].durationFrames == 48 &&
                sounds[1].startFrame == 48 && sounds[1].sourceStartFrame == 12,
            "F9 and F10 put the sound on the timeline");
}

void requireFree(Fixture& app) {
    for (const char* name : {"spatialKey", "spatialAutoKey", "spatialPreviousKey", "spatialNextKey", "spatialClearKeys",
                             "spatialX", "spatialY", "spatialZ", "spatialRadius", "spatialTrack", "spatialViewport"}) {
        require(named<QWidget>(app.window, name)->isEnabled(), name);
    }
    for (int track = 5; track <= 8; ++track) {
        auto* strip = named<QWidget>(app.window, QStringLiteral("mixerStrip_%1").arg(track).toLatin1().constData());
        for (const char* name : {"mixerFader", "mixerGainKey", "mixerPan", "mixerMode", "mixerLfe", "mixerLfeKey"}) {
            require(named<QWidget>(*strip, name)->isEnabled(), name);
        }
    }
}

// From front left to top right, straight from the Stereo track, without a
// single control that is off.
void testRoom(Fixture& app) {
    named<QAbstractButton>(app.window, "page_audio")->click();
    auto* layout = named<QComboBox>(app.window, "mixerLayout");
    layout->setCurrentIndex(layout->findText(QStringLiteral("7.1.2")));
    const auto strip = [&] { return app.timelinePlayer.mixer->mix().track(5); };
    const auto place = [&](int frame, double x, double y, double z) {
        app.timeline->seekToFrame(frame);
        requireFree(app);
        named<QDoubleSpinBox>(app.window, "spatialX")->setValue(x);
        named<QDoubleSpinBox>(app.window, "spatialY")->setValue(y);
        named<QDoubleSpinBox>(app.window, "spatialZ")->setValue(z);
        requireFree(app);
    };
    require(strip().mode == AudioTrackMode::Stereo && !named<QAbstractButton>(app.window, "spatialAutoKey")->isChecked(),
            "it starts as Stereo, without Auto-Key");
    place(0, -1.0, 1.0, 0.0);
    require(strip().mode == AudioTrackMode::Surround, "moving a Stereo track takes it into the room");
    require(strip().keyFrames(AudioTrackMix::Keys::Room).empty(), "without Auto-Key it sets no key");
    named<QAbstractButton>(app.window, "spatialAutoKey")->click();
    place(0, -0.99, 1.0, 0.0);
    place(0, -1.0, 1.0, 0.0);
    place(95, 0.7, 0.0, 0.7);
    require(strip().keyFrames(AudioTrackMix::Keys::Room) == std::vector<std::int64_t>{0, 95}, "each move sets a key");
    place(48, 0.0, 1.0, 0.0);
    require(strip().keyFrames(AudioTrackMix::Keys::Room) == std::vector<std::int64_t>{0, 48, 95}, "also between two keys");
    app.timeline->seekToFrame(20);
    requireFree(app);
}

void testMixdown(Fixture& app) {
    const std::vector<TimelineClip> clips = app.timeline->clips();
    OfflineMix mix(timelineAudioMix(app.timeline->timeline(), app.timelinePlayer.mixer->mix(), app.timeline->frameRate(), Rate),
                   SpeakerLayout::Surround712);
    QString error;
    require(mix.checkSources(&error), "the sources open");
    const auto render = [&](qint64 start, int blocks) {
        Heard heard{{}, mix.outputChannels()};
        std::vector<float> block(static_cast<std::size_t>(OfflineMix::BlockFrames * heard.channels));
        for (int index = 0; index < blocks; ++index) {
            require(mix.render(start + index * OfflineMix::BlockFrames, OfflineMix::BlockFrames, block.data()), "rendered");
            heard.samples.insert(heard.samples.end(), block.begin(), block.end());
        }
        return heard;
    };
    const Heard start = render(2048, 6);
    render(2048 + 6 * 1024, 100);
    const Heard end = render(4LL * Rate - 9 * 1024, 6);
    std::printf("mixdown: loudest channel %d (%.3f) at the start, %d (%.3f) at the end\n", start.loudest(),
                start.channel(start.loudest()).rms, end.loudest(), end.channel(end.loudest()).rms);
    require(start.loudest() == 0 && start.channel(0).rms > 0.05 && start.channel(0).expectedToneRatio > 0.8,
            "the mixdown begins front left");
    require(end.loudest() == 9 && end.channel(9).rms > 0.05 && end.channel(9).expectedToneRatio > 0.8,
            "the mixdown ends top right");
}

// The same through the player of the timeline, and who has the output.
void testTimeline(Fixture& app) {
    named<QAbstractButton>(app.window, "page_edit")->click(); // both players side by side
    app.timeline->seekToFrame(0);
    app.timeline->setFocus();
    QTest::keyClick(app.timeline, Qt::Key_L);
    Heard heard = app.timelinePlayer.listen(250);
    require(heard.channels == 10 && heard.loudest() == 0 && heard.channel(0).expectedToneRatio > 0.6,
            "the timeline begins front left");
    // Clicking into the source monitor takes the output over, and back.
    app.source->setFocus();
    require(!app.timelinePlayer.sounds() && !app.timeline->isPlaying(), "the timeline is quiet once the source has the focus");
    app.source->seek(0);
    QTest::keyClick(app.source, Qt::Key_L);
    require(app.sourcePlayer.listen(200).channel(0).rms > 0.05, "the source is heard");
    app.timeline->setFocus();
    require(!app.sourcePlayer.sounds() && app.source->playbackSpeed() == 0.0, "the source is quiet once the timeline has the focus");
    app.timeline->seekToFrame(80);
    QTest::keyClick(app.timeline, Qt::Key_L);
    heard = app.timelinePlayer.listen(200);
    require(heard.loudest() == 9 && heard.channel(9).rms > 0.05, "the timeline ends top right");
    app.timeline->pausePlayback();
}

// Every edit above goes back, sound included, and comes again.
void testUndo(Fixture& app) {
    const auto mix = [&] { return app.timelinePlayer.mixer->mix(); };
    const AudioMix finished = mix();
    int steps = 0;
    while (app.timeline->history().undoLabel()) {
        QTest::keyClick(app.timeline, Qt::Key_Z, Qt::ControlModifier);
        ++steps;
    }
    require(steps >= 3 && app.timeline->clips().empty() && mix() == AudioMix(), "Ctrl+Z back to the empty timeline");
    require(named<QComboBox>(app.window, "mixerLayout")->currentIndex() == 0, "the mixer shows it");
    while (app.timeline->history().redoLabel()) {
        QTest::keyClick(app.timeline, Qt::Key_Y, Qt::ControlModifier);
    }
    require(app.timeline->clips().size() == 4 && mix() == finished, "Ctrl+Y brings everything back");
}

} // namespace

int main(int argc, char* argv[]) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("YosuVFXTests"));
    QApplication::setApplicationName(QStringLiteral("source_monitor_audio_tests"));
    QTemporaryDir directory;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());

    // The device as the user would have picked it.
    QSettings().setValue(QStringLiteral("audio/outputId"), fxtest::MemoryOutput::id());

    fxtest::ToneFileSpec spec;
    spec.container = QStringLiteral("mov");
    spec.audioCodec = QStringLiteral("pcm_s16le");
    spec.leftHz = spec.rightHz = Tone;
    spec.seconds = 4.0;
    const QString tone = directory.filePath(QStringLiteral("tone.mov"));
    QString error;
    require(fxtest::writeToneFile(tone, spec, &error), "tone written");
    spec.container = QStringLiteral("wav");
    spec.withVideo = false;
    spec.channels = 6;
    spec.leftHz = 440.0;
    spec.rightHz = 660.0;
    const QString surround = directory.filePath(QStringLiteral("surround.wav"));
    require(fxtest::writeToneFile(surround, spec, &error), "5.1 written");

    Fixture app;
    app.window.importMediaPaths({tone, surround});
    AudioMixer* timelineMixer = nullptr;
    for (QObject* object : app.window.findChildren<QObject*>()) {
        timelineMixer = timelineMixer ? timelineMixer : dynamic_cast<AudioMixer*>(object);
    }
    require(timelineMixer != nullptr, "the timeline has a mixer");
    app.timelinePlayer.plugIn(timelineMixer, 10);

    testSource(app, tone, surround);
    testEdits(app);
    testRoom(app);
    testMixdown(app);
    testTimeline(app);
    testUndo(app);
    std::printf("source_monitor_audio_tests passed\n");
    return 0;
}
