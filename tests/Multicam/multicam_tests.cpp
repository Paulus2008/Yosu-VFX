// Multicam: recordings of one event found together by their sound (levels,
// rooms, noise, hours of length, silence, strangers), by timecode and past
// midnight; the groups and their file format; cutting angles against a
// reference, frame by frame; the panel in the window with keys, undo, sound,
// saving and nine angles; what each of it costs.

#include "../Support/CodedClip.h"
#include "../Support/MediaFixtures.h"
#include "../Support/TestCheck.h"

#include "App/MainWindow.h"
#include "App/Multicam/MulticamDialog.h"
#include "App/Multicam/MulticamPanel.h"
#include "App/Project/ProjectDocument.h"
#include "App/Theme/AppTheme.h"
#include "App/Timeline/TimelineWidget.h"
#include "backend/Audio/Sync/SoundSync.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <cmath>
#include <fstream>
#include <random>

using fxtest::check;
using fxtest::require;

namespace {

const std::atomic<bool> Never{false};

QString text(const char* value) { return QString::fromUtf8(value); }

double msSince(const QElapsedTimer& clock) { return static_cast<double>(clock.nsecsElapsed()) / 1.0e6; }

constexpr int Hz = 16000;

// Something like speech: syllables of changing length and loudness.
std::vector<float> speech(double seconds, unsigned seed) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> any(0.0F, 1.0F);
    std::vector<float> samples(static_cast<std::size_t>(seconds * Hz));
    for (std::size_t at = 0; at < samples.size();) {
        const std::size_t length = static_cast<std::size_t>(Hz * (0.06F + 0.3F * any(random)));
        const float level = any(random) < 0.3F ? 0.0F : 0.05F + 0.5F * any(random);
        const float pitch = 120.0F + 400.0F * any(random);
        for (std::size_t index = 0; index < length && at < samples.size(); ++index, ++at) {
            const float shape = std::sin(3.14159F * static_cast<float>(index) / static_cast<float>(length));
            samples[at] = level * shape * std::sin(6.28318F * pitch * static_cast<float>(index) / Hz);
        }
    }
    return samples;
}

// One recording of it: from when, how long, how loud, echo and own noise.
void record(const QString& path, const std::vector<float>& event, double from, double seconds, float level, float noise, float echo, unsigned seed) {
    std::mt19937 random(seed);
    std::normal_distribution<float> hiss(0.0F, noise);
    std::vector<qint16> samples(static_cast<std::size_t>(seconds * Hz));
    const long long first = std::llround(from * Hz);
    const auto at = [&event](long long index) { return index >= 0 && index < static_cast<long long>(event.size()) ? event[static_cast<std::size_t>(index)] : 0.0F; };
    for (std::size_t index = 0; index < samples.size(); ++index) {
        const long long source = first + static_cast<long long>(index);
        const float value = level * (at(source) + echo * at(source - 900) + 0.5F * echo * at(source - 2100)) + hiss(random);
        samples[index] = static_cast<qint16>(std::clamp(value, -1.0F, 1.0F) * 32000.0F);
    }
    std::ofstream file(path.toStdString(), std::ios::binary);
    const auto put32 = [&file](quint32 value) { file.write(reinterpret_cast<const char*>(&value), 4); };
    const auto put16 = [&file](quint16 value) { file.write(reinterpret_cast<const char*>(&value), 2); };
    const quint32 bytes = static_cast<quint32>(samples.size() * 2);
    file.write("RIFF", 4), put32(36 + bytes), file.write("WAVEfmt ", 8), put32(16), put16(1), put16(1), put32(Hz), put32(Hz * 2), put16(2), put16(16);
    file.write("data", 4), put32(bytes), file.write(reinterpret_cast<const char*>(samples.data()), bytes);
    require(file.good(), text("Fixture"));
}

void sound(const QString& root) {
    const std::vector<float> event = speech(150.0, 1);
    // Another level, room and noise each; from the middle; short.
    record(root + "/a.wav", event, 0.0, 120.0, 0.9F, 0.001F, 0.0F, 11);
    record(root + "/b.wav", event, 12.3456, 100.0, 0.05F, 0.004F, 0.6F, 12);
    record(root + "/c.wav", event, -7.7, 90.0, 0.6F, 0.05F, 0.3F, 13);
    record(root + "/d.wav", event, 70.123, 15.0, 0.3F, 0.01F, 0.2F, 14);
    record(root + "/stranger.wav", speech(100.0, 99), 0.0, 100.0, 0.8F, 0.002F, 0.0F, 15);
    record(root + "/silent.wav", {}, 0.0, 60.0, 0.0F, 0.0F, 0.0F, 16);
    const auto course = [&root](const char* name) { return SoundSync::courseOf(root + '/' + text(name), Never); };
    const SoundSync::SoundCourse a = course("a.wav");
    check(std::abs(static_cast<int>(a.size()) - 120 * SoundSync::Rate) <= 2, text("200 values a second: %1").arg(a.size()));
    double worst = 0.0;
    constexpr double Close = 0.001; // in spite of the echo
    for (const auto& [name, began] : {std::pair("b.wav", 12.3456), std::pair("c.wav", -7.7), std::pair("d.wav", 70.123)}) {
        const auto match = SoundSync::match(a, course(name), Never);
        require(match.has_value(), text(name));
        const QString first = root + "/a.wav";
        const QString second = root + '/' + text(name);
        const auto fine = SoundSync::refine({first, a}, {second, course(name)}, *match, Never);
        check(match->sure() && fine && std::abs(*fine - began) < Close,
              text("%1: %2 s, coarse %3 s, likeness %4, distinction %5").arg(text(name)).arg(fine.value_or(-1.0)).arg(match->seconds).arg(match->likeness).arg(match->distinction));
        worst = std::max(worst, std::abs(fine.value_or(match->seconds) - began));
        const auto back = SoundSync::refine({second, course(name)}, {first, a}, {-match->seconds, 1.0, 1.0}, Never);
        check(back && std::abs(*back + began) < Close, text("The other way round"));
    }
    // A hall: what comes back, thousands of times in 1.5 s, has together four
    // times the energy of what comes straight.
    std::vector<float> hallEvent = event;
    {
        std::mt19937 random(23);
        std::normal_distribution<float> any(0.0F, 1.0F);
        std::vector<std::pair<int, float>> room;
        float energy = 0.0F;
        for (int at = Hz / 125; at < Hz * 3 / 2; at += 1 + static_cast<int>(random() % 12)) {
            room.emplace_back(at, any(random) * std::exp(-6.9F * static_cast<float>(at) / (1.5F * Hz)));
            energy += room.back().second * room.back().second;
        }
        for (auto& [at, level] : room) {
            level *= 2.0F / std::sqrt(energy);
        }
        const std::size_t end = static_cast<std::size_t>(95 * Hz);
        for (const auto& [at, level] : room) {
            for (std::size_t index = static_cast<std::size_t>(28 * Hz); index < end; ++index) {
                hallEvent[index] += level * event[index - static_cast<std::size_t>(at)];
            }
        }
    }
    record(root + "/hall.wav", hallEvent, 30.0123, 60.0, 0.3F, 0.003F, 0.0F, 17);
    {
        const QString first = root + "/a.wav";
        const QString second = root + "/hall.wav";
        const SoundSync::SoundCourse hall = course("hall.wav");
        const auto match = SoundSync::match(a, hall, Never);
        require(match.has_value(), text("Hall"));
        QElapsedTimer clock;
        clock.start();
        const auto fine = SoundSync::refine({first, a}, {second, hall}, *match, Never);
        std::printf("in a hall: course %.2f ms off, refined %.3f ms off, %.0f ms\n", (match->seconds - 30.0123) * 1000.0,
                    (fine.value_or(0.0) - 30.0123) * 1000.0, msSince(clock));
        check(fine && std::abs(*fine - 30.0123) < Close, text("Hall: %1").arg(fine.value_or(-1.0)));
        const QString stranger = root + "/stranger.wav";
        check(!SoundSync::refine({first, a}, {stranger, course("stranger.wav")}, {0.0, 1.0, 1.0}, Never), text("A stranger has no phase in common."));
    }
    const auto stranger = SoundSync::match(a, course("stranger.wav"), Never);
    check(!stranger || !stranger->sure(), text("A stranger seems to fit: %1, %2").arg(stranger ? stranger->likeness : 0).arg(stranger ? stranger->distinction : 0));
    check(!SoundSync::match(a, course("silent.wav"), Never), text("Silence fits nothing."));
    check(course("missing.wav").empty() && !SoundSync::match(a, {}, Never), text("No file, no course"));

    // The whole group; b and d never ran with c alone. What is unsure lies at the start.
    std::vector<MulticamSync::Source> sources;
    for (const char* name : {"d.wav", "b.wav", "silent.wav", "a.wav", "c.wav", "stranger.wav"}) {
        sources.push_back({root + '/' + text(name), {}, {}, true});
    }
    std::atomic<int> read{0};
    const MulticamSync::Result all = MulticamSync::offsets(sources, MulticamSync::Method::Sound, Never, &read);
    const auto apart = [&all](int from, int to) { return static_cast<double>(all.offsetsUs[static_cast<std::size_t>(to)] - all.offsetsUs[static_cast<std::size_t>(from)]) / 1.0e6; };
    check(read == 6 && std::abs(apart(3, 0) - 70.123) < Close && std::abs(apart(3, 1) - 12.3456) < Close && std::abs(apart(3, 4) + 7.7) < Close,
          text("Group: %1 %2 %3").arg(apart(3, 0)).arg(apart(3, 1)).arg(apart(3, 4)));
    check(all.unsure == QStringList({root + "/silent.wav", root + "/stranger.wav"}), all.unsure.join(' '));

    // Two hours against two hours, as courses.
    std::mt19937 random(5);
    std::normal_distribution<float> any(0.0F, 1.0F);
    SoundSync::SoundCourse longA(2 * 3600 * SoundSync::Rate);
    for (float& value : longA) {
        value = any(random);
    }
    SoundSync::SoundCourse longB(longA.begin() + 123457, longA.end());
    for (float& value : longB) {
        value += 2.0F * any(random);
    }
    QElapsedTimer clock;
    clock.start();
    const auto far = SoundSync::match(longA, longB, Never);
    const double matching = msSince(clock);
    check(far && far->sure() && std::abs(far->seconds - 123457.0 / SoundSync::Rate) < 0.003, text("Hours apart: %1").arg(far ? far->seconds : 0));
    clock.restart();
    (void)course("a.wav");
    std::printf("sound: worst error %.1f ms; 2 h against 2 h %.0f ms, %.1f MB a course; reading 120 s of WAV %.0f ms\n", worst * 1000.0, matching,
                static_cast<double>(longA.size()) * 4.0 / 1048576.0, msSince(clock));
    check(matching < 8000.0, text("Matching takes too long."));

    // Cancelled in the middle: the receiver hears nothing, the wait is short.
    BackgroundTask<MulticamSync::Result> task;
    QObject receiver;
    bool heard = false;
    clock.restart();
    task.start([&](const std::atomic<bool>& stop) {
        (void)SoundSync::match(longA, longB, stop);
        return MulticamSync::Result();
    }, &receiver, [&heard](const MulticamSync::Result&) { heard = true; });
    const double started = msSince(clock);
    QTest::qWait(60);
    clock.restart();
    task.cancel();
    const double stopped = msSince(clock);
    QTest::qWait(50);
    std::printf("task: start %.2f ms, cancel %.1f ms on the caller\n", started, stopped);
    check(!heard && !task.isRunning() && stopped < 300.0, text("Cancelled, but it goes on."));
}

void timecode() {
    const FrameRate pal(25, 1);
    const std::vector<MulticamSync::Source> day{{text("a"), text("10:00:00:00"), pal, false}, {text("b"), text("10:00:02:05"), pal, false}};
    const MulticamSync::Result result = MulticamSync::offsets(day, MulticamSync::Method::Timecode, Never);
    check(MulticamSync::canUseTimecode(day) && result.offsetsUs[1] - result.offsetsUs[0] == 2200000, text("Timecode"));
    const std::vector<MulticamSync::Source> night{{text("a"), text("23:59:58:00"), pal, false}, {text("b"), text("00:00:01:00"), pal, false}, {text("c"), {}, pal, false}};
    const MulticamSync::Result later = MulticamSync::offsets(night, MulticamSync::Method::Timecode, Never);
    check(later.offsetsUs[1] - later.offsetsUs[0] == 3000000, text("Past midnight: %1").arg(later.offsetsUs[1] - later.offsetsUs[0]));
    std::vector<MulticamSync::Source> clocks{{text("a"), text("01:00:00:00"), pal, true, {}, 60000000}, {text("b"), text("01:00:30:00"), pal, true, {}, 60000000}, {text("c"), text("13:00:00:00"), pal, true, {}, 60000000}};
    const auto apartOf = [&clocks] { return MulticamSync::apart(clocks, MulticamSync::offsets(clocks, MulticamSync::Method::Timecode, Never).offsetsUs); };
    check(apartOf() == QStringList(text("c")), text("A clock that was never set stands out."));
    clocks[2].lengthUs = 0;
    clocks[2].timecode = text("01:00:59:00");
    check(apartOf().isEmpty(), text("These run together."));
    check(!MulticamSync::canUseTimecode(night) && later.unsure == QStringList(text("c")), text("One without"));
}

void markers() {
    std::vector<MulticamSync::Source> sources{{text("a"), {}, {}, false, 2000000}, {text("b"), {}, {}, false, 500000}};
    const MulticamSync::Result result = MulticamSync::offsets(sources, MulticamSync::Method::Marker, Never);
    check(MulticamSync::canUseMarkers(sources) && result.unsure.isEmpty() && result.offsetsUs[0] + 2000000 == result.offsetsUs[1] + 500000, text("The markers meet."));
    sources[1].markerUs.reset();
    check(!MulticamSync::canUseMarkers(sources) && MulticamSync::offsets(sources, MulticamSync::Method::Marker, Never).unsure == QStringList(text("b")), text("One without a marker"));

    // Shifted by hand: the clips keep their place and stay true to the group.
    TimelineClip clip;
    clip.id = 1;
    clip.trackId = 1;
    clip.startFrame = 10;
    clip.durationFrames = 50;
    clip.sourceStartFrame = 3;
    clip.sourcePath = "a";
    clip.sourceFrameCount = 100;
    clip.sourceRate = FrameRate(24, 1);
    clip.multicam = {1, 20};
    TimelineClip other = clip;
    other.id = 2;
    other.startFrame = 60;
    other.sourcePath = "b";
    TimelineModel model = TimelineModel::of({clip, other});
    const auto shift = model.shiftAngle(1, "a", 1);
    check(shift.shifted == 1 && shift.stuck == 0 && model.clips()[0].sourceStartFrame == 2 && model.clips()[0].multicam.offset == 21 &&
              model.clips()[0].startFrame == 10 && model.clips()[1].sourceStartFrame == 3,
          text("One frame later"));
    check(model.shiftAngle(1, "a", 5).stuck == 1 && model.clips()[0].sourceStartFrame == 2 && model.shiftAngle(2, "a", 1).shifted == 0, text("Not before its first frame"));

    MulticamGroups all;
    MulticamGroup group;
    group.angles = {{text("a"), 0}, {text("b"), 1000}};
    const int id = all.add(group);
    check(all.shift(id, 0, -5000) && !all.shift(id, 7, 1) && MulticamGroups::fromJson(all.toJson()).all() == all.all() && all.find(id)->angles[0].offsetUs == -5000,
          text("Below 0, and in the file"));
}

void groups() {
    MulticamGroups all;
    MulticamGroup group;
    check(all.add(group) == 0, text("Without angles there is no group."));
    group.name = text("Scene");
    group.angles = {{text("a"), 500}, {text("b"), -1500}, {text("c"), 0}};
    group.sound = 2;
    const int id = all.add(group);
    check(all.find(id)->angles[0].offsetUs == 2000 && all.find(id)->angles[1].offsetUs == 0, text("The first begins at 0."));
    const MulticamGroups read = MulticamGroups::fromJson(all.toJson());
    check(read.all() == all.all(), text("File and back"));
    check(all.replaceMedia({{text("a"), text("b")}}) && all.find(id)->angles.size() == 2 && all.find(id)->sound == 1 && !all.replaceMedia({{text("x"), text("y")}}),
          text("Two of the same become one, the sound stays its file."));
    MulticamGroups next = MulticamGroups::fromJson(all.toJson());
    check(next.remove(id) && !next.remove(id) && next.add(group) > id, text("An id is not used again."));
    QJsonArray damaged = all.toJson();
    damaged.append(QJsonObject{{text("id"), -1}});
    damaged.append(5);
    damaged.append(damaged.at(0));
    check(MulticamGroups::fromJson(damaged).all().size() == 1, text("Damaged groups are left out."));
}

// Random switches against "which angle at which group time" per frame.
void switching() {
    std::mt19937 random(7);
    const auto any = [&random](int from, int to) { return std::uniform_int_distribution<int>(from, to)(random); };
    const FrameRate rate(24, 1);
    int switched = 0;
    int refused = 0;
    for (int round = 0; round < 60; ++round) {
        std::vector<TimelineModel::Angle> angles;
        for (int index = 0; index < 4; ++index) {
            angles.push_back({"angle" + std::to_string(index), any(0, 60), rate, 0, any(80, 400)});
            angles.back().sourceFrameCount = angles.back().duration;
        }
        TimelineClip clip;
        clip.id = 1;
        clip.trackId = 1;
        clip.startFrame = 10;
        clip.durationFrames = angles[0].duration;
        clip.sourcePath = angles[0].sourcePath;
        clip.sourceRate = rate;
        clip.sourceFrameCount = angles[0].sourceFrameCount;
        clip.multicam = {1, angles[0].offset};
        TimelineModel model = TimelineModel::of({clip});
        const int end = clip.endFrame();
        std::vector<int> expected(static_cast<std::size_t>(end), -1);
        std::fill(expected.begin() + 10, expected.end(), 0);
        for (int step = 0; step < 25; ++step) {
            const int frame = any(10, end - 1);
            const int index = any(0, 3);
            const TimelineClip* at = model.clipAtFrame(frame, 1);
            require(at != nullptr, text("A hole at %1").arg(frame));
            const int until = at->endFrame();
            const TimelineModel::Angle& angle = angles[static_cast<std::size_t>(index)];
            const auto runs = [&](int place) { return place - 10 + angles[0].offset - angle.offset; };
            const bool possible = runs(frame) >= 0 && runs(frame) < angle.duration;
            const bool done = model.switchAngle(at->id, frame, angle) == TimelineModel::AngleProblem::None;
            require(done == possible, text("Possible: %1, done: %2").arg(possible).arg(done));
            (done ? switched : refused) += 1;
            for (int place = frame; done && place < until && runs(place) < angle.duration; ++place) {
                expected[static_cast<std::size_t>(place)] = index;
            }
            for (int place = 10; place < end; ++place) {
                const TimelineClip* shown = model.clipAtFrame(place, 1);
                const TimelineModel::Angle& wanted = angles[static_cast<std::size_t>(expected[static_cast<std::size_t>(place)])];
                require(shown && shown->sourcePath == wanted.sourcePath &&
                            shown->sourceStartFrame + place - shown->startFrame == place - 10 + angles[0].offset - wanted.offset,
                        text("Round %1, step %2: another picture at %3").arg(round).arg(step).arg(place));
            }
        }
    }
    std::printf("switching: %d switches, %d refused, every frame as expected\n", switched, refused);
    check(switched > 500 && refused > 20, text("Too few of either kind"));

    // Late in a long cut.
    std::vector<TimelineClip> many;
    for (int index = 0; index < 5000; ++index) {
        TimelineClip clip;
        clip.id = index + 1;
        clip.trackId = 1;
        clip.startFrame = index * 50;
        clip.durationFrames = 50;
        clip.sourcePath = "a";
        clip.sourceRate = rate;
        clip.multicam = {1, 0};
        clip.sourceStartFrame = index * 50;
        many.push_back(clip);
    }
    TimelineModel model = TimelineModel::of(std::move(many));
    const TimelineModel::Angle other{"b", 0, rate, 0, 1000000};
    QElapsedTimer clock;
    clock.start();
    for (int index = 0; index < 100; ++index) {
        require(model.switchAngle(4000 + index, (3999 + index) * 50 + 20, other) == TimelineModel::AngleProblem::None, text("Switch"));
    }
    std::printf("a switch among 5000 clips: %.3f ms\n", msSince(clock) / 100.0);
}

void inWindow(const QString& root) {
    // Nine cameras, each begins half a second after the one before.
    constexpr int Cameras = 9;
    QStringList files;
    for (int index = 0; index < Cameras; ++index) {
        fxtest::ToneFileSpec spec;
        spec.container = text("mov");
        spec.audioCodec = text("pcm_s16le");
        spec.seconds = 6.0;
        spec.leftHz = 300.0 + 100.0 * index;
        spec.timecode = text("01:00:%1:%2").arg(index / 2, 2, 10, QLatin1Char('0')).arg(index % 2 * 12, 2, 10, QLatin1Char('0'));
        files.append(root + text("/cam%1.mov").arg(index + 1));
        QString error;
        require(fxtest::writeToneFile(files.back(), spec, &error), error);
    }
    MainWindow window;
    window.resize(1600, 1000);
    window.show();
    QTest::qWait(300);
    auto* timeline = dynamic_cast<TimelineWidget*>(window.findChild<QWidget*>(text("timelineWidget")));
    auto* panel = dynamic_cast<MulticamPanel*>(window.findChild<QWidget*>(text("multicamPanel")));
    auto* bin = window.findChild<QListWidget*>(text("projectMediaBin"));
    require(timeline && panel && bin, text("Timeline, panel, bin"));
    ProjectDocument saved; // a project of its own, so that it can be saved
    QString error;
    const QString path = root + "/multi.yosuvfx";
    require(saved.save(path, &error) && window.openProjectPath(path), error);
    window.importMediaPaths(files);
    bin->selectAll();

    // From the menu of the bin to a group by timecode.
    QTimer::singleShot(100, &window, [&window] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        require(menu != nullptr, text("No menu"));
        QTimer::singleShot(200, &window, [] {
            auto* dialog = dynamic_cast<MulticamDialog*>(QApplication::activeModalWidget());
            require(dialog != nullptr, text("No dialog"));
            auto* method = dialog->findChild<QComboBox*>(text("multicamMethod"));
            check(method->count() == 3 && method->currentData().toInt() == static_cast<int>(MulticamSync::Method::Timecode), text("Timecode is offered first."));
            for (QPushButton* button : dialog->findChildren<QPushButton*>()) {
                if (button->text() == text("Create")) {
                    button->click();
                }
            }
        });
        for (QAction* action : menu->actions()) {
            if (action->text() == text("Create Multicam...")) {
                menu->close();
                require(action->isEnabled(), text("Nine can be chosen."));
                action->trigger();
                return;
            }
        }
        require(false, text("No entry in the menu"));
    });
    Q_EMIT bin->customContextMenuRequested(bin->visualItemRect(bin->item(0)).center());
    QTest::qWait(300);
    require(panel->isVisible() && panel->chosenGroup() > 0, text("The panel shows the new group."));

    window.findChild<QPushButton*>(text("multicamPlace"))->click();
    QApplication::processEvents();
    require(timeline->clips().size() == 2, text("Picture and sound: %1").arg(timeline->clips().size()));
    check(timeline->clips()[0].multicam.group > 0 && timeline->clips()[0].durationFrames == 144, text("%1 frames").arg(timeline->clips()[0].durationFrames));

    // At 5 s all nine run; every angle gets its picture.
    timeline->seekToFrame(120);

    QElapsedTimer clock;
    clock.start();
    while (panel->picturesShown() < Cameras && clock.elapsed() < 15000) {
        QTest::qWait(5);
    }
    std::printf("nine angles: pictures after %.0f ms\n", msSince(clock));
    check(panel->picturesShown() == Cameras && panel->shownGroup() == panel->chosenGroup(), text("%1 pictures, group %2 at the playhead").arg(panel->picturesShown()).arg(panel->shownGroup()));
    const QString shots = qEnvironmentVariable("FX_UI_GRAB");
    if (!shots.isEmpty()) {
        window.grab().save(shots + text("/multicam.png"));
    }

    // Keys cut; the sound stays; undo is one step.
    window.activateWindow();
    require(QTest::qWaitForWindowActive(&window), text("The window is not active."));
    timeline->setFocus();
    timeline->seekToFrame(48);
    QTest::keyClick(timeline, Qt::Key_3); // began after 1 s
    const auto shownAt = [timeline](int frame) {
        for (const TimelineClip& clip : timeline->clips()) {
            if (frame >= clip.startFrame && frame < clip.endFrame() && timeline->timeline().trackById(clip.trackId)->type == TimelineTrackType::Video) {
                return clip;
            }
        }
        return TimelineClip();
    };
    require(timeline->clips().size() == 3, text("Cut by key: %1 clips").arg(timeline->clips().size()));
    check(shownAt(47).sourcePath == files[0].toStdString() && shownAt(48).sourcePath == files[2].toStdString() && shownAt(48).sourceStartFrame == 24,
          text("Angle 3 at its frame 24: %1").arg(shownAt(48).sourceStartFrame));
    QTest::keyClick(timeline, Qt::Key_9); // begins after 4 s
    check(timeline->clips().size() == 3 && shownAt(48).sourcePath == files[2].toStdString(), text("An angle that did not record yet is refused."));
    window.findChild<QPushButton*>(text("multicamShift5"))->click();
    window.findChild<QPushButton*>(text("multicamShift-1"))->click();
    check(shownAt(48).sourceStartFrame == 20 && shownAt(47).sourceStartFrame == 0, text("Shifted by hand to frame %1").arg(shownAt(48).sourceStartFrame));
    timeline->undo(); // clicks in a row are one step
    check(shownAt(48).sourceStartFrame == 24, text("The shift undone"));
    window.findChild<QPushButton*>(text("multicamShift-5"))->click(); // the group, too
    window.findChild<QPushButton*>(text("multicamShift1"))->click();
    timeline->undo();
    timeline->undo();
    check(timeline->clips().size() == 2 && shownAt(48).sourcePath == files[0].toStdString(), text("Undone in one step"));
    timeline->redo();

    // Hidden: the keys are free, nothing is decoded.
    auto* dock = window.findChild<QDockWidget*>(text("multicamDock"));
    dock->hide();
    QTest::keyClick(timeline, Qt::Key_1);
    check(shownAt(48).sourcePath == files[2].toStdString() && panel->picturesShown() == 0, text("The hidden panel works on."));
    dock->show();

    // While playing: it goes on, and no switch holds up the interface.
    timeline->seekToFrame(96);
    timeline->togglePlayback();
    require(QTest::qWaitFor([timeline] { return timeline->isPlaying(); }, 5000), text("Playback does not start."));
    double longest = 0.0;
    int changes = 0;
    bool stopped = false;
    for (int key = 0; key < 6 && timeline->isPlaying(); ++key) {
        QTest::qWait(120);
        const std::size_t before = timeline->clips().size();
        clock.restart();
        QTest::keyClick(timeline, static_cast<Qt::Key>(Qt::Key_1 + key % 4));
        longest = std::max(longest, msSince(clock));
        changes += timeline->clips().size() != before ? 1 : 0;
        stopped |= !timeline->isPlaying();
    }
    std::printf("switching while playing: %d cuts, longest %.1f ms\n", changes, longest);
    check(changes >= 3 && !stopped, text("Playback stopped or no cut was made."));
    check(longest < 40.0, text("A switch holds up the picture."));
    if (timeline->isPlaying()) {
        timeline->togglePlayback();
    }

    // Saved and opened.
    const QJsonArray clips = TimelineJson::clips(timeline->timeline());
    window.findChild<QAction*>(text("saveProjectAction"))->trigger();
    require(ProjectDocument::load(path, &saved, &error), error);
    check(saved.multicams.size() == 1 && saved.current().clips.size() == clips.size(), text("In the file"));
    require(window.openProjectPath(path), text("Open"));
    check(TimelineJson::clips(timeline->timeline()) == clips, text("Opened, the clips are others than saved: %1, were %2").arg(timeline->clips().size()).arg(clips.size()));
    timeline->seekToFrame(48);
    QTest::qWait(100);
    check(panel->shownGroup() > 0 && panel->picturesShown() > 0, text("The group is there again, with pictures: %1").arg(panel->picturesShown()));
    timeline->setFocus();
    QTest::keyClick(timeline, Qt::Key_2);
    check(shownAt(48).sourcePath == files[1].toStdString(), text("and can be cut."));
    const auto discard = [&window] {
        QTimer::singleShot(100, &window, [] {
            if (auto* question = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                question->button(QMessageBox::Discard)->click();
            }
        });
    };

    // Clips straight from the bin, a title over them: they are angles all the same,
    // and one step of undo takes the cut back.
    {
        QJsonArray plain;
        plain.append(QJsonObject{{text("source"), files[0]}, {text("trackId"), 2}, {text("startFrame"), 0}, {text("durationFrames"), 144}});
        require(timeline->loadClips(plain, &error), error);
        require(timeline->addCompositionClip(1, 40, text("title.clean")) > 0, text("Title"));
        timeline->clearHistory();
        timeline->seekToFrame(48);
        check(panel->shownGroup() > 0, text("A clip from the bin shows its group."));
        timeline->setFocus();
        QTest::keyClick(timeline, Qt::Key_3);
        const auto below = [timeline](int frame) { return *timeline->timeline().clipAtFrame(frame, 2); };
        check(below(48).sourcePath == files[2].toStdString() && below(48).multicam.group > 0 && below(48).sourceStartFrame == 24 && below(47).sourcePath == files[0].toStdString(),
              text("Cut below a title: %1 at %2").arg(QString::fromStdString(below(48).sourcePath)).arg(below(48).sourceStartFrame));
        timeline->undo();
        check(below(48).sourcePath == files[0].toStdString() && below(48).multicam.group == 0, text("One step back"));
        // Beside the clips the panel shows the time with most angles.
        timeline->removeSelection();
        timeline->loadClips({}, &error);
        timeline->seekToFrame(0);
        check(panel->shownGroup() == 0 && QTest::qWaitFor([panel] { return panel->picturesShown() == Cameras; }, 5000),
              text("Without a clip %1 angles have pictures.").arg(panel->picturesShown()));
        discard();
        require(window.openProjectPath(path), text("Open"));
    }

    // The folder is somewhere else: the groups go along with the files.
    const QString away = root + "/away";
    require(QDir(root).mkpath(text("away")) && QFile::copy(path, away + "/multi.yosuvfx"), text("Copy the project"));
    for (const QString& file : files) {
        require(QFile::copy(file, away + '/' + QFileInfo(file).fileName()), text("Copy"));
    }
    discard();
    require(window.openProjectPath(away + "/multi.yosuvfx"), text("Open it there"));
    timeline->seekToFrame(120);
    check(QTest::qWaitFor([panel] { return panel->picturesShown() == Cameras; }, 5000), text("After a move %1 angles have pictures.").arg(panel->picturesShown()));
    timeline->seekToFrame(48);
    timeline->setFocus();
    QTest::keyClick(timeline, Qt::Key_3);
    check(shownAt(48).sourcePath == (away + "/cam3.mov").toStdString(), text("Cut to another file: %1").arg(QString::fromStdString(shownAt(48).sourcePath)));

    // A file from before the sound had clips of its own: there each clip gets it.
    ProjectDocument old = saved;
    old.multicams = {};
    old.timelines[0].editing = {};
    old.timelines[0].clips = {QJsonObject{{text("source"), files[0]}, {text("trackId"), 1}, {text("startFrame"), 0}, {text("durationFrames"), 24}}};
    require(old.save(root + "/old.yosuvfx", &error), error);
    discard();
    require(window.openProjectPath(root + "/old.yosuvfx"), text("Open the old one"));
    check(timeline->clips().size() == 2 && timeline->clips()[0].linkGroupId > 0, text("An old project has lost its sound: %1 clips").arg(timeline->clips().size()));
    discard();
    window.close();
}

// A picture converted small shows what the whole one does.
void reduced() {
    std::mt19937 random(3);
    VideoFrameDescriptor frame;
    frame.size = QSize(1920, 1080);
    frame.yStride = 1920;
    frame.uStride = frame.vStride = 960;
    frame.uOffset = 1920 * 1080;
    frame.vOffset = frame.uOffset + 960 * 540;
    frame.chromaShiftX = frame.chromaShiftY = 1;
    frame.chromaStep = 1;
    frame.planeData.resize(1920 * 1080 * 3 / 2);
    auto* bytes = reinterpret_cast<uchar*>(frame.planeData.data());
    for (int y = 0; y < 1080; ++y) {
        for (int x = 0; x < 1920; ++x) {
            bytes[y * 1920 + x] = static_cast<uchar>(40 + x / 12 + static_cast<int>(random() % 5));
            if (x % 2 == 0 && y % 2 == 0) {
                bytes[frame.uOffset + y / 2 * 960 + x / 2] = static_cast<uchar>(90 + y / 20);
                bytes[frame.vOffset + y / 2 * 960 + x / 2] = static_cast<uchar>(150 - y / 20);
            }
        }
    }
    for (const int degrees : {0, 90}) {
        frame.rotationDegrees = degrees;
        const QSize room = frame.turned(QSize(330, 200));
        const QImage small = CpuVideoFrameRenderer::renderReduced(frame, room);
        const QImage whole = CpuVideoFrameRenderer::renderVideoFrame(frame).scaled(small.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const QSize fits = frame.turned(QSize(1920, 1080)).scaled(room, Qt::KeepAspectRatio);
        int worst = 0;
        for (int y = 1; y < small.height() - 1; ++y) {
            for (int x = 1; x < small.width() - 1; ++x) {
                const QColor a = small.pixelColor(x, y);
                const QColor b = whole.pixelColor(x, y);
                worst = std::max({worst, std::abs(a.red() - b.red()), std::abs(a.green() - b.green()), std::abs(a.blue() - b.blue())});
            }
        }
        check(worst <= 6 && small.width() >= fits.width() && small.width() < 2 * fits.width() + 2,
              text("Reduced, turned %1: %2 levels off, %3 wide").arg(degrees).arg(worst).arg(small.width()));
    }
}

// Nine HD recordings played in the panel: how many pictures arrive, how long
// the interface is held up, and that what is shown is of the right time.
void nineHd(const QString& root) {
    MulticamGroup group;
    group.name = text("HD");
    const QString clip = root + "/hd.mp4";
    require(fxtest::writeCodedClip(clip, ExportCodec::H264, QSize(1920, 1080)), text("HD clip"));
    for (int index = 0; index < 9; ++index) {
        const QString path = root + text("/hd%1.mp4").arg(index);
        require(QFile::copy(clip, path), text("Copy"));
        group.angles.push_back({path, 0});
    }
    MulticamGroups groups;
    const int id = groups.add(group);
    MulticamPanel::Host host;
    host.media = [](const QString& path) { return MulticamPanel::Host::Media{path, 4000000}; };
    int made = 0;
    host.colour = [&made](const QImage& picture) {
        ++made;
        return picture;
    };
    MulticamPanel panel(host);
    panel.resize(1000, 640);
    QWidget& widget = panel; // its show() is that of the angles
    widget.show();
    panel.setGroups(groups);
    QElapsedTimer clock;
    clock.start();
    panel.show(id, 0, 0, true);
    require(QTest::qWaitFor([&panel] { return panel.picturesShown() == 9; }, 15000), text("Nine pictures"));
    const double first = msSince(clock);
    made = 0;
    double longest = 0.0;
    QElapsedTimer whole;
    whole.start();
    for (int frame = 1; frame < fxtest::CodedClipFrames; ++frame) {
        clock.restart();
        panel.show(id, 0, fxtest::codedTimeUs(frame), true);
        QApplication::processEvents();
        longest = std::max(longest, msSince(clock));
        while (whole.elapsed() < frame * 1000 / 24) {
            clock.restart();
            QApplication::processEvents();
            longest = std::max(longest, msSince(clock));
            QThread::msleep(1);
        }
    }
    const double share = 100.0 * made / (9.0 * (fxtest::CodedClipFrames - 1));
    clock.restart();
    widget.hide();
    std::printf("nine 1920x1080 angles: first pictures %.0f ms, %.0f %% of the pictures at 24 fps, interface held up at most %.1f ms, closed in %.1f ms\n", first, share,
                longest, msSince(clock));
    check(share > 60.0 && longest < 40.0, text("The panel does not keep up."));
}

} // namespace

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    AppTheme::apply(application);
    QTemporaryDir temporary;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    const QString root = QDir::cleanPath(QFileInfo(temporary.path()).canonicalFilePath());
    timecode();
    markers();
    groups();
    switching();
    sound(root);
    reduced();
    nineHd(root);
    inWindow(root);
    return fxtest::finish("multicam_tests");
}
