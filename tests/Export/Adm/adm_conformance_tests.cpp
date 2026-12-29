// Our Atmos master files read by somebody else: libbw64 and libadm, the open
// reference implementations of the EBU (Apache 2.0, used by this test only).
// Ten seconds with a 7.1.2 bed (every speaker, the LFE too, is heard alone for
// one second), a mono object that circles and a stereo object that flies
// overhead. FX_ADM_SEQUENCE=<file.wav> keeps the file, for a round trip through
// the Dolby Atmos Renderer or DaVinci Resolve; FX_ADM_RETURNED=<file.wav> puts
// what they exported again to the same tests.

#include "Support/TestCheck.h"

#include "backend/Export/Audio/AudioExportJob.h"
#include "backend/Export/Encode/PcmFileWriter.h"

#include <adm/adm.hpp>
#include <adm/parse.hpp>
#include <bw64/bw64.hpp>

#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <vector>

using namespace fxtest;

namespace {

constexpr int Rate = 48000;
constexpr int Seconds = 10;
constexpr int Speakers = 10; // of the bed, one second each

void writeWav(const QString& path, SpeakerLayout layout, const std::vector<float>& samples) {
    PcmFileWriter writer;
    QString error;
    require(writer.open(path, {AudioExportCodec::Wav, 24, Rate, layout}, &error) &&
                writer.write(samples.data(), static_cast<qint64>(samples.size()) / speakerCount(layout), &error) &&
                writer.finish(Loudness(), &error), error);
}

// Our writer has no mono: 32-bit float by hand.
void writeMonoWav(const QString& path, const std::vector<float>& samples) {
    const auto bytes = static_cast<quint32>(samples.size() * sizeof(float));
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), path);
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.writeRawData("RIFF", 4);
    stream << quint32(36 + bytes);
    stream.writeRawData("WAVEfmt ", 8);
    stream << quint32(16) << quint16(3) << quint16(1) << quint32(Rate) << quint32(Rate * 4) << quint16(4) << quint16(32);
    stream.writeRawData("data", 4);
    stream << bytes;
    stream.writeRawData(reinterpret_cast<const char*>(samples.data()), static_cast<int>(bytes));
}

float tone(double hertz, double seconds, double level) {
    return static_cast<float>(level * std::sin(2.0 * 3.14159265358979323846 * hertz * seconds));
}

// The keys of the objects, in frames of 24 per second.
SpatialTrack circle() {
    SpatialTrack path;
    for (int key = 0; key <= 40; ++key) {
        const double angle = key * 3.14159265358979323846 / 10.0; // two rounds
        path.edit(key * 6, {static_cast<float>(std::sin(angle)), static_cast<float>(std::cos(angle)), 0.0F, 0.0F},
                  true);
    }
    return path;
}
SpatialTrack overhead() {
    SpatialTrack path;
    path.edit(0, {0.0F, 1.0F, 0.0F, 0.0F}, true);
    path.edit(120, {0.0F, 0.0F, 1.0F, 0.0F}, true);
    path.edit(240, {0.0F, -1.0F, 0.0F, 0.0F}, true);
    return path;
}

void makeSequence(const QDir& directory, const QString& path) {
    constexpr int Frames = Rate * Seconds;
    std::vector<float> bed(static_cast<std::size_t>(Frames) * Speakers);
    std::vector<float> ping(static_cast<std::size_t>(Frames));
    std::vector<float> pair(static_cast<std::size_t>(Frames) * 2);
    for (int frame = 0; frame < Frames; ++frame) {
        const auto at = static_cast<std::size_t>(frame);
        const double seconds = static_cast<double>(frame) / Rate;
        const int speaker = frame / Rate;
        const double fade = std::min({1.0, (seconds - speaker) * 50.0, (speaker + 1 - seconds) * 50.0});
        bed[at * Speakers + static_cast<std::size_t>(speaker)] = tone(speaker == 3 ? 60.0 : 440.0, seconds, 0.2 * fade);
        // Four pings a second, and two steady tones.
        ping[at] = tone(1500.0, seconds, 0.1 * std::exp(-12.0 * std::fmod(seconds, 0.25)));
        pair[at * 2] = tone(660.0, seconds, 0.05);
        pair[at * 2 + 1] = tone(880.0, seconds, 0.05);
    }
    writeWav(directory.filePath(QStringLiteral("bed.wav")), SpeakerLayout::Surround712, bed);
    writeMonoWav(directory.filePath(QStringLiteral("ping.wav")), ping);
    writeWav(directory.filePath(QStringLiteral("pair.wav")), SpeakerLayout::Stereo, pair);

    AudioMix mix;
    mix.setLayout(SpeakerLayout::Surround712);
    AudioTrackMix strip;
    strip.mode = AudioTrackMode::Surround;
    mix.setTrack(1, strip);
    strip.spatial = circle();
    mix.setTrack(2, strip);
    strip.spatial = overhead();
    mix.setTrack(3, strip);
    std::vector<AudioMixdownClip> clips;
    for (const int track : {1, 2, 3}) {
        AudioMixdownClip clip;
        clip.sourcePath = directory.filePath(QLatin1String(track == 1 ? "bed.wav" : track == 2 ? "ping.wav" : "pair.wav"));
        clip.trackId = track;
        clip.endSample = Frames;
        clips.push_back(clip);
    }
    AudioExportRequest request;
    request.plan = AudioMixPlan::build(clips, mix, FrameRate{24, 1}, Rate);
    request.totalSamples = Frames;
    request.format = {AudioExportCodec::Adm, 24, Rate, SpeakerLayout::Surround712};
    request.path = path;
    request.trackNames = {{1, QStringLiteral("Bed")}, {2, QStringLiteral("Circle")}, {3, QStringLiteral("Overhead")}};
    AudioExportJob job(std::move(request));
    while (!job.isFinished()) {
        QThread::msleep(1);
    }
    require(job.result().succeeded(), job.result().error);
}

std::string trimmed(std::string id) {
    id.erase(std::find_if(id.begin(), id.end(), [](char each) { return each == ' ' || each == '\0'; }), id.end());
    return id;
}

double secondsOf(const adm::Time& time) {
    return static_cast<double>(time.asNanoseconds().count()) * 1e-9;
}

// `ours`: not exported again by somebody else, who may leave out bext and round
// the times of the blocks to the five digits they are written with.
void testSequence(const QString& path, bool ours) {
    // The container, as libbw64 reads it.
    const auto file = bw64::readFile(path.toStdString());
    check(file->channels() >= Speakers + 3 && file->sampleRate() == Rate && file->bitDepth() == 24 &&
              file->numberOfFrames() == static_cast<std::uint64_t>(Rate) * Seconds,
          QStringLiteral("libbw64 reads another format."));
    require(file->axmlChunk() && file->chnaChunk(), QStringLiteral("libbw64 finds no axml or chna."));
    check((!ours || file->hasChunk(bw64::utils::fourCC("bext"))) && file->hasChunk(bw64::utils::fourCC("dbmd")),
          QStringLiteral("bext or dbmd is missing."));

    // The document, as libadm reads it: it throws on what the standard forbids.
    std::stringstream xml;
    file->axmlChunk()->write(xml);
    const auto document = adm::parseXml(xml, adm::xml::ParserOptions::recursive_node_search);
    const auto programmes = document->getElements<adm::AudioProgramme>();
    const auto objects = document->getElements<adm::AudioObject>();
    require(programmes.size() == 1, QStringLiteral("Not one programme."));
    std::set<std::string> reached; // objects the programme leads to
    for (const auto& content : (*programmes.begin())->getReferences<adm::AudioContent>()) {
        for (const auto& object : content->getReferences<adm::AudioObject>()) {
            reached.insert(adm::formatId(object->get<adm::AudioObjectId>()));
        }
    }
    check(reached.size() == objects.size(), QStringLiteral("Not every object belongs to the programme."));

    // chna: every channel of the file once, and the same references as axml.
    const auto entries = file->chnaChunk()->audioIds();
    std::map<std::string, int> channelOf;
    for (const bw64::AudioId& entry : entries) {
        const std::string uid = trimmed(entry.uid());
        const auto track = document->lookup(adm::parseAudioTrackUidId(uid));
        require(track != nullptr, QStringLiteral("chna names an unknown track %1.").arg(QString::fromStdString(uid)));
        const auto pack = track->getReference<adm::AudioPackFormat>();
        check(pack && adm::formatId(pack->get<adm::AudioPackFormatId>()) == trimmed(entry.packRef()),
              QStringLiteral("chna and axml name different packs."));
        const std::string reference = trimmed(entry.trackRef());
        const auto format = track->getReference<adm::AudioTrackFormat>();
        const auto channel = track->getReference<adm::AudioChannelFormat>();
        check((format && adm::formatId(format->get<adm::AudioTrackFormatId>()) == reference) ||
                  (channel && reference.rfind(adm::formatId(channel->get<adm::AudioChannelFormatId>()), 0) == 0),
              QStringLiteral("chna and axml name different formats."));
        channelOf[uid] = entry.trackIndex() - 1;
    }
    check(entries.size() == file->channels() && channelOf.size() == entries.size(),
          QStringLiteral("chna does not name every channel once."));

    // Bed and objects with their blocks.
    const SpatialTrack paths[] = {circle(), overhead()};
    const std::map<std::string, std::pair<const SpatialTrack*, ObjectPart>> wanted = {
        {"Overhead L", {&paths[1], ObjectPart::Left}},
        {"Overhead R", {&paths[1], ObjectPart::Right}},
        {"Circle", {&paths[0], ObjectPart::Centre}}};
    std::vector<int> bed;
    std::size_t found = 0;
    for (const auto& object : objects) {
        const std::string name = object->get<adm::AudioObjectName>().get();
        for (const auto& track : object->getReferences<adm::AudioTrackUid>()) {
            const auto pack = track->getReference<adm::AudioPackFormat>();
            const auto trackFormat = track->getReference<adm::AudioTrackFormat>();
            auto channel = track->getReference<adm::AudioChannelFormat>();
            if (!channel && trackFormat) {
                const auto stream = trackFormat->getReference<adm::AudioStreamFormat>();
                channel = stream ? stream->getReference<adm::AudioChannelFormat>() : nullptr;
            }
            require(pack && channel, QStringLiteral("A track leads to no channel."));
            if (channel->get<adm::TypeDescriptor>() == adm::TypeDefinition::DIRECT_SPEAKERS) {
                bed.push_back(channelOf[adm::formatId(track->get<adm::AudioTrackUidId>())]);
                check(channel->getElements<adm::AudioBlockFormatDirectSpeakers>().size() == 1,
                      QStringLiteral("A speaker of the bed has not one block."));
                continue;
            }
            const auto expected = wanted.find(name);
            require(expected != wanted.end(), QStringLiteral("Unknown object %1.").arg(QString::fromStdString(name)));
            ++found;
            double end = 0.0;
            double gap = 0.0;
            double worst = 0.0;
            std::size_t count = 0;
            for (const auto& block : channel->getElements<adm::AudioBlockFormatObjects>()) {
                const double start = secondsOf(block.get<adm::Rtime>().get());
                gap = std::max(gap, std::abs(start - end));
                end = start + secondsOf(block.get<adm::Duration>().get());
                const auto position = block.get<adm::CartesianPosition>();
                const double middle = (std::min(start + 0.0053, end) + end) / 2.0;
                const SpatialPosition at =
                    objectPosition(expected->second.first->at(middle * 24.0), expected->second.second).clamped();
                worst = std::max({worst, static_cast<double>(std::abs(position.get<adm::X>().get() - at.x)),
                                  static_cast<double>(std::abs(position.get<adm::Y>().get() - at.y)),
                                  static_cast<double>(std::abs(position.get<adm::Z>().get() - at.z))});
                ++count;
            }
            std::printf("%-12s %4zu blocks until %.4f s, at most %.3f beside its path\n", name.c_str(), count, end, worst);
            check(gap < (ours ? 1e-6 : 1.5e-5) && std::abs(end - Seconds) < 1e-3, QStringLiteral("The blocks have gaps or another end."));
            check(worst < 0.03, QStringLiteral("An object does not follow its track."));
        }
    }
    check(found == wanted.size() && bed.size() == Speakers, QStringLiteral("Not ten speakers and three objects."));

    // The sound: in each second one speaker of the bed, the LFE too.
    std::vector<float> samples(static_cast<std::size_t>(Rate) * file->channels());
    std::set<int> heard;
    for (int second = 0; second < Seconds; ++second) {
        require(file->read(samples.data(), Rate) == Rate, QStringLiteral("libbw64 cannot read the samples."));
        std::vector<double> energy(file->channels());
        for (std::size_t index = 0; index < samples.size(); ++index) {
            energy[index % energy.size()] += static_cast<double>(samples[index]) * static_cast<double>(samples[index]);
        }
        double most = 0.0;
        double rest = 0.0;
        int loudest = -1;
        for (const int channel : bed) {
            const double each = std::sqrt(2.0 * energy[static_cast<std::size_t>(channel)] / Rate);
            if (each > most) {
                rest = std::max(rest, most);
                most = each;
                loudest = channel;
            } else {
                rest = std::max(rest, each);
            }
        }
        heard.insert(loudest);
        // The LFE goes through its low-pass (4th order, 120 Hz: 60 Hz at 94 %),
        // which also rings into the next second.
        const double level = second == 3 ? 0.2 * 16.0 / 17.0 : 0.2;
        check(std::abs(most - level) < 0.005 && rest < 0.004,
              QStringLiteral("Second %1: %2, others %3.").arg(second + 1).arg(most).arg(rest));
    }
    check(heard.size() == Speakers, QStringLiteral("Two speakers share a channel."));
    std::printf("container, document, references and samples: read by the EBU libraries\n");
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    QTemporaryDir temporary;
    const QDir directory(temporary.path());
    const QString kept = qEnvironmentVariable("FX_ADM_SEQUENCE");
    const QString path = kept.isEmpty() ? directory.filePath(QStringLiteral("sequence.wav")) : kept;
    makeSequence(directory, path);
    try {
        testSequence(path, true);
        if (const QString returned = qEnvironmentVariable("FX_ADM_RETURNED"); !returned.isEmpty()) {
            std::printf("== %s\n", qPrintable(returned));
            testSequence(returned, false);
        }
    } catch (const std::exception& error) {
        require(false, QStringLiteral("The EBU libraries refuse the file: %1").arg(QLatin1String(error.what())));
    }
    return finish("adm_conformance_tests");
}
