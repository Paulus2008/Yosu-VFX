// Jobs 15 and 16: the grade and the mix of a finished film, measured in the files.

#include "Footage.h"

#include "../Audio/Pro/MemoryInput.h"
#include "App/Export/TimelineAudioMix.h"
#include "Support/MediaFixtures.h"
#include "backend/Audio/Record/AudioRecorder.h"
#include "backend/Audio/Record/WaveFileWriter.h"
#include "backend/Color/ColorManagement.h"
#include "backend/Color/Signal/VideoScopes.h"
#include "backend/Effects/Grading/ShotMatch.h"
#include "backend/Export/Audio/AudioExportJob.h"

#include <QFile>
#include <QTest>
#include <QXmlStreamReader>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace production {

namespace {

using namespace TemplateParts;
using CameraGeometry::V3;

constexpr double Pi = 3.14159265358979323846;
constexpr int Rate = 48000;

// In the working space, as the Color page picks and matches.
QImage working(const QImage& picture) { return ColorManagement::instance().toWorking(picture, {}); }

// How loud a tone is on one of the channels.
double toneAt(const std::vector<float>& samples, int channels, int channel, double from, double seconds, double hz) {
    double re = 0.0;
    double im = 0.0;
    const auto first = static_cast<std::size_t>(from * Rate);
    const auto count = static_cast<std::size_t>(seconds * Rate);
    require((first + count) * static_cast<std::size_t>(channels) <= samples.size(), "16: the sound is long enough");
    for (std::size_t i = 0; i < count; ++i) {
        const double value = static_cast<double>(samples[(first + i) * static_cast<std::size_t>(channels) + static_cast<std::size_t>(channel)]);
        re += value * std::cos(2.0 * Pi * hz * static_cast<double>(i) / Rate);
        im += value * std::sin(2.0 * Pi * hz * static_cast<double>(i) / Rate);
    }
    return 2.0 * std::hypot(re, im) / static_cast<double>(count);
}
double decibels(double ratio) { return 20.0 * std::log10(std::max(ratio, 1e-9)); }

int channelOf(const char* label) {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(SpeakerLayout::Surround712);
    for (int channel = 0; channel < info.channels; ++channel) {
        if (QLatin1String(info.speakers[static_cast<std::size_t>(channel)].label) == QLatin1String(label)) {
            return channel;
        }
    }
    require(false, QStringLiteral("no speaker %1").arg(QLatin1String(label)));
    return -1;
}
SpatialPosition speakerAt(const char* label) {
    const Speaker& speaker = speakerLayoutInfo(SpeakerLayout::Surround712).speakers[static_cast<std::size_t>(channelOf(label))];
    const double azimuth = speaker.azimuth * Pi / 180.0;
    const double elevation = speaker.elevation * Pi / 180.0;
    return {static_cast<float>(std::sin(azimuth) * std::cos(elevation)), static_cast<float>(std::cos(azimuth) * std::cos(elevation)), static_cast<float>(std::sin(elevation)), 0.0F};
}

} // namespace

// A window that goes with a lamp, a key on one colour, a second shot matched to the first,
// and the file as HDR: with and without the legalizer.
void hdrGrade() {
    Film film("15 HDR grade");
    constexpr int Length = 24;
    const QSize size = film.size();
    const auto signAt = [](int frame) { return QPointF(250.0 + 14.0 * frame, 200.0 + 2.0 * frame); };
    const QPointF red(300, 430);
    const QPointF blue(660, 430);
    const auto shot = [&](int frame, const V3& cast, double exposure) {
        const QPointF sign = signAt(frame);
        return sampledLight(size, 2, [&, sign](double x, double y) {
            V3 colour = textured({0.01 * x, 0.01 * y, 0.0}, {0.32, 0.3, 0.28}, 1.2, 50);
            const double dx = x - sign.x();
            const double dy = y - sign.y();
            if (std::abs(dx) < 110.0 && std::abs(dy) < 90.0) {
                colour = textured({0.01 * dx, 0.01 * dy, 4.0}, {0.5, 0.5, 0.5}, 0.25, 51);
                if (std::hypot(dx, dy) < 26.0) {
                    colour = {0.8, 0.76, 0.7}; // the lamp
                }
            } else if (std::hypot(x - red.x(), y - red.y()) < 60.0) {
                colour = {0.45, 0.04, 0.03};
            } else if (std::hypot(x - blue.x(), y - blue.y()) < 60.0) {
                colour = {0.03, 0.08, 0.42};
            }
            return V3{colour.x * cast.x, colour.y * cast.y, colour.z * cast.z} * exposure;
        });
    };
    const V3 other{1.25, 1.0, 0.7};
    const QString first = film.shoot("first.mov", Length, [&](int frame) { return shot(frame, {1.0, 1.0, 1.0}, 1.0); });
    const QString second = film.shoot("second.mov", Length, [&](int frame) { return shot(frame, other, 0.45); });

    GraphWriter w = film.writer();
    const auto share = [&](double x, double y) { return std::pair(static_cast<float>(x / size.width()), static_cast<float>(y / size.height())); };
    const auto [left, top] = share(signAt(0).x() - 105.0, signAt(0).y() - 85.0);
    const auto [right, bottom] = share(signAt(0).x() + 105.0, signAt(0).y() + 85.0);
    planarTracker(w, {left, top, right, top, right, bottom, left, bottom});
    EffectStack graph = w.take(Picture); // the tracker is wired to nothing: the grade asks for it
    trackPlane(film, &graph, first, Length);

    constexpr float Stops = 5.0F;
    ColorGrade grade;
    GradeStage lamp;
    lamp.correction.exposureStops = Stops;
    lamp.window = GradeWindow::of(GradeWindow::Kind::Circle);
    lamp.window.tracker = nodeOf(graph, "transform.planartracker");
    const EffectDefinition* circle = EffectCatalog::instance().find(lamp.window.node()->effectId);
    const auto put = [&](const char* id, float value) {
        for (std::size_t i = 0; i < circle->parameters().size(); ++i) {
            if (circle->parameters()[i].id == QLatin1String(id)) {
                lamp.window.edit({{static_cast<int>(i), value}}, 0);
                return;
            }
        }
        require(false, QStringLiteral("15: the window has no %1").arg(QLatin1String(id)));
    };
    const auto [x, y] = share(signAt(0).x(), signAt(0).y());
    put("centerX", x);
    put("centerY", y);
    put("width", 70.0F / static_cast<float>(size.width()));
    put("height", 70.0F / static_cast<float>(size.height()));
    put("feather", 4.0F);
    GradeStage dress; // the red one, and nothing else, becomes green
    dress.qualifier.enabled = true;
    const QImage seen = working(shot(0, {1.0, 1.0, 1.0}, 1.0));
    const auto* picked = reinterpret_cast<const float*>(seen.constScanLine(static_cast<int>(red.y()))) + 4 * static_cast<int>(red.x());
    dress.qualifier.pick({{picked[0], picked[1], picked[2]}}, true, false);
    dress.correction.slope = {0.12F, 6.0F, 1.0F};
    grade.stages = {lamp, dress};

    const std::optional<GradeStage> match = ShotMatch::match(working(shot(0, other, 0.45)), working(shot(0, {1.0, 1.0, 1.0}, 1.0)), true);
    require(match.has_value(), "15: the shots match");
    ColorGrade matched;
    matched.stages = {*match};

    film.add(first, 0, Length, graph).grade = std::make_shared<const ColorGrade>(grade);
    film.add(second, Length, Length).grade = std::make_shared<const ColorGrade>(matched);
    film.finish({}, true);

    double apartNow = 0.0;
    for (const int frame : {0, 11, Length - 1}) {
        const QImage made = film.frame(frame);
        const QImage was = shot(frame, {1.0, 1.0, 1.0}, 1.0);
        const auto around = [](const QPointF& p, int half) { return QRect(static_cast<int>(p.x()) - half, static_cast<int>(p.y()) - half, 2 * half, 2 * half); };
        check(luma(mean(made, around(signAt(frame), 10))) > 254.0, QStringLiteral("15: the window is on the lamp at frame %1").arg(frame));
        for (const QPointF& corner : {QPointF(-80, -60), QPointF(80, 60)}) {
            apartNow = std::max(apartNow, apart(made, was, around(signAt(frame) + corner, 12)));
        }
        const Rgb ball = mean(made, around(red, 20));
        check(ball[1] > ball[0] + 30.0, QStringLiteral("15: the key turns the red one green (%1 %2 %3)").arg(ball[0]).arg(ball[1]).arg(ball[2]));
        apartNow = std::max({apartNow, apart(made, was, around(blue, 40)), apart(made, was, QRect(20, 20, 60, 500))});
    }
    const QImage reference = shot(12, {1.0, 1.0, 1.0}, 1.0);
    const float before = ShotMatch::difference(working(shot(12, other, 0.45)), working(reference), true);
    const float after = ShotMatch::difference(working(film.frame(Length + 12)), working(reference), true);
    std::printf("   outside window and key %.2f of 255; the second shot %.4f off the first, matched %.4f\n", apartNow, static_cast<double>(before), static_cast<double>(after));
    check(apartNow < 1.0, "15: outside of window and key nothing changes");
    check(after < 0.2F * before, "15: the second shot looks like the first");

    // As HDR: the lamp is far over what the delivery allows until the legalizer takes it back.
    const ScopeSetup scale{ScopeScale::Pq, {SignalTransfer::Pq, SignalPrimaries::Rec2020}};
    film.request().color.outputColorSpace = QStringLiteral("Rec.2100-PQ - Display");
    const auto brightest = [&](const VideoScopes& scopes) { // nits
        for (int level = VideoScopes::Levels; level-- > 0;) {
            if (scopes.histogram[VideoScopes::Luma][static_cast<std::size_t>(level)] > 0) {
                return 100.0 * static_cast<double>(VideoSignal::decode(SignalTransfer::Pq, static_cast<float>(level + 1) / VideoScopes::Levels));
            }
        }
        return 0.0;
    };
    film.finish();
    const VideoScopes free = VideoScopes::measure(film.frame(11, true), scale);
    const QImage open = film.frame(11, true);
    film.request().color.limit = SignalLimit::Rec2020Nits1000;
    film.finish();
    const QImage closed = film.frame(11, true);
    const VideoScopes legal = VideoScopes::measure(closed, scale);
    const auto codeAt = [](const QImage& picture, int px, int py) { return static_cast<double>(reinterpret_cast<const float*>(picture.constScanLine(py))[4 * px + 1]); };
    std::printf("   PQ: up to %.0f nits, legalized %.0f; the wall %.4f and %.4f\n", brightest(free), brightest(legal), codeAt(open, 40, 300), codeAt(closed, 40, 300));
    check(open.format() == QImage::Format_RGBA32FPx4, "15: the scopes read float");
    check(brightest(free) > 1500.0, "15: the lamp keeps its light in the HDR file");
    check(brightest(legal) <= 1030.0 && brightest(legal) > 700.0, "15: the legalizer holds 1000 nits");
    check(std::abs(codeAt(open, 40, 300) - codeAt(closed, 40, 300)) < 0.002, "15: what was legal stays as it is");
}

// A voice recorded into the timeline, cleaned; a tone that flies through the room; credits
// that roll; and both masters of it.
void atmosMix() {
    Film film("16 Atmos mix and credits");
    constexpr double Seconds = 5.0;
    const int length = film.at(Seconds);
    // The voice: syllables over the hum of the room.
    constexpr double Voice = 440.0;
    constexpr double Hum = 50.0;
    std::vector<float> spoken(static_cast<std::size_t>(Seconds * Rate));
    for (std::size_t i = 0; i < spoken.size(); ++i) {
        const double t = static_cast<double>(i) / Rate;
        const bool talks = std::fmod(t, 1.0) < 0.6;
        spoken[i] = static_cast<float>((talks ? 0.35 * std::sin(2.0 * Pi * Voice * t) : 0.0) + 0.004 * std::sin(2.0 * Pi * Hum * t));
    }
    protests::MemoryInput* input = nullptr;
    AudioRecorder recorder(std::make_unique<protests::MemoryInput>(Rate, &input));
    QString error;
    const QString take = film.path("voice.wav");
    require(recorder.arm(QStringLiteral("in"), {0}, &error) && recorder.begin(take, &error), error);
    for (std::size_t at = 0; at < spoken.size(); at += 480) {
        input->push(spoken.data() + at, 480);
        if (at % 48000 == 0) {
            QTest::qWait(5); // the disk writes meanwhile
        }
    }
    const AudioRecorder::Take recorded = recorder.end();
    require(recorded.error.isEmpty() && recorded.lostFrames == 0 && recorded.frames >= static_cast<qint64>(spoken.size()) - 1, QStringLiteral("16: the take is whole (%1 frames) %2").arg(recorded.frames).arg(recorded.error));

    constexpr double Tone = 1200.0;
    const QString flight = film.path("flight.wav");
    std::vector<float> tone(static_cast<std::size_t>(Seconds * Rate));
    for (std::size_t i = 0; i < tone.size(); ++i) {
        tone[i] = static_cast<float>(0.2 * std::sin(2.0 * Pi * Tone * static_cast<double>(i) / Rate));
    }
    WaveFileWriter writer;
    require(writer.open(flight, 1, Rate, &error) && writer.write(tone.data(), static_cast<int>(tone.size()), &error) && writer.close(&error), error);

    constexpr int VoiceTrack = 5;
    constexpr int FlightTrack = 6;
    film.sound(take, 0, length, VoiceTrack);
    film.sound(flight, 0, length, FlightTrack);

    AudioMix& mix = film.request().audioMix;
    mix.setLayout(SpeakerLayout::Surround712);
    mix.setRoom(RoomSettings::of(RoomKind::ScoringStage));
    AudioTrackMix voice;
    voice.strip.gate.on = true;
    voice.strip.gate.thresholdDb = -35.0F;
    voice.strip.compressor.on = true;
    voice.strip.compressor.thresholdDb = -18.0F;
    voice.strip.compressor.ratio = 4.0F;
    voice.strip.compressor.autoMakeup = false;
    for (EqBand& band : voice.strip.eq.bands) { // all six
        band.on = true;
    }
    voice.strip.eq.bands[EqSettings::LowCut] = {true, 100.0F, 0.0F, 0.7F, EqBand::Shape::Bell, 24};
    voice.strip.eq.bands[2].gainDb = -3.0F;
    voice.strip.eq.bands[3].gainDb = 4.0F;
    voice.setMode(AudioTrackMode::Direct, SpeakerLayout::Surround712); // the centre
    voice.roomSendDb = -6.0F;
    mix.setTrack(VoiceTrack, voice);
    AudioTrackMix ride;
    ride.mode = AudioTrackMode::Surround;
    constexpr std::array<const char*, 5> Stations{"L", "R", "Rb", "Lss", "Rtf"};
    for (std::size_t i = 0; i < Stations.size(); ++i) {
        ride.spatial.edit(film.at(1.1 * static_cast<double>(i)), speakerAt(Stations[i]), true);
    }
    mix.setTrack(FlightTrack, ride);
    film.request().format.audio.codec = ExportAudioCodec::Pcm24;
    film.request().format.audio.layout = SpeakerLayout::Surround712;

    // The credits: 2 pixels a frame.
    GraphWriter w = film.writer();
    const int credits = w.node("text.credits", {{"size", w.pixels(46.0F)}, {"fadeTop", 0.0F}, {"fadeBottom", 0.0F}, {"logoHeight", 0.0F}, {"speed", w.pixels(96.0F)}, {"start", w.start()}});
    w.wire(w.solid({0.0F, 0.0F, 0.0F}), credits);
    QStringList lines{QStringLiteral("# CAST")};
    for (int i = 0; i < 40; ++i) {
        lines << QStringLiteral("Role %1 | Name of person %1").arg(i + 1);
    }
    w.say(credits, lines.join(QLatin1Char('\n')));
    QImage nothing(film.size(), QImage::Format_ARGB32_Premultiplied); // what the timeline registers for a composition
    nothing.fill(Qt::transparent);
    film.request().stillMedia.insert(QString::fromLatin1(CompositionSourcePath), nothing);
    film.add(QString::fromLatin1(CompositionSourcePath), 0, length, w.take(credits));
    film.finish({}, true);

    const int late = length - 6;
    const QImage now = film.frame(late);
    const QImage next = film.frame(late + 1);
    const QRect all(QPoint(), film.size());
    const double still = apart(now, next, all);
    const double rolled = apart(now.copy(0, 2, now.width(), now.height() - 2), next.copy(0, 0, next.width(), next.height() - 2), QRect(0, 0, now.width(), now.height() - 2));
    check(still > 0.5 && rolled < 0.05, QStringLiteral("16: the credits roll 2 lines a frame (%1 off, unmoved %2)").arg(rolled).arg(still));

    int rate = 0;
    int channels = 0;
    const std::vector<float> sound = fxtest::decodeAudioReference(film.file(), &rate, &channels);
    require(rate == Rate && channels == 10, QStringLiteral("16: the film has 7.1.2 (%1 channels at %2)").arg(channels).arg(rate));
    double weakest = 1e9;
    for (std::size_t i = 0; i < Stations.size(); ++i) {
        const double at = std::clamp(1.1 * static_cast<double>(i) - 0.02, 0.0, Seconds - 0.05);
        const double here = toneAt(sound, channels, channelOf(Stations[i]), at, 0.04, Tone);
        double elsewhere = 0.0;
        for (int channel = 0; channel < channels; ++channel) {
            elsewhere = channel == channelOf(Stations[i]) ? elsewhere : std::max(elsewhere, toneAt(sound, channels, channel, at, 0.04, Tone));
        }
        weakest = std::min(weakest, decibels(here / std::max(elsewhere, 1e-9)));
        check(std::abs(decibels(here / 0.2)) < 1.0, QStringLiteral("16: all of the tone is at %1 (%2 dB)").arg(QLatin1String(Stations[i])).arg(decibels(here / 0.2)));
    }
    // The voice: on the centre, softer by what the compressor takes, silent between.
    const int centre = channelOf("C");
    const double talking = toneAt(sound, channels, centre, 1.3, 0.25, Voice);
    const double humming = toneAt(sound, channels, centre, 1.9, 0.08, Hum);
    const double echo = toneAt(sound, channels, channelOf("Lss"), 1.62, 0.05, Voice);
    const double dry = toneAt(sound, channels, channelOf("Lss"), 1.95, 0.04, Voice);
    std::printf("   the ride: %.1f dB over every other speaker at each key; voice %.1f dB, hum in the pause %.1f dB, the room %.1f dB after a word, %.1f dB later\n", weakest, decibels(talking / 0.35), decibels(humming), decibels(echo),
                decibels(dry));
    check(weakest > 18.0, "16: the level travels from speaker to speaker");
    check(decibels(talking / 0.35) < -3.0 && decibels(talking / 0.35) > -14.0, "16: the compressor holds the voice");
    check(decibels(humming) < -80.0, "16: gate and low cut take the hum");
    check(decibels(echo) > -70.0 && echo > 1.5 * dry, "16: the room answers and dies away");

    // The other master from the same timeline.
    AudioExportRequest master;
    master.plan = timelineAudioMix(film.timeline(), mix, film.rate(), Rate);
    master.totalSamples = film.rate().timeOfFrame(length).roundScaled(Rate);
    master.format.codec = AudioExportCodec::Adm;
    master.format.bitDepth = 24;
    master.format.sampleRate = Rate;
    master.format.layout = SpeakerLayout::Surround712;
    master.path = film.path("master.wav");
    master.trackNames = {{VoiceTrack, QStringLiteral("Voice")}, {FlightTrack, QStringLiteral("Flight")}};
    AudioExportJob job(std::move(master));
    require(QTest::qWaitFor([&] { return job.isFinished(); }, 30000), "16: the ADM export ends");
    const std::vector<float> objects = fxtest::decodeAudioReference(film.path("master.wav"), &rate, &channels);
    require(rate == Rate && channels == 11, QStringLiteral("16: a bed of ten and one object (%1 channels)").arg(channels));
    check(objects.size() / 11 == static_cast<std::size_t>(film.rate().timeOfFrame(length).roundScaled(Rate)), "16: both masters are as long as the film");
    // Between two speakers it comes nearer, and louder by 1 / r.
    double nearer = 0.0;
    constexpr int Moments = 100;
    for (int i = 0; i < Moments; ++i) {
        const double frame = (2.0 + 0.1 * (i + 0.5) / Moments) * film.rate().framesPerSecond();
        const SpatialPosition place = ride.spatial.at(frame);
        nearer += 1.0 / std::hypot(static_cast<double>(place.x), static_cast<double>(place.y), static_cast<double>(place.z)) / Moments;
    }
    const double alone = toneAt(objects, channels, 10, 2.0, 0.1, Tone) / 0.2;
    std::printf("   the object on its way: %+.2f dB, by its distance %+.2f dB\n", decibels(alone), decibels(nearer));
    check(nearer > 1.05 && std::abs(decibels(alone / nearer)) < 0.1, "16: the flight is an object of its own");
    QFile file(film.path("master.wav"));
    require(file.open(QIODevice::ReadOnly), "the master");
    const QByteArray bytes = file.readAll();
    const qsizetype from = bytes.indexOf("<ebuCoreMain") >= 0 ? bytes.indexOf("<ebuCoreMain") : bytes.indexOf("<audioFormatExtended");
    require(from >= 0 && bytes.contains("Flight"), "16: the file describes its objects");
    QXmlStreamReader xml(bytes.mid(from));
    double leftmost = 1.0;
    double rightmost = -1.0;
    double highest = 0.0;
    int moves = 0;
    bool object = false;
    while (!xml.atEnd() && xml.readNext() != QXmlStreamReader::Invalid) {
        if (xml.isStartElement() && xml.name() == QLatin1String("audioChannelFormat")) {
            object = xml.attributes().value(QLatin1String("typeDefinition")) == QLatin1String("Objects");
        } else if (object && xml.isStartElement() && xml.name() == QLatin1String("position")) {
            const auto axis = xml.attributes().value(QLatin1String("coordinate")).toString();
            const double value = xml.readElementText().toDouble();
            if (axis == QLatin1String("X")) {
                leftmost = std::min(leftmost, value);
                rightmost = std::max(rightmost, value);
                ++moves;
            } else if (axis == QLatin1String("Z")) {
                highest = std::max(highest, value);
            }
        }
    }
    std::printf("   ADM: %d places of the object, x %.2f .. %.2f, up to z %.2f\n", moves, leftmost, rightmost, highest);
    check(moves > 20 && leftmost < -0.5 && rightmost > 0.5 && highest > 0.5, "16: the ride is in the ADM master");
}

} // namespace production
