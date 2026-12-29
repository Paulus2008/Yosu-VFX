// The processing inside the mix: what the editor hears against what an export
// writes, tracks that go straight to speakers, the room, the bed of an ADM
// file, the project file and the loudness of finished files.

#include "Suites.h"

#include "Support/TestCheck.h"

#include "backend/Audio/Decode/AudioSourceReader.h"
#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/Audio/Record/WaveFileWriter.h"
#include "backend/Export/Audio/AudioExportJob.h"
#include "backend/Export/Audio/LoudnessNormalizer.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QThread>

#include <cmath>
#include <functional>
#include <random>
#include <vector>

using fxtest::check;
using fxtest::require;

namespace {

constexpr int Rate = 48000;
constexpr double Pi = 3.14159265358979323846;
const FrameRate Fps{24, 1};

// Writes a source of `channels` channels.
QString writeSource(const QTemporaryDir& directory, const char* name, int channels, double seconds,
                    const std::function<double(double, int)>& signal) {
    const auto frames = static_cast<int>(seconds * Rate);
    std::vector<float> samples(static_cast<std::size_t>(frames * channels));
    for (int frame = 0; frame < frames; ++frame) {
        for (int channel = 0; channel < channels; ++channel) {
            samples[static_cast<std::size_t>(frame * channels + channel)] =
                static_cast<float>(signal(static_cast<double>(frame) / Rate, channel));
        }
    }
    const QString path = directory.filePath(QString::fromLatin1(name));
    WaveFileWriter writer;
    QString error;
    require(writer.open(path, channels, Rate, &error) && writer.write(samples.data(), frames, &error) &&
                writer.close(&error), error);
    return path;
}

AudioMixerClip clipOf(int id, int track, const QString& path, qint64 start, qint64 frames) {
    AudioMixerClip clip;
    clip.id = id;
    clip.trackId = track;
    clip.sourcePath = path;
    clip.startFrame = start;
    clip.durationFrames = frames;
    return clip;
}

AudioMixPlan planOf(const std::vector<AudioMixerClip>& clips, const AudioMix& mix) {
    std::vector<AudioMixdownClip> mixdown;
    for (const AudioMixerClip& clip : clips) {
        mixdown.push_back(AudioMixdownClip::fromFrames(clip.sourcePath, clip.startFrame, clip.durationFrames,
                                                       clip.sourceStartFrame, Fps, Rate));
        mixdown.back().trackId = clip.trackId;
    }
    return AudioMixPlan::build(std::move(mixdown), mix, Fps, Rate);
}

// The export, interleaved.
std::vector<float> exported(const AudioMixPlan& plan, qint64 frames, OfflineMix::Form form = OfflineMix::Form::Mix) {
    OfflineMix mix(plan, plan.layout, form);
    QString error;
    require(mix.checkSources(&error), error);
    const auto channels = static_cast<std::size_t>(mix.outputChannels());
    std::vector<float> samples(static_cast<std::size_t>(frames) * channels);
    for (qint64 at = 0; at < frames; at += OfflineMix::BlockFrames) {
        const auto count = static_cast<int>(std::min<qint64>(OfflineMix::BlockFrames, frames - at));
        require(mix.render(at, count, samples.data() + static_cast<std::size_t>(at) * channels), mix.error());
    }
    return samples;
}

AudioMix plainMix(SpeakerLayout layout) {
    AudioMix mix;
    mix.setLayout(layout);
    mix.setLfeFilter(LfeFilter::Off);
    mix.setLimiterCeiling(std::nullopt);
    return mix;
}

StripSettings fullStrip() {
    StripSettings strip;
    strip.gate = {true, -45.0F, 1.0F, 40.0F, 100.0F, -40.0F};
    strip.eq.bands[0] = {true, 60.0F, 0.0F, 0.7F, EqBand::Shape::Bell, 24};
    strip.eq.bands[2] = {true, 700.0F, 6.0F, 1.5F, EqBand::Shape::Bell};
    strip.eq.bands[5] = {true, 9000.0F, 0.0F, 0.7F, EqBand::Shape::Bell, 48};
    strip.compressor.on = true;
    strip.sub.on = true;
    strip.sub.lfeDb = -6.0F;
    return strip;
}

// Clicks in noise that comes and goes: every processor has work.
double busySignal(double t, int channel) {
    const double envelope = std::fmod(t, 0.5) < 0.3 ? std::exp(-6.0 * std::fmod(t, 0.5)) : 0.001;
    return envelope * (0.5 * std::sin(2.0 * Pi * 80.0 * t) + 0.3 * std::sin(2.0 * Pi * (700.0 + 200.0 * channel) * t));
}

void testPlaybackIsExport(const QTemporaryDir& directory) {
    std::printf("== playback against export\n");
    const QString voice = writeSource(directory, "voice.wav", 1, 4.0, busySignal);
    const QString music = writeSource(directory, "music.wav", 2, 4.0, busySignal);
    const std::vector<AudioMixerClip> clips{clipOf(1, 0, voice, 0, 48), clipOf(2, 1, music, 6, 60), clipOf(3, 2, music, 0, 72)};
    AudioMix mix;
    mix.setLayout(SpeakerLayout::Surround712);
    AudioTrackMix direct;
    direct.mode = AudioTrackMode::Direct;
    direct.strip = fullStrip();
    direct.speakers.set(2, 0.0F);
    direct.speakers.set(3, -3.0F);
    direct.roomSendDb = -6.0F;
    AudioTrackMix object;
    object.mode = AudioTrackMode::Surround;
    object.strip = fullStrip();
    object.spatial.moveKey(0, 0);
    object.moveInRoom(0, SpatialPosition{-1.0F, 0.5F, 0.0F, 0.2F}, true);
    object.moveInRoom(40, SpatialPosition{1.0F, -0.5F, 0.5F, 0.2F}, true);
    object.roomSendDb = -3.0F;
    object.roomByDistance = true;
    mix.setTrack(0, direct);
    mix.setTrack(1, object);
    mix.setRoom(RoomSettings::of(RoomKind::ScoringStage));
    EqSettings master;
    master.bands[4] = {true, 6000.0F, 3.0F, 0.7F, EqBand::Shape::HighShelf};
    mix.setEq(master);

    const qint64 frames = 3LL * Rate;
    const std::vector<float> file = exported(planOf(clips, mix), frames);

    AudioMixer mixer;
    mixer.setOutputEnabled(false);
    mixer.setMasterVolume(1.0F); // of the listener
    mixer.setSampleRateForTesting(Rate);
    mixer.setFrameRate(Fps);
    mixer.setMix(mix);
    mixer.setClips(clips);
    QElapsedTimer timer; // the room is calculated beside
    timer.start();
    std::vector<float> stereo(480 * 2);
    // The mixer gives the downmix here. The first run lets the room arrive.
    require(mixer.outputLayout() == SpeakerLayout::Stereo, QStringLiteral("a stereo output"));
    for (int run = 0; run < 2; ++run) {
        while (run == 0 && timer.elapsed() < 1500) {
            mixer.takeLevels();
            QCoreApplication::processEvents();
            QThread::msleep(5);
        }
        require(mixer.cue(0, 5000), QStringLiteral("streams"));
        mixer.takeLevels();
        double worst = 0.0;
        long long allocated = 0;
        const SpeakerLayoutInfo& info = speakerLayoutInfo(SpeakerLayout::Surround712);
        for (qint64 at = 0; at < frames; at += 480) {
            if (at > 0 && at % 24000 == 0) {
                QThread::msleep(120); // the decoder keeps up with real time, not with this loop
            }
            const long long before = protests::allocations;
            mixer.render(at, stereo.data(), 480);
            allocated += protests::allocations - before;
            for (std::size_t frame = 0; frame < 480; ++frame) {
                const float* bus = file.data() + (static_cast<std::size_t>(at) + frame) * 10;
                std::array<double, 2> fold{};
                for (std::size_t channel = 0; channel < 10; ++channel) {
                    fold[0] += static_cast<double>(bus[channel] * info.speakers[channel].downmix[0]);
                    fold[1] += static_cast<double>(bus[channel] * info.speakers[channel].downmix[1]);
                }
                for (std::size_t side = 0; side < 2; ++side) {
                    const double heard = static_cast<double>(stereo[frame * 2 + side]);
                    worst = std::max(worst, std::abs(heard - std::clamp(fold[side], -1.0, 1.0)));
                }
            }
            if (at == Rate) {
                const AudioMixer::Levels levels = mixer.takeLevels();
                check(levels.reductions.count(0) == 1 && levels.reductions.at(0).compressor < 0.99F,
                      QStringLiteral("the reduction of the compressor is reported"));
            }
        }
        if (run == 1) {
            std::printf("   largest difference %.2e, %lld allocations\n", worst, allocated);
            check(allocated == 0 && mixer.sourceUnderrunFrames() == 0,
                  QStringLiteral("allocations %1, missing frames %2").arg(allocated).arg(mixer.sourceUnderrunFrames()));
            check(worst < 2e-6, QStringLiteral("playback and export differ by %1").arg(worst));
        }
    }
}

void testDirect(const QTemporaryDir& directory) {
    std::printf("== tracks on speakers of their own\n");
    const QString mono = writeSource(directory, "mono.wav", 1, 1.0, [](double t, int) { return 0.25 * std::sin(2.0 * Pi * 440.0 * t); });
    const QString stereo = writeSource(directory, "stereo.wav", 2, 1.0, [](double t, int channel) {
        return 0.25 * std::sin(2.0 * Pi * (channel == 0 ? 440.0 : 660.0) * t);
    });
    const qint64 frames = Rate / 2;
    for (const SpeakerLayout layout : speakerLayouts()) {
        const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
        for (int target = 0; target < info.channels; ++target) {
            AudioMix mix = plainMix(layout);
            AudioTrackMix track;
            track.mode = AudioTrackMode::Direct;
            track.pan = 0.8F; // of the other mode: must not matter
            track.speakers.set(info.speakers[static_cast<std::size_t>(target)].maskBit, -6.0F);
            mix.setTrack(0, track);
            const std::vector<float> samples = exported(planOf({clipOf(1, 0, mono, 0, 24)}, mix), frames);
            double wrong = 0.0;
            for (qint64 frame = 0; frame < frames; ++frame) {
                const double source = 0.25 * std::sin(2.0 * Pi * 440.0 * static_cast<double>(frame) / Rate);
                for (int channel = 0; channel < info.channels; ++channel) {
                    const double wanted = channel == target ? source * std::pow(10.0, -0.3) : 0.0;
                    wrong = std::max(wrong, std::abs(static_cast<double>(samples[static_cast<std::size_t>(frame * info.channels + channel)]) - wanted));
                }
            }
            check(wrong < 3e-7, QStringLiteral("%1 on %2 alone, off by %3")
                                    .arg(QString::fromLatin1(info.label), QString::fromLatin1(info.speakers[static_cast<std::size_t>(target)].label))
                                    .arg(wrong));
        }
    }
    // None chosen, or one the layout does not have: see AudioMixPlan.
    AudioMix silent = plainMix(SpeakerLayout::Surround51);
    AudioTrackMix nowhere;
    nowhere.mode = AudioTrackMode::Direct;
    silent.setTrack(0, nowhere);
    const std::vector<float> nothing = exported(planOf({clipOf(1, 0, mono, 0, 24)}, silent), frames);
    check(std::all_of(nothing.begin(), nothing.end(), [](float value) { return value == 0.0F; }),
          QStringLiteral("no speaker, no sound"));

    // The bed of an ADM file is what is heard, bit by bit: direct and stereo
    // tracks are in it, only surround tracks are objects.
    AudioMix mix = plainMix(SpeakerLayout::Surround712);
    AudioTrackMix dialogue;
    dialogue.mode = AudioTrackMode::Direct;
    dialogue.strip = fullStrip();
    dialogue.speakers.set(2, 0.0F);
    AudioTrackMix drop;
    drop.mode = AudioTrackMode::Direct;
    drop.speakers.set(3, 3.0F);
    drop.speakers.set(0, -9.0F);
    drop.speakers.set(1, -9.0F);
    mix.setTrack(0, dialogue);
    mix.setTrack(1, drop);
    std::vector<AudioMixerClip> clips{clipOf(1, 0, mono, 0, 24), clipOf(2, 1, stereo, 3, 20)};
    const std::vector<float> heard = exported(planOf(clips, mix), frames);
    const std::vector<float> bed = exported(planOf(clips, mix), frames, OfflineMix::Form::Objects);
    check(heard == bed, QStringLiteral("the bed of the ADM file is the mix, bit by bit"));
    AudioTrackMix object;
    object.mode = AudioTrackMode::Surround;
    mix.setTrack(2, object);
    clips.push_back(clipOf(3, 2, mono, 0, 24));
    const std::vector<float> both = exported(planOf(clips, mix), frames, OfflineMix::Form::Objects);
    bool same = both.size() == static_cast<std::size_t>(frames) * 11;
    for (std::size_t frame = 0; same && frame < static_cast<std::size_t>(frames); ++frame) {
        for (std::size_t channel = 0; channel < 10; ++channel) {
            same = same && both[frame * 11 + channel] == heard[frame * 10 + channel];
        }
    }
    check(same, QStringLiteral("an object beside it changes nothing in the bed"));
}

void testRoom(const QTemporaryDir& directory) {
    std::printf("== room send\n");
    const QString click = writeSource(directory, "click.wav", 1, 1.0, [](double t, int) { return t == 0.0 ? 0.9 : 0.0; });
    const auto tail = [&](float x, float y, bool byDistance, float sendDb) {
        AudioMix mix = plainMix(SpeakerLayout::Surround51);
        AudioTrackMix track;
        track.mode = AudioTrackMode::Surround;
        track.moveInRoom(0, SpatialPosition{x, y, 0.0F, 0.0F}, false);
        track.roomSendDb = sendDb;
        track.roomByDistance = byDistance;
        mix.setTrack(0, track);
        mix.setRoom(RoomSettings::of(RoomKind::SmallRoom));
        const std::vector<float> samples = exported(planOf({clipOf(1, 0, click, 0, 24)}, mix), Rate);
        double energy = 0.0;
        for (std::size_t index = 6 * 256; index < samples.size(); ++index) { // the click itself is over
            energy += static_cast<double>(samples[index]) * static_cast<double>(samples[index]);
        }
        return 10.0 * std::log10(energy + 1e-30);
    };
    const double full = tail(0.0F, 1.0F, false, 0.0F);
    const double less = tail(0.0F, 1.0F, false, -12.0F);
    const double near = tail(0.0F, 0.1F, true, 0.0F);
    const double far = tail(0.0F, 1.0F, true, 0.0F);
    std::printf("   tail %.1f dB, send -12 dB: %.1f dB, near %.1f dB, far %.1f dB\n", full, less, near, far);
    check(full > -40.0 && std::abs(full - less - 12.0) < 0.05, QStringLiteral("the send sets the level of the room"));
    check(far > near + 6.0, QStringLiteral("what is far away has more room"));
    check(tail(0.0F, 1.0F, false, AudioTrackMix::RoomSendOff) < -200.0, QStringLiteral("no send, no room"));
}

void testProjectFile() {
    std::printf("== project file\n");
    AudioMix mix;
    mix.setLayout(SpeakerLayout::Surround91);
    AudioTrackMix track;
    track.mode = AudioTrackMode::Direct;
    track.strip = fullStrip();
    track.speakers.set(2, -1.5F);
    track.speakers.set(3, 6.0F);
    track.roomSendDb = -9.0F;
    track.roomByDistance = true;
    mix.setTrack(3, track);
    RoomSettings room = RoomSettings::of(RoomKind::OpenCanyon);
    room.preDelayMs = 35.0F;
    mix.setRoom(room);
    mix.setEq(fullStrip().eq);
    check(AudioMix::fromJson(mix.toJson()) == mix, QStringLiteral("all settings come back"));
    check(AudioMix().toJson() == AudioMix::fromJson(AudioMix().toJson()).toJson(), QStringLiteral("and the defaults"));

    // Damaged values stay within their limits.
    QJsonObject object = mix.toJson();
    const auto spoil = [](const QJsonValue& value, const auto& self) -> QJsonValue {
        if (value.isObject()) {
            QJsonObject result = value.toObject();
            for (const QString& key : result.keys()) {
                result[key] = self(result[key], self);
            }
            return result;
        }
        if (value.isArray()) {
            QJsonArray result;
            for (const QJsonValue& entry : value.toArray()) {
                result.append(self(entry, self));
            }
            return result;
        }
        return value.isDouble() ? QJsonValue(1e30) : value;
    };
    const AudioMix spoiled = AudioMix::fromJson(spoil(object, spoil).toObject());
    for (const auto& [id, strip] : spoiled.tracks()) {
        check(strip.strip.clamped() == strip.strip && strip.roomSendDb <= 12.0F, QStringLiteral("values out of range, track %1").arg(id));
    }
    check(spoiled.room() == spoiled.room().clamped() && spoiled.eq() == spoiled.eq().clamped(),
          QStringLiteral("values out of range, master"));
}

void testNormalisation(const QTemporaryDir& directory) {
    std::printf("== target loudness\n");
    std::mt19937 random(7);
    std::normal_distribution<double> noise(0.0, 0.05);
    const QString quiet = writeSource(directory, "quiet.wav", 2, 6.0, [&](double t, int) {
        return noise(random) * (0.3 + 0.7 * std::abs(std::sin(t)));
    });
    // Loud peaks over little sound: the limiter must work for -14 LUFS.
    const QString peaks = writeSource(directory, "peaks.wav", 2, 6.0, [&](double t, int) {
        return std::fmod(t, 0.25) < 0.004 ? 0.9 * std::sin(2.0 * Pi * 1000.0 * t) : noise(random) * 0.4;
    });
    const QString silence = writeSource(directory, "silence.wav", 1, 2.0, [](double, int) { return 0.0; });
    const auto run = [&](const QString& source, float target, AudioExportCodec codec, SpeakerLayout layout, bool stems) {
        AudioMix mix;
        mix.setLayout(layout);
        AudioExportRequest request;
        request.plan = planOf({clipOf(1, 0, source, 0, 144)}, mix);
        request.totalSamples = 6LL * Rate;
        request.format.codec = codec;
        request.format.layout = layout;
        request.path = directory.filePath(QStringLiteral("normalised.") + audioExportCodecSpec(codec).suffix);
        request.targetLufs = target;
        request.stems = stems;
        AudioExportJob job(std::move(request));
        double last = 0.0;
        while (!job.isFinished()) {
            const double now = job.progress();
            check(now >= last && now <= 1.0, QStringLiteral("progress only grows"));
            last = now;
            QThread::msleep(1);
        }
        return job.result();
    };
    for (const LoudnessTarget& target : loudnessTargets()) {
        for (const QString& source : {quiet, peaks}) {
            const AudioExportJob::Result result = run(source, target.lufs, AudioExportCodec::Wav, SpeakerLayout::Stereo, false);
            std::printf("   %s -> %.2f LUFS, %.2f dBTP\n", target.label, static_cast<double>(result.loudness.integrated),
                        static_cast<double>(result.loudness.truePeak));
            check(result.succeeded() && std::abs(result.loudness.integrated - target.lufs) < 0.1F && result.loudness.truePeak <= -0.95F,
                  QStringLiteral("%1 reached: %2 %3").arg(QString::fromLatin1(target.label)).arg(result.loudness.integrated).arg(result.error));
        }
    }
    const auto surround = run(peaks, -24.0F, AudioExportCodec::Wav, SpeakerLayout::Surround51, true);
    check(surround.succeeded() && surround.files.size() == 2 && std::abs(surround.loudness.integrated + 24.0F) < 0.1F,
          QStringLiteral("5.1 with stems"));
    const auto adm = run(quiet, -24.0F, AudioExportCodec::Adm, SpeakerLayout::Surround712, false);
    check(adm.succeeded() && std::abs(adm.loudness.integrated + 24.0F) < 0.1F, QStringLiteral("ADM"));
    const auto none = run(silence, -14.0F, AudioExportCodec::Wav, SpeakerLayout::Stereo, false);
    check(none.succeeded() && none.peak == 0.0F, QStringLiteral("silence stays silent"));
    const auto missing = run(directory.filePath(QStringLiteral("gone.wav")), -14.0F, AudioExportCodec::Wav, SpeakerLayout::Stereo, false);
    check(!missing.succeeded() && !missing.cancelled && !missing.error.isEmpty(), QStringLiteral("a missing source is an error"));

    AudioExportRequest request;
    request.plan = planOf({clipOf(1, 0, quiet, 0, 144)}, AudioMix());
    request.totalSamples = 3600LL * Rate;
    request.path = directory.filePath(QStringLiteral("cancelled.wav"));
    request.targetLufs = -14.0F;
    AudioExportJob job(std::move(request));
    QThread::msleep(20);
    job.cancel();
    while (!job.isFinished()) {
        QThread::msleep(1);
    }
    check(job.result().cancelled && job.result().error.isEmpty() && !QFile::exists(directory.filePath(QStringLiteral("cancelled.wav"))),
          QStringLiteral("cancelled while measuring"));
}

} // namespace

void protests::testMix() {
    const QTemporaryDir directory;
    require(directory.isValid(), QStringLiteral("temporary directory"));
    testPlaybackIsExport(directory);
    testDirect(directory);
    testRoom(directory);
    testProjectFile();
    testNormalisation(directory);
}
