// Audio-only export: every codec, bit depth, rate and layout written and read
// back (channel order, level, length), the headers byte for byte (WAV, RF64,
// BW64, AIFF-C), the ADM of a file with objects against the
// Atmos profile, channel names in chna, then whole jobs: the mix, its
// stems, cancelling and failing without leaving files behind.

#include "Support/MediaFixtures.h"
#include "Support/TestCheck.h"

#include "backend/Audio/Decode/AudioSourceReader.h"
#include "backend/Audio/Stream/OfflineMix.h"
#include "backend/Export/Audio/AudioExportJob.h"
#include "backend/Export/Audio/AdmDocument.h"
#include "backend/Export/Encode/PcmFileWriter.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>
#include <QXmlStreamReader>
#include <QtEndian>

extern "C" {
#include <libavformat/avformat.h>
}

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <vector>

using namespace fxtest;

namespace {

constexpr double Pi = 3.14159265358979323846;

double toneOf(int channel) {
    return 300.0 + 170.0 * channel;
}

// Every channel its own tone and level, so a swapped channel is found.
std::vector<float> channelTones(int channels, int rate, qint64 frames) {
    std::vector<float> samples(static_cast<std::size_t>(frames * channels));
    for (qint64 frame = 0; frame < frames; ++frame) {
        for (int channel = 0; channel < channels; ++channel) {
            samples[static_cast<std::size_t>(frame * channels + channel)] = static_cast<float>(
                (0.2 + 0.05 * channel) *
                std::sin(2.0 * Pi * toneOf(channel) * static_cast<double>(frame) / rate));
        }
    }
    return samples;
}

std::uint64_t channelMaskOf(const QString& path) {
    AVFormatContext* format = nullptr;
    std::uint64_t mask = 0;
    if (avformat_open_input(&format, path.toUtf8().constData(), nullptr, nullptr) >= 0) {
        if (avformat_find_stream_info(format, nullptr) >= 0) {
            const AVChannelLayout& layout = format->streams[0]->codecpar->ch_layout;
            mask = layout.order == AV_CHANNEL_ORDER_NATIVE ? layout.u.mask : 0;
        }
        avformat_close_input(&format);
    }
    return mask;
}

bool writeFile(const QString& path, const AudioExportFormat& format,
               const std::vector<float>& samples, QString* error) {
    const std::unique_ptr<AudioFileEncoder> encoder = AudioFileEncoder::create(format.codec);
    if (!encoder->open(path, format, error)) {
        return false;
    }
    const int channels = speakerCount(format.layout);
    const auto frames = static_cast<qint64>(samples.size()) / channels;
    for (qint64 frame = 0; frame < frames; frame += 1000) { // not the codec's frame size
        if (!encoder->write(samples.data() + frame * channels, std::min<qint64>(1000, frames - frame),
                           error)) {
            return false;
        }
    }
    return encoder->finish(Loudness(), error);
}

// Chunks of a RIFF or AIFF file in their order; the content of "data" and
// "SSND" is cut to its first bytes.
struct Chunk {
    QByteArray id;
    qint64 size = 0;
    QByteArray content;
};
struct ChunkFile {
    QByteArray form;
    QByteArray type;
    quint32 formSize = 0;
    std::vector<Chunk> chunks;
    const Chunk* find(const char* id) const {
        const auto found = std::find_if(chunks.begin(), chunks.end(),
                                        [id](const Chunk& chunk) { return chunk.id == id; });
        return found != chunks.end() ? &*found : nullptr;
    }
    QByteArray content(const char* id) const { return find(id) ? find(id)->content : QByteArray(); }
};

ChunkFile chunksOf(const QString& path, bool bigEndian) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), QStringLiteral("Could not reopen ") + path);
    const auto number = [&](const QByteArray& bytes) {
        return bigEndian ? qFromBigEndian<quint32>(bytes.constData())
                         : qFromLittleEndian<quint32>(bytes.constData());
    };
    ChunkFile result;
    result.form = file.read(4);
    result.formSize = number(file.read(4));
    result.type = file.read(4);
    while (file.pos() + 8 <= file.size()) {
        Chunk chunk;
        chunk.id = file.read(4);
        chunk.size = number(file.read(4));
        if (chunk.size == 0xFFFFFFFFLL && result.find("ds64")) {
            chunk.size = qFromLittleEndian<qint64>(result.content("ds64").constData() + 8);
        }
        const qint64 next = file.pos() + chunk.size + chunk.size % 2;
        chunk.content = file.read(std::min<qint64>(chunk.size, 4 << 20));
        result.chunks.push_back(chunk);
        if (!file.seek(next)) {
            break;
        }
    }
    return result;
}

template<typename Value>
Value little(const QByteArray& bytes, int offset) {
    return bytes.size() >= offset + static_cast<int>(sizeof(Value))
        ? qFromLittleEndian<Value>(bytes.constData() + offset) : Value{};
}
template<typename Value>
Value big(const QByteArray& bytes, int offset) {
    return bytes.size() >= offset + static_cast<int>(sizeof(Value))
        ? qFromBigEndian<Value>(bytes.constData() + offset) : Value{};
}

// --- 1. Rules ---------------------------------------------------------------------

void testRules() {
    std::printf("== format rules\n");
    for (const AudioExportCodecSpec& spec : audioExportCodecs()) {
        check(&audioExportCodecSpec(spec.codec) == &spec, spec.id + QStringLiteral(": wrong table row."));
        check(AudioFileEncoder::isAvailable(spec.codec),
              spec.id + QStringLiteral(": this FFmpeg build has no encoder."));
        for (const int bits : {0, 8, 16, 24, 32}) {
            for (const int rate : {8000, 44100, 48000, 96000}) {
                for (const SpeakerLayout layout : speakerLayouts()) {
                    const AudioExportFormat format =
                        AudioExportFormat{spec.codec, bits, rate, layout}.normalized();
                    check((spec.bitDepths.isEmpty() ? format.bitDepth == 0
                                                    : spec.bitDepths.contains(format.bitDepth)) &&
                              spec.sampleRates.contains(format.sampleRate) &&
                              speakerCount(format.layout) <= spec.maximumChannels,
                          spec.id + QStringLiteral(": an impossible format got through."));
                }
            }
        }
    }
}

// --- 2. Formats -------------------------------------------------------------------

void testFormats(const QDir& directory) {
    std::printf("== every format written and read back\n");
    int files = 0;
    for (const AudioExportCodecSpec& spec : audioExportCodecs()) {
        const bool lossless = !spec.bitDepths.isEmpty();
        for (const int bits : lossless ? spec.bitDepths : QVector<int>{0}) {
            for (const int rate : spec.sampleRates) {
                for (const SpeakerLayout layout : speakerLayouts()) {
                    const int channels = speakerCount(layout);
                    if (channels > spec.maximumChannels) {
                        continue;
                    }
                    const QString name = QStringLiteral("%1 %2 bit %3 Hz %4")
                        .arg(spec.id).arg(bits).arg(rate)
                        .arg(QLatin1String(speakerLayoutInfo(layout).id));
                    const QString path = directory.filePath(QStringLiteral("format.") + spec.suffix);
                    const qint64 frames = rate / 2 + 77;
                    const std::vector<float> samples = channelTones(channels, rate, frames);
                    QString error;
                    if (!check(writeFile(path, {spec.codec, bits, rate, layout}, samples, &error),
                               name + QStringLiteral(": ") + error)) {
                        continue;
                    }
                    ++files;
                    int readRate = 0;
                    int readChannels = 0;
                    const std::vector<float> read = decodeAudioReference(path, &readRate, &readChannels);
                    if (!check(readRate == rate && readChannels == channels,
                               name + QStringLiteral(": read as %1 Hz, %2 channels.")
                                          .arg(readRate).arg(readChannels))) {
                        continue;
                    }
                    if (lossless) {
                        const double step = bits == 32 ? 0.0 : 1.01 / (1 << (bits - 1));
                        double worst = read.size() == samples.size() ? 0.0 : 1.0;
                        for (std::size_t index = 0; index < std::min(read.size(), samples.size()); ++index) {
                            worst = std::max(worst, static_cast<double>(std::abs(read[index] - samples[index])));
                        }
                        check(worst <= step, name + QStringLiteral(": differs by %1 (%2 of %3 samples).")
                                                       .arg(worst).arg(read.size()).arg(samples.size()));
                    } else {
                        for (int channel = 0; channel < channels; ++channel) {
                            const bool lfe = speakerLayoutInfo(layout)
                                .speakers[static_cast<std::size_t>(channel)].lowFrequency;
                            const ToneAnalysis tone = analyseChannel(
                                read, channels, channel, rate, toneOf(channel),
                                toneOf((channel + 1) % channels), rate / 8, rate / 4);
                            // Codecs cut the LFE at some 100 Hz: only its place counts.
                            check(tone.otherToneRatio < 0.05 && (lfe || tone.expectedToneRatio > 0.9),
                                  name + QStringLiteral(": channel %1 is not itself.").arg(channel));
                            check(lfe || std::abs(tone.rms * std::sqrt(2.0) - (0.2 + 0.05 * channel)) < 0.03,
                                  name + QStringLiteral(": channel %1 has the wrong level.").arg(channel));
                        }
                    }
                    // The speakers as another program (FFmpeg) reads them. Two
                    // things it cannot: the wide speakers of 9.x in WAV and FLAC,
                    // where no mask has them, and the 7.1 tag of AIFF, which its
                    // table lacks. testHeaders() looks at the bytes. AIFF calls the
                    // 5.1 surrounds side.
                    if (bits > 0 && layout != SpeakerLayout::Stereo) {
                        const bool aiff = spec.codec == AudioExportCodec::Aiff;
                        std::uint64_t mask = speakerLayoutInfo(layout).channelMask();
                        if (((mask >> 31) != 0 && !aiff) || (aiff && layout == SpeakerLayout::Surround71)) {
                            mask = 0;
                        } else if (aiff && layout == SpeakerLayout::Surround51) {
                            mask = 0x60F;
                        }
                        check(channelMaskOf(path) == mask,
                              name + QStringLiteral(": wrong channel mask 0x%1.").arg(channelMaskOf(path), 0, 16));
                    }
                }
            }
        }
    }
    std::printf("%d files\n", files);

    // Over full scale: integers clip, float keeps it.
    const std::vector<float> loud{1.5F, -1.5F, 0.5F, -0.5F};
    for (const int bits : {16, 24, 32}) {
        const QString path = directory.filePath(QStringLiteral("loud.wav"));
        QString error;
        require(writeFile(path, {AudioExportCodec::Wav, bits, 48000, SpeakerLayout::Stereo}, loud, &error),
                error);
        int rate = 0;
        int channels = 0;
        const std::vector<float> read = decodeAudioReference(path, &rate, &channels);
        const float limit = bits == 32 ? 1.5F : 1.0F;
        check(read.size() == 4 && std::abs(read[0] - limit) < 1e-4F && std::abs(read[1] + limit) < 1e-4F &&
                  std::abs(read[2] - 0.5F) < 1e-4F,
              QStringLiteral("%1 bit: levels over full scale are wrong.").arg(bits));
    }
}

// --- 3. Headers -------------------------------------------------------------------------

void testHeaders(const QDir& directory) {
    std::printf("== headers\n");
    struct Expected {
        SpeakerLayout layout;
        quint32 waveMask;
        quint32 aiffTag; // 0: descriptions
    };
    const Expected table[] = {{SpeakerLayout::Stereo, 0x3, (101U << 16) | 2},
                              {SpeakerLayout::Surround51, 0x3F, (121U << 16) | 6},
                              {SpeakerLayout::Surround71, 0x63F, (189U << 16) | 8},
                              {SpeakerLayout::Surround712, 0x563F, 0},
                              {SpeakerLayout::Surround90, 0x637, 0},
                              {SpeakerLayout::Surround91, 0x63F, 0}};
    for (const Expected& each : table) {
        const int channels = speakerCount(each.layout);
        const std::vector<float> samples = channelTones(channels, 48000, 1001);
        for (const int bits : {16, 24, 32}) {
            const QString name = QStringLiteral("%1, %2 bit: ")
                .arg(QLatin1String(speakerLayoutInfo(each.layout).id)).arg(bits);
            const int block = channels * bits / 8;
            QString error;
            const QString wave = directory.filePath(QStringLiteral("header.wav"));
            require(writeFile(wave, {AudioExportCodec::Wav, bits, 48000, each.layout}, samples, &error), error);
            const ChunkFile riff = chunksOf(wave, false);
            const QByteArray format = riff.content("fmt ");
            check(riff.form == "RIFF" && riff.type == "WAVE" && riff.formSize + 8 == QFileInfo(wave).size(),
                  name + QStringLiteral("the RIFF size is wrong."));
            check(format.size() == 40 && little<quint16>(format, 0) == 0xFFFE &&
                      little<quint16>(format, 2) == channels && little<quint32>(format, 4) == 48000 &&
                      little<quint32>(format, 8) == static_cast<quint32>(48000 * block) &&
                      little<quint16>(format, 12) == block && little<quint16>(format, 14) == bits &&
                      little<quint16>(format, 16) == 22 && little<quint16>(format, 18) == bits,
                  name + QStringLiteral("the format is not WAVE_FORMAT_EXTENSIBLE."));
            check(little<quint32>(format, 20) == each.waveMask,
                  name + QStringLiteral("dwChannelMask is 0x%1.").arg(little<quint32>(format, 20), 0, 16));
            check(little<quint16>(format, 24) == (bits == 32 ? 3 : 1) &&
                      format.mid(26) == QByteArray("\x00\x00\x00\x00\x10\x00\x80\x00\x00\xAA\x00\x38\x9B\x71", 14),
                  name + QStringLiteral("the sub format is wrong."));
            check((riff.find("fact") != nullptr) == (bits == 32) && riff.find("data") &&
                      riff.find("data")->size == 1001LL * block,
                  name + QStringLiteral("fact or data is wrong."));

            const QString aiff = directory.filePath(QStringLiteral("header.aiff"));
            require(writeFile(aiff, {AudioExportCodec::Aiff, bits, 48000, each.layout}, samples, &error), error);
            const ChunkFile form = chunksOf(aiff, true);
            const QByteArray common = form.content("COMM");
            check(form.form == "FORM" && form.type == "AIFC" && form.formSize + 8 == QFileInfo(aiff).size() &&
                      big<quint16>(common, 0) == channels && big<quint32>(common, 2) == 1001 &&
                      big<quint16>(common, 6) == bits && common.mid(18, 4) == (bits == 32 ? "fl32" : "NONE") &&
                      form.find("SSND") && form.find("SSND")->size == 1001LL * block + 8,
                  name + QStringLiteral("the AIFF header is wrong."));
            const QByteArray layout = form.content("CHAN");
            check(big<quint32>(layout, 0) == each.aiffTag,
                  name + QStringLiteral("the CHAN tag is 0x%1.").arg(big<quint32>(layout, 0), 0, 16));
            bool described = layout.size() == (each.aiffTag != 0 ? 12 : 12 + channels * 20) &&
                             big<quint32>(layout, 8) == (each.aiffTag != 0 ? 0U : static_cast<quint32>(channels));
            for (int channel = 0; each.aiffTag == 0 && channel < channels; ++channel) {
                // L 1, R 2, C 3, LFE 4, rear 5 6, side 10 11, top 13 15, wide 35 36.
                const int bit = speakerLayoutInfo(each.layout).speakers[static_cast<std::size_t>(channel)].maskBit;
                described = described && big<quint32>(layout, 12 + channel * 20) ==
                                             static_cast<quint32>(bit == 31 ? 35 : bit == 32 ? 36 : bit + 1);
            }
            check(described, name + QStringLiteral("the CHAN descriptions are wrong."));
        }
    }

    // Beyond the border the 64-bit sizes take over (moved down here: the file
    // is what it would be at 4 GB), and FFmpeg still reads it.
    const std::vector<float> samples = channelTones(6, 48000, 5000);
    const QString path = directory.filePath(QStringLiteral("large.wav"));
    PcmFileWriter writer;
    writer.setRiffLimitForTesting(10000);
    QString error;
    Loudness loudness;
    loudness.integrated = -23.04F;
    loudness.truePeak = -1.5F;
    require(writer.open(path, {AudioExportCodec::Wav, 24, 48000, SpeakerLayout::Surround51}, &error) &&
                writer.write(samples.data(), 5000, &error) && writer.finish(loudness, &error), error);
    const ChunkFile large = chunksOf(path, false);
    const QByteArray sizes = large.content("ds64");
    check(large.form == "RF64" && large.formSize == 0xFFFFFFFFU && large.chunks.front().id == "ds64" &&
              little<qint64>(sizes, 0) + 8 == QFileInfo(path).size() &&
              little<qint64>(sizes, 8) == 5000 * 18 && little<qint64>(sizes, 16) == 5000,
          QStringLiteral("The RF64 header is wrong."));
    const QByteArray bext = large.content("bext");
    check(bext.size() == 602 && bext.startsWith("5.1: L R C LFE Ls Rs") && little<quint16>(bext, 346) == 2 &&
              little<qint16>(bext, 412) == -2304 && little<qint16>(bext, 414) == 0x7FFF &&
              little<qint16>(bext, 416) == -150,
          QStringLiteral("The bext chunk is wrong."));
    int rate = 0;
    int channels = 0;
    check(decodeAudioReference(path, &rate, &channels).size() == samples.size() && channels == 6,
          QStringLiteral("The RF64 file cannot be read."));
}

// --- 4. Jobs ------------------------------------------------------------------------

AudioExportJob::Result runJob(AudioExportRequest request) {
    AudioExportJob job(std::move(request));
    while (!job.isFinished()) {
        QThread::msleep(1);
    }
    return job.result();
}

// Three tracks of `source`: stereo, moving through the room, and muted.
AudioExportRequest makeRequest(const QString& source, const QString& path, SpeakerLayout project,
                               const AudioExportFormat& format, double seconds) {
    AudioMix mix;
    mix.setLayout(project);
    mix.setMasterGainDb(6.0F); // into the limiter
    AudioTrackMix panned;
    panned.pan = -0.5F;
    mix.setTrack(5, panned);
    AudioTrackMix moving;
    moving.mode = AudioTrackMode::Surround;
    moving.spatial.edit(0, {-1.0F, 1.0F, 0.0F, 0.0F}, true);
    moving.spatial.edit(24, {1.0F, -1.0F, 1.0F, 0.5F}, true);
    moving.lfeSend.edit(0, -3.0F);
    mix.setTrack(6, moving);
    AudioTrackMix muted;
    muted.mute = true;
    mix.setTrack(7, muted);
    std::vector<AudioMixdownClip> clips;
    const auto total = static_cast<qint64>(seconds * format.sampleRate);
    for (const int track : {5, 6, 7}) {
        AudioMixdownClip clip;
        clip.sourcePath = source;
        clip.trackId = track;
        clip.startSample = (track - 5) * 1234;
        clip.endSample = total;
        clips.push_back(clip);
    }
    AudioExportRequest request;
    request.plan = AudioMixPlan::build(std::move(clips), mix, FrameRate{24, 1}, format.sampleRate);
    request.totalSamples = total;
    request.format = format;
    request.path = path;
    request.trackNames = {{5, QStringLiteral("A1")}, {6, QStringLiteral("Voice/Over: 2")},
                          {7, QStringLiteral("A3")}};
    return request;
}

void testJobs(const QDir& directory, const QString& source) {
    std::printf("== jobs: mix and stems\n");
    struct Case {
        SpeakerLayout project;
        SpeakerLayout output;
    };
    for (const Case& each : {Case{SpeakerLayout::Stereo, SpeakerLayout::Stereo},
                             Case{SpeakerLayout::Surround51, SpeakerLayout::Surround51},
                             Case{SpeakerLayout::Surround712, SpeakerLayout::Surround712},
                             Case{SpeakerLayout::Surround71, SpeakerLayout::Stereo}}) {
        const QString label = QStringLiteral("%1 as %2")
            .arg(QLatin1String(speakerLayoutInfo(each.project).id),
                 QLatin1String(speakerLayoutInfo(each.output).id));
        QDir target(directory.filePath(QString(label).replace(QLatin1Char('.'), QLatin1Char('_'))));
        require(target.mkpath(QStringLiteral(".")), QStringLiteral("No target directory."));
        AudioExportRequest request =
            makeRequest(source, target.filePath(QStringLiteral("Mix 1.2.wav")), each.project,
                        {AudioExportCodec::Wav, 32, 48000, each.output}, 2.5);
        request.stems = true;
        const AudioExportJob::Result result = runJob(request);
        if (!check(result.succeeded(), label + QStringLiteral(": ") + result.error)) {
            continue;
        }
        // Muted tracks give no stem; names are safe for the file system.
        const QStringList expected{
            target.filePath(QStringLiteral("Mix 1.2.wav")),
            target.filePath(QStringLiteral("Mix 1.2 - A1.wav")),
            target.filePath(QStringLiteral("Mix 1.2 - Voice_Over_ 2.wav"))};
        check(result.files == expected && target.entryList(QDir::Files).size() == 3,
              label + QStringLiteral(": unexpected files: ") + target.entryList(QDir::Files).join(QStringLiteral(", ")));

        // The mix is the mix of OfflineMix, the stems add up to it.
        const int channels = speakerCount(each.output);
        std::vector<std::vector<float>> files;
        for (const QString& path : result.files) {
            int rate = 0;
            int fileChannels = 0;
            files.push_back(decodeAudioReference(path, &rate, &fileChannels));
            check(fileChannels == channels &&
                      files.back().size() == static_cast<std::size_t>(request.totalSamples * channels),
                  label + QStringLiteral(": wrong length or channels."));
        }
        OfflineMix mix(request.plan, each.output);
        std::vector<float> block(static_cast<std::size_t>(OfflineMix::BlockFrames * channels));
        double mixError = 0.0;
        double stemError = 0.0;
        float peak = 0.0F;
        for (qint64 sample = 0; sample < request.totalSamples; sample += OfflineMix::BlockFrames) {
            const int frames = static_cast<int>(
                std::min<qint64>(OfflineMix::BlockFrames, request.totalSamples - sample));
            require(mix.render(sample, frames, block.data()), mix.error());
            for (int index = 0; index < frames * channels; ++index) {
                const auto at = static_cast<std::size_t>(sample * channels + index);
                const float value = files[0].at(at);
                mixError = std::max(mixError, static_cast<double>(
                    std::abs(value - block[static_cast<std::size_t>(index)])));
                stemError = std::max(stemError, static_cast<double>(
                    std::abs(value - files[1].at(at) - files[2].at(at))));
                peak = std::max(peak, std::abs(value));
            }
        }
        std::printf("%-16s mix error %.1e, stems error %.1e, peak %.2f\n", qPrintable(label), mixError,
                    stemError, static_cast<double>(peak));
        check(mixError == 0.0, label + QStringLiteral(": the file is not the mix."));
        check(stemError < 1e-6, label + QStringLiteral(": the stems do not add up to the mix."));
        check(peak > 0.05F && result.peak == peak, label + QStringLiteral(": wrong peak."));
    }
}

// Two tracks of one name: a file each, with what is on the track.
void testSameNames(const QDir& directory, const QString& source) {
    std::printf("== jobs: stems of tracks with the same name\n");
    QDir target(directory.filePath(QStringLiteral("same")));
    require(target.mkpath(QStringLiteral(".")), QStringLiteral("No target directory."));
    AudioExportRequest request = makeRequest(source, target.filePath(QStringLiteral("Mix.wav")), SpeakerLayout::Stereo,
                                             {AudioExportCodec::Wav, 32, 48000, SpeakerLayout::Stereo}, 1.0);
    request.stems = true;
    request.trackNames = {{5, QStringLiteral("Dialog")}, {6, QStringLiteral("dialog")}, {7, QStringLiteral("A3")}};
    const AudioExportJob::Result result = runJob(request);
    require(result.succeeded(), result.error);
    check(target.entryList(QDir::Files).size() == 3 && result.files.size() == 3 &&
              result.files.at(2) == target.filePath(QStringLiteral("Mix - dialog (2).wav")),
          QStringLiteral("Unexpected files: ") + target.entryList(QDir::Files).join(QStringLiteral(", ")));
    int rate = 0;
    int channels = 0;
    const std::vector<float> mix = decodeAudioReference(result.files.at(0), &rate, &channels);
    const std::vector<float> first = decodeAudioReference(result.files.at(1), &rate, &channels);
    const std::vector<float> second = decodeAudioReference(result.files.at(2), &rate, &channels);
    float error = mix.size() == first.size() && mix.size() == second.size() && !mix.empty() ? 0.0F : 1.0F;
    for (std::size_t index = 0; error < 1.0F && index < mix.size(); ++index) {
        error = std::max(error, std::abs(mix[index] - first[index] - second[index]));
    }
    check(error < 1e-6F, QStringLiteral("The stems of one name are not those of their tracks."));
}

// Multichannel files on the timeline, from file to file.
void testBeds(const QDir& directory) {
    std::printf("== beds: file, timeline, file\n");
    for (const SpeakerLayout layout : speakerLayouts()) {
        if (layout == SpeakerLayout::Stereo) {
            continue;
        }
        const QString name = QLatin1String(speakerLayoutInfo(layout).id);
        const int channels = speakerCount(layout);
        const std::vector<float> samples = channelTones(channels, 48000, 30000);
        const QString source = directory.filePath(QStringLiteral("bed.wav"));
        const QString target = directory.filePath(QStringLiteral("bed-out.wav"));
        QString error;
        require(writeFile(source, {AudioExportCodec::Wav, 32, 48000, layout}, samples, &error), error);
        for (const AudioTrackMode mode : {AudioTrackMode::Surround, AudioTrackMode::Stereo}) {
            AudioMix mix;
            mix.setLayout(layout);
            mix.setLfeFilter(LfeFilter::Off);
            mix.setLimiterCeiling(std::nullopt);
            AudioTrackMix strip;
            strip.mode = mode;
            mix.setTrack(1, strip);
            AudioMixdownClip clip;
            clip.sourcePath = source;
            clip.trackId = 1;
            clip.endSample = 30000;
            AudioExportRequest request;
            request.plan = AudioMixPlan::build({clip}, mix, FrameRate{24, 1}, 48000);
            request.totalSamples = 30000;
            request.format = {AudioExportCodec::Wav, 32, 48000, layout};
            request.path = target;
            const AudioExportJob::Result result = runJob(request);
            require(result.succeeded(), result.error);
            int rate = 0;
            int count = 0;
            const std::vector<float> read = decodeAudioReference(target, &rate, &count);
            require(count == channels && read.size() == samples.size(), name + QStringLiteral(": wrong length."));
            if (mode == AudioTrackMode::Surround) {
                check(read == samples, name + QStringLiteral(": the bed does not come out as it went in."));
                continue;
            }
            // A stereo track hears the file as its downmix, in front only.
            double worst = 0.0;
            for (std::size_t frame = 0; frame < 30000; ++frame) {
                const std::size_t first = frame * static_cast<std::size_t>(channels);
                std::array<float, 2> expected{};
                std::vector<float> one(samples.begin() + static_cast<std::ptrdiff_t>(first),
                                       samples.begin() + static_cast<std::ptrdiff_t>(first) + channels);
                writeInterleaved({one.data(), channels, 1}, layout, 1, SpeakerLayout::Stereo, expected.data());
                for (std::size_t channel = 0; channel < static_cast<std::size_t>(channels); ++channel) {
                    const float wanted = channel < 2 ? expected[channel] : 0.0F;
                    worst = std::max(worst, static_cast<double>(std::abs(read[first + channel] - wanted)));
                }
            }
            check(worst < 1e-5, name + QStringLiteral(": on a stereo track the file is not its ITU downmix "
                                                      "(%1 beside it).").arg(worst));
        }
    }
}

// The axml chunk as a tree.
struct Element {
    QString name;
    std::map<QString, QString> attributes;
    QString text;
    std::vector<Element> children;

    std::vector<const Element*> all(const char* child) const {
        std::vector<const Element*> found;
        for (const Element& each : children) {
            if (each.name == QLatin1String(child)) {
                found.push_back(&each);
            }
        }
        return found;
    }
    // Text of the only child of that name; else empty.
    QString only(const char* child) const {
        const auto found = all(child);
        return found.size() == 1 ? found.front()->text : QString();
    }
    QString attribute(const char* key) const {
        const auto found = attributes.find(QLatin1String(key));
        return found != attributes.end() ? found->second : QString();
    }
};

Element readElement(QXmlStreamReader& xml) {
    Element element;
    element.name = xml.name().toString();
    const QXmlStreamAttributes attributes = xml.attributes();
    for (const QXmlStreamAttribute& attribute : attributes) {
        element.attributes[attribute.name().toString()] = attribute.value().toString();
    }
    while (!xml.atEnd() && xml.readNext() != QXmlStreamReader::EndElement) {
        if (xml.isStartElement()) {
            element.children.push_back(readElement(xml));
        } else if (xml.isCharacters()) {
            element.text += xml.text();
        }
    }
    return element;
}

Element admOf(const QByteArray& axml) {
    QXmlStreamReader xml(axml);
    require(xml.readNextStartElement(), QStringLiteral("The axml chunk is empty."));
    Element element = readElement(xml);
    check(!xml.hasError(), QStringLiteral("The axml chunk is no XML: ") + xml.errorString());
    for (const char* step : {"coreMetadata", "format", "audioFormatExtended"}) {
        require(element.all(step).size() == 1, QStringLiteral("The axml chunk has no ") + QLatin1String(step));
        element = Element(*element.all(step).front());
    }
    return element;
}

double secondsOf(const QString& text) {
    return text.mid(0, 2).toInt() * 3600 + text.mid(3, 2).toInt() * 60 + text.mid(6).toDouble();
}

struct AdmBlock {
    double start = 0.0;
    double length = 0.0;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double size = 0.0;
};
struct AdmObject {
    QString name;
    std::vector<AdmBlock> blocks;
};
struct AdmFile {
    std::vector<QString> bed; // speakerLabel per channel
    std::vector<AdmObject> objects;
};

// The rules of the Dolby Atmos Master ADM Profile an importer insists on,
// checked on a finished file.
AdmFile checkProfile(const ChunkFile& file, double length) {
    const auto rule = [](bool holds, const char* what) {
        check(holds, QStringLiteral("Atmos profile: ") + QLatin1String(what));
    };
    const Element adm = admOf(file.content("axml"));
    const QByteArray format = file.content("fmt ");
    const int channels = little<quint16>(format, 2);
    rule(format.size() == 16 && little<quint16>(format, 0) == 1 && little<quint16>(format, 14) == 24 &&
             (little<quint32>(format, 4) == 48000 || little<quint32>(format, 4) == 96000) && channels <= 128,
         "24 bit PCM at 48 or 96 kHz");

    // Every id once, every reference to one of them.
    std::map<QString, int> defined;
    std::vector<QString> references;
    for (const Element& each : adm.children) {
        for (const char* key : {"UID", "audioProgrammeID", "audioContentID", "audioObjectID", "audioPackFormatID",
                                "audioChannelFormatID", "audioStreamFormatID", "audioTrackFormatID"}) {
            if (!each.attribute(key).isEmpty()) {
                ++defined[each.attribute(key)];
            }
        }
        for (const Element& child : each.children) {
            if (child.name.endsWith(QStringLiteral("Ref"))) {
                references.push_back(child.text);
            }
        }
    }
    rule(std::all_of(defined.begin(), defined.end(), [](const auto& id) { return id.second == 1; }) &&
             std::all_of(references.begin(), references.end(),
                         [&](const QString& id) { return defined.count(id) == 1; }),
         "ids are unique and lead somewhere");
    const auto byId = [&](const char* kind, const QString& id) -> const Element* {
        const QString key = QLatin1String(kind) + QStringLiteral("ID");
        for (const Element* each : adm.all(kind)) {
            if (each->attributes.count(key) != 0 && each->attributes.at(key) == id) {
                return each;
            }
        }
        require(false, QStringLiteral("Atmos profile: no ") + id);
        return nullptr;
    };

    const auto programmes = adm.all("audioProgramme");
    const auto contents = adm.all("audioContent");
    const auto objects = adm.all("audioObject");
    require(programmes.size() == 1 && !objects.empty(), QStringLiteral("Atmos profile: not one programme."));
    rule(programmes[0]->attribute("audioProgrammeID") == QStringLiteral("APR_1001") &&
             programmes[0]->attribute("audioProgrammeName") == QStringLiteral("Atmos_Master") &&
             std::abs(secondsOf(programmes[0]->attribute("end")) - length) < 2e-5,
         "the programme");
    rule(contents.size() == objects.size() && programmes[0]->all("audioContentIDRef").size() == contents.size() &&
             objects.size() <= 119, "a content per object");
    AdmFile result;
    int channel = 0;
    for (std::size_t index = 0; index < objects.size(); ++index) {
        const auto four = [](int number) { return QStringLiteral("%1").arg(number, 4, 16, QLatin1Char('0')); };
        const int number = static_cast<int>(index);
        const Element& content = *contents[index];
        const Element& object = *objects[index];
        const QString id = QStringLiteral("AO_") + four(index == 0 ? 0x1001 : 0x100A + number);
        const auto dialogue = content.all("dialogue");
        rule(content.attribute("audioContentID") == QStringLiteral("ACO_") + four(0x1001 + number) &&
                 content.only("audioObjectIDRef") == id && dialogue.size() == 1 &&
                 dialogue[0]->text == QStringLiteral("2") &&
                 dialogue[0]->attribute("mixedContentKind") == QStringLiteral("0"),
             "the contents");
        rule(object.attribute("audioObjectID") == id && object.attribute("start") == QStringLiteral("00:00:00.00000") &&
                 object.attribute("duration") == programmes[0]->attribute("end"),
             "the objects");
        const Element& pack = *byId("audioPackFormat", object.only("audioPackFormatIDRef"));
        const auto uids = object.all("audioTrackUIDRef");
        const auto formats = pack.all("audioChannelFormatIDRef");
        const bool isBed = index == 0;
        rule(pack.attribute("typeLabel") == (isBed ? QStringLiteral("0001") : QStringLiteral("0003")) &&
                 pack.attribute("typeDefinition") == (isBed ? QStringLiteral("DirectSpeakers") : QStringLiteral("Objects")) &&
                 uids.size() == formats.size() && (isBed || uids.size() == 1),
             "a pack per object");
        if (!isBed) {
            result.objects.push_back({object.attribute("audioObjectName"), {}});
        }
        for (std::size_t each = 0; each < uids.size(); ++each, ++channel) {
            // File channel, chna, UID, track, stream and channel format agree.
            const QByteArray entry = file.content("chna").mid(4 + channel * 40, 40);
            const QString uid = QStringLiteral("ATU_%1").arg(channel + 1, 8, 16, QLatin1Char('0'));
            const Element* track = nullptr;
            for (const Element* candidate : adm.all("audioTrackUID")) {
                track = candidate->attribute("UID") == uid ? candidate : track;
            }
            require(track != nullptr, QStringLiteral("Atmos profile: no ") + uid);
            const QString trackFormat = track->only("audioTrackFormatIDRef");
            const Element& stream = *byId("audioStreamFormat",
                                          byId("audioTrackFormat", trackFormat)->only("audioStreamFormatIDRef"));
            rule(little<quint16>(entry, 0) == channel + 1 && entry.mid(2, 12) == uid.toLatin1() &&
                     entry.mid(14, 14) == trackFormat.toLatin1() && entry[39] == '\0' &&
                     entry.mid(28, 11) == pack.attribute("audioPackFormatID").toLatin1() &&
                     uids[each]->text == uid && track->attribute("bitDepth") == QStringLiteral("24") &&
                     track->attribute("sampleRate").toUInt() == little<quint32>(format, 4) &&
                     stream.only("audioTrackFormatIDRef") == trackFormat &&
                     stream.only("audioChannelFormatIDRef") == formats[each]->text &&
                     stream.only("audioPackFormatIDRef") == pack.attribute("audioPackFormatID"),
                 "chna and axml agree");
            const Element& channelFormat = *byId("audioChannelFormat", formats[each]->text);
            const auto blocks = channelFormat.all("audioBlockFormat");
            rule(channelFormat.attribute("typeLabel") == pack.attribute("typeLabel") && !blocks.empty() &&
                     (!isBed || blocks.size() == 1),
                 "the channel formats");
            double time = 0.0;
            for (const Element* block : blocks) {
                AdmBlock read;
                for (const Element* position : block->all("position")) {
                    const QString axis = position->attribute("coordinate");
                    (axis == QStringLiteral("X") ? read.x : axis == QStringLiteral("Y") ? read.y : read.z) =
                        position->text.toDouble();
                }
                rule(block->only("cartesian") == QStringLiteral("1") && block->all("position").size() == 3,
                     "positions are cartesian");
                if (isBed) {
                    rule(block->attributes.size() == 1, "a bed block has no time");
                    result.bed.push_back(block->only("speakerLabel"));
                    continue;
                }
                const auto jump = block->all("jumpPosition");
                rule(jump.size() == 1 && jump[0]->text == QStringLiteral("1") &&
                         jump[0]->attribute("interpolationLength") ==
                             (block == blocks.front() ? QStringLiteral("0") : QStringLiteral("0.005208")),
                     "jumpPosition");
                rule(!block->only("width").isEmpty() && block->only("width") == block->only("depth") &&
                         block->only("width") == block->only("height"),
                     "one size");
                read.start = secondsOf(block->attribute("rtime"));
                read.length = secondsOf(block->attribute("duration"));
                read.size = block->only("width").toDouble();
                rule(std::abs(read.start - time) < 1e-7 && read.length > 0.01, "blocks join");
                time = read.start + read.length;
                result.objects.back().blocks.push_back(read);
            }
            rule(isBed || std::abs(time - length) < 2e-5, "blocks reach the end");
        }
    }
    rule(channel == channels && little<quint16>(file.content("chna"), 0) == channels, "every channel is named");

    // dbmd: segments whose bytes add up to 0 with their size.
    const QByteArray dolby = file.content("dbmd");
    require(dolby.size() > 4, QStringLiteral("Atmos profile: no dbmd chunk."));
    qsizetype at = 4;
    std::vector<int> segments;
    bool sums = little<quint32>(dolby, 0) == 0x01000006U;
    while (at + 4 <= dolby.size() && dolby[at] != '\0') {
        const int size = little<quint16>(dolby, static_cast<int>(at + 1));
        int sum = size;
        for (const char byte : dolby.mid(at + 3, size + 1)) {
            sum += static_cast<unsigned char>(byte);
        }
        sums = sums && (sum & 0xFF) == 0 && at + 4 + size < dolby.size();
        segments.push_back(dolby[at]);
        if (dolby[at] == 10) {
            sums = sums && little<quint32>(dolby, static_cast<int>(at + 3)) == 0xF8726FBDU &&
                   little<quint16>(dolby, static_cast<int>(at + 7)) == channels &&
                   size == 7 + 9 * 15 + 2 * channels;
        }
        at += 4 + size;
    }
    rule(sums && segments == std::vector<int>{7, 9, 10}, "the dbmd chunk");
    return result;
}

// Largest distance between the mix and the 7.1.2 bed and objects of the ADM
// file of `request`, placed again.
double besideTheMix(const AudioExportRequest& request) {
    constexpr std::array<std::size_t, 10> BusOfBed{0, 1, 2, 3, 6, 7, 4, 5, 8, 9}; // side before rear
    OfflineMix whole(request.plan, SpeakerLayout::Surround712);
    OfflineMix parts(request.plan, SpeakerLayout::Surround712, OfflineMix::Form::Objects);
    QString error;
    require(whole.checkSources(&error) && parts.checkSources(&error), error);
    const std::size_t width = 10 + parts.objects().size();
    const auto total = static_cast<std::size_t>(request.totalSamples);
    int rate = 0;
    int channels = 0;
    const std::vector<float> samples = decodeAudioReference(request.path, &rate, &channels);
    require(static_cast<std::size_t>(channels) == width && samples.size() == total * width,
            QStringLiteral("Wrong length."));
    std::vector<float> block(OfflineMix::BlockFrames * 10);
    std::vector<float> panned(OfflineMix::BlockFrames * 10);
    std::vector<float> object(OfflineMix::BlockFrames);
    double worst = 0.0;
    for (std::size_t sample = 0; sample < total; sample += OfflineMix::BlockFrames) {
        const auto frames = static_cast<int>(std::min<std::size_t>(OfflineMix::BlockFrames, total - sample));
        require(whole.render(static_cast<qint64>(sample), frames, block.data()), whole.error());
        std::fill(panned.begin(), panned.end(), 0.0F);
        const AudioBusView bus{panned.data(), 10, OfflineMix::BlockFrames};
        const auto at = [&](int frame, std::size_t channel) {
            return samples[(sample + static_cast<std::size_t>(frame)) * width + channel];
        };
        for (std::size_t each = 0; each < parts.objects().size(); ++each) {
            for (int frame = 0; frame < frames; ++frame) {
                object[static_cast<std::size_t>(frame)] = at(frame, 10 + each);
            }
            const OfflineMix::Object& from = parts.objects()[each];
            panObject(whole.plan(), from.track, from.part, object.data(), static_cast<qint64>(sample), frames, bus);
        }
        for (int frame = 0; frame < frames; ++frame) {
            for (std::size_t each = 0; each < 10; ++each) {
                const std::size_t channel = BusOfBed[each];
                const float sum = at(frame, each) + bus.channel(static_cast<int>(channel))[frame];
                worst = std::max(worst, static_cast<double>(
                    std::abs(sum - block[static_cast<std::size_t>(frame) * 10 + channel])));
            }
        }
    }
    return worst;
}

// A bed, still and moving objects from mono and stereo sources, read back from
// the file alone.
void testAdm(const QDir& directory, const QString& source) {
    std::printf("== ADM: bed and objects\n");
    const QString path = directory.filePath(QStringLiteral("adm.wav"));
    // A 5.1 file on a surround track: part of the bed, no object.
    const QString bedPath = directory.filePath(QStringLiteral("bed51.wav"));
    QString error;
    require(writeFile(bedPath, {AudioExportCodec::Wav, 24, 48000, SpeakerLayout::Surround51},
                      channelTones(6, 48000, 48000), &error), error);
    const QString monoPath = directory.filePath(QStringLiteral("mono.wav"));
    ToneFileSpec mono;
    mono.container = QStringLiteral("wav");
    mono.audioCodec = QStringLiteral("pcm_s16le");
    mono.withVideo = false;
    mono.channels = 1;
    mono.seconds = 3.0;
    require(writeToneFile(monoPath, mono, &error), error);

    AudioMix mix;
    mix.setLayout(SpeakerLayout::Surround712);
    mix.setLimiterCeiling(std::nullopt);
    AudioTrackMix strip;
    mix.setTrack(1, strip); // stereo: into the bed
    strip.mode = AudioTrackMode::Surround;
    mix.setTrack(4, strip); // the 5.1 file
    strip.spatial.edit(0, {0.25F, -0.5F, 1.0F, 0.1F}, false);
    strip.gain.edit(0, -6.0F);
    mix.setTrack(2, strip); // still, stereo
    SpatialTrack path3;
    path3.edit(0, {-1.0F, 1.0F, 0.0F, 0.2F}, true);
    path3.edit(12, {1.0F, 1.0F, 0.0F, 0.2F}, true);
    path3.edit(24, {1.0F, -1.0F, 0.5F, 0.0F}, true);
    strip.spatial = path3;
    mix.setTrack(3, strip); // moving, stereo
    mix.setTrack(5, strip); // moving, mono
    std::vector<AudioMixdownClip> clips;
    for (const int track : {1, 2, 3, 4, 5}) {
        AudioMixdownClip clip;
        clip.sourcePath = track == 4 ? bedPath : track == 5 ? monoPath : source;
        clip.trackId = track;
        clip.endSample = 96000;
        clips.push_back(clip);
    }
    AudioExportRequest request;
    request.plan = AudioMixPlan::build(clips, mix, FrameRate{24, 1}, 48000);
    request.totalSamples = 96000;
    request.format = {AudioExportCodec::Adm, 32, 44100, SpeakerLayout::Stereo}; // neither fits
    request.path = path;
    request.stems = true; // means nothing here
    request.trackNames = {{2, QStringLiteral("Still & <quiet>")}, {3, QStringLiteral("Moving")},
                          {5, QStringLiteral("Mono")}};
    const AudioExportJob::Result result = runJob(request);
    require(result.succeeded(), result.error);
    check(result.files.size() == 1 && Loudness::isValid(result.loudness.integrated),
          QStringLiteral("Not one file with a loudness."));

    const AdmFile adm = checkProfile(chunksOf(path, false), 2.0);
    const AudioExportRequest five = request;
    std::vector<QString> wanted;
    for (const char* label : {"RC_L", "RC_R", "RC_C", "RC_LFE", "RC_Lss", "RC_Rss", "RC_Lrs", "RC_Rrs", "RC_Lts",
                              "RC_Rts"}) {
        wanted.push_back(QLatin1String(label));
    }
    check(adm.bed == wanted, QStringLiteral("The bed has other speakers."));

    // Objects: every block stands where the track is, all the way.
    const SpatialTrack path2 = mix.track(2).spatial;
    struct Expected {
        const char* name;
        const SpatialTrack* path;
        ObjectPart part;
    };
    const Expected expected[] = {{"Still & <quiet> L", &path2, ObjectPart::Left},
                                 {"Still & <quiet> R", &path2, ObjectPart::Right},
                                 {"Moving L", &path3, ObjectPart::Left},
                                 {"Moving R", &path3, ObjectPart::Right},
                                 {"Mono", &path3, ObjectPart::Centre}};
    require(adm.objects.size() == std::size(expected), QStringLiteral("Not a pair per stereo track and one mono object."));
    for (std::size_t index = 0; index < adm.objects.size(); ++index) {
        const Expected& each = expected[index];
        const AdmObject& object = adm.objects[index];
        check(object.name == QLatin1String(each.name), QStringLiteral("Object %1 has a wrong name.").arg(index + 1));
        double worst = 0.0;
        for (const AdmBlock& block : object.blocks) {
            for (int step = 1; step < 8; ++step) { // past the ramp into the block
                const double seconds = block.start + 0.0053 + (block.length - 0.0053) * step / 8.0;
                const SpatialPosition at = objectPosition(each.path->at(seconds * 24.0), each.part).clamped();
                worst = std::max({worst, std::abs(block.x - at.x), std::abs(block.y - at.y),
                                  std::abs(block.z - at.z), std::abs(block.size - at.radius)});
            }
        }
        std::printf("%-18s %3zu blocks, at most %.3f beside its path\n", each.name, object.blocks.size(), worst);
        // In a grid of 11 ms a fast object moves further than a step.
        check(each.path == &path2 ? object.blocks.size() == 1 && worst < 1e-6 : worst < 0.06,
              QStringLiteral("%1 does not follow its track.").arg(QLatin1String(each.name)));
    }

    // The channels: with the LFE filter the objects are filtered before they
    // are placed, as whoever plays the file does it, which a fast one shows a
    // little.
    const double filtered = besideTheMix(request);
    mix.setLfeFilter(LfeFilter::Off);
    request.plan = AudioMixPlan::build(clips, mix, FrameRate{24, 1}, 48000);
    require(runJob(request).succeeded(), QStringLiteral("The ADM export fails."));
    const double plain = besideTheMix(request);
    std::printf("bed and objects rendered: %.1e beside the mix, with the LFE filter %.1e\n", plain, filtered);
    check(plain < 1e-6 && filtered < 2e-3, QStringLiteral("Bed and objects are not the mix."));

    // Every bed the profile has; the wide speakers of 9.x are still objects.
    for (const SpeakerLayout layout : speakerLayouts()) {
        AudioMix other;
        other.setLayout(layout);
        AudioMixdownClip clip;
        clip.sourcePath = source;
        clip.trackId = 1;
        clip.endSample = 4800;
        request.plan = AudioMixPlan::build({clip}, other, FrameRate{30000, 1001}, 48000);
        request.totalSamples = 4800;
        const AudioExportJob::Result one = runJob(request);
        require(one.succeeded(), one.error);
        const AdmFile read = checkProfile(chunksOf(path, false), 0.1);
        const bool wide = layout == SpeakerLayout::Surround90 || layout == SpeakerLayout::Surround91;
        check(read.objects.size() == (wide ? 2U : 0U) &&
                  read.bed.size() + read.objects.size() == static_cast<std::size_t>(speakerCount(layout)),
              QStringLiteral("%1: a wrong bed.").arg(QLatin1String(speakerLayoutInfo(layout).id)));
        if (wide) {
            const AdmBlock& left = read.objects[0].blocks[0];
            const AdmBlock& right = read.objects[1].blocks[0];
            check(left.x == -1.0 && left.y > 0.4 && left.y < 0.8 && right.x == 1.0 && right.y == left.y,
                  QStringLiteral("The wide speakers stand elsewhere."));
        }
    }

    // More objects than the profile has: refused, and nothing is written.
    AudioMix many;
    many.setLayout(SpeakerLayout::Surround712);
    clips.clear();
    strip = AudioTrackMix();
    strip.mode = AudioTrackMode::Surround;
    for (int track = 1; track <= 60; ++track) {
        many.setTrack(track, strip);
        AudioMixdownClip clip;
        clip.sourcePath = source;
        clip.trackId = track;
        clip.endSample = 480;
        clips.push_back(clip);
    }
    request.plan = AudioMixPlan::build(clips, many, FrameRate{24, 1}, 48000);
    request.totalSamples = 480;
    request.path = directory.filePath(QStringLiteral("many.wav"));
    const AudioExportJob::Result refused = runJob(request);
    check(!refused.succeeded() && !refused.error.isEmpty() && !QFileInfo::exists(request.path),
          QStringLiteral("120 objects are not refused."));

    // Beyond 4 GB it is a BW64.
    const AdmDocument document(five.plan, {{1, ObjectPart::Left}, {1, ObjectPart::Right}}, {}, 24);
    PcmFileWriter writer;
    writer.setRiffLimitForTesting(1000);
    const QString large = directory.filePath(QStringLiteral("bw64.wav"));
    const std::vector<float> silence(12 * 100);
    require(writer.openAdm(large, {AudioExportCodec::Adm, 24, 48000, SpeakerLayout::Surround712}, document, &error) &&
                writer.write(silence.data(), 100, &error) && writer.finish(Loudness(), &error), error);
    const ChunkFile bw64 = chunksOf(large, false);
    check(bw64.form == "BW64" && bw64.find("axml") && bw64.chunks.back().id == "axml",
          QStringLiteral("The BW64 file is wrong."));
}

// chna names the speakers of a WAV the mask cannot: ours, in any order, and
// only when every channel is a speaker.
void testSpeakerNames(const QDir& directory) {
    std::printf("== channel names in chna\n");
    const QString path = directory.filePath(QStringLiteral("names.wav"));
    struct Read {
        std::vector<int> maskBits;
        std::vector<float> samples;
    };
    const auto read = [&](const QString& file, int frames) {
        AudioSourceReader reader;
        require(reader.open(file, 48000, AudioSourceReader::ChannelMode::Native), reader.error());
        const SourceChannels& channels = reader.channels();
        Read result{{channels.maskBits.begin(), channels.maskBits.begin() + channels.count},
                    std::vector<float>(static_cast<std::size_t>(frames * channels.count))};
        reader.read(result.samples.data(), frames);
        return result;
    };
    const auto near = [](const std::vector<float>& a, const std::vector<float>& b) {
        double worst = a.size() == b.size() ? 0.0 : 1.0;
        for (std::size_t index = 0; index < std::min(a.size(), b.size()); ++index) {
            worst = std::max(worst, static_cast<double>(std::abs(a[index] - b[index])));
        }
        return worst < 1e-5;
    };
    for (const SpeakerLayout layout : {SpeakerLayout::Surround90, SpeakerLayout::Surround91}) {
        const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
        const std::vector<float> samples = channelTones(info.channels, 48000, 4800);
        QString error;
        require(writeFile(path, {AudioExportCodec::Wav, 24, 48000, layout}, samples, &error), error);
        std::vector<int> own;
        for (int channel = 0; channel < info.channels; ++channel) {
            own.push_back(info.speakers[static_cast<std::size_t>(channel)].maskBit);
        }
        const Read plain = read(path, 4800);
        check(plain.maskBits == own && near(plain.samples, samples),
              QStringLiteral("9.x: the channels come back as others."));
        const ChunkFile file = chunksOf(path, false);
        const QByteArray chna = file.content("chna");
        check(chna.size() == 4 + 40 * info.channels && chna.mid(4 + 14, 14) == "AT_00010001_01" &&
                  chna.mid(4 + 40 * (info.channels - 2) + 14, 14) == "AT_00010018_01" &&
                  chna.mid(4 + 40 * (info.channels - 1) + 14, 14) == "AT_00010019_01" &&
                  admOf(file.content("axml")).all("audioPackFormat").size() == 1,
              QStringLiteral("9.x: chna does not name the wide speakers."));

        // Two names swapped in the file: the reader follows them.
        QFile raw(path);
        require(raw.open(QIODevice::ReadWrite), QStringLiteral("names.wav"));
        QByteArray bytes = raw.readAll();
        const qsizetype first = bytes.indexOf("AT_00010018_01");
        const qsizetype second = bytes.indexOf("AT_00010019_01");
        bytes.replace(first, 14, "AT_00010019_01");
        bytes.replace(second, 14, "AT_00010018_01");
        raw.seek(0);
        raw.write(bytes);
        raw.close();
        std::vector<float> swapped = samples;
        for (std::size_t end = static_cast<std::size_t>(info.channels); end <= swapped.size();
             end += static_cast<std::size_t>(info.channels)) {
            std::swap(swapped[end - 1], swapped[end - 2]);
        }
        check(near(read(path, 4800).samples, swapped), QStringLiteral("9.x: the reader ignores chna."));
        // A name twice is no layout: read as without chna.
        bytes.replace(first, 14, "AT_00010018_01");
        require(raw.open(QIODevice::ReadWrite), QStringLiteral("names.wav"));
        raw.write(bytes);
        raw.close();
        check(near(read(path, 4800).samples, samples), QStringLiteral("9.x: a broken chna is believed."));
    }

    // The bed of an Atmos master comes back speaker by speaker, although the
    // file has the sides before the rear.
    const QString source = directory.filePath(QStringLiteral("names-bed.wav"));
    const std::vector<float> samples = channelTones(10, 48000, 4800);
    QString error;
    require(writeFile(source, {AudioExportCodec::Wav, 32, 48000, SpeakerLayout::Surround712}, samples, &error), error);
    AudioMix mix;
    mix.setLayout(SpeakerLayout::Surround712);
    mix.setLfeFilter(LfeFilter::Off);
    mix.setLimiterCeiling(std::nullopt);
    AudioTrackMix strip;
    strip.mode = AudioTrackMode::Surround;
    mix.setTrack(1, strip);
    AudioMixdownClip clip;
    clip.sourcePath = source;
    clip.trackId = 1;
    clip.endSample = 4800;
    AudioExportRequest request;
    request.plan = AudioMixPlan::build({clip}, mix, FrameRate{24, 1}, 48000);
    request.totalSamples = 4800;
    request.format = {AudioExportCodec::Adm, 24, 48000, SpeakerLayout::Surround712};
    request.path = path;
    const AudioExportJob::Result result = runJob(request);
    require(result.succeeded(), result.error);
    check(near(read(path, 4800).samples, samples), QStringLiteral("The bed of an ADM file comes back as another."));
}

void testAborts(const QDir& directory, const QString& source) {
    std::printf("== cancel and failures\n");
    QDir target(directory.filePath(QStringLiteral("aborts")));
    require(target.mkpath(QStringLiteral(".")), QStringLiteral("No target directory."));
    const QString path = target.filePath(QStringLiteral("mix.wav"));
    QFile existing(path);
    require(existing.open(QIODevice::WriteOnly) && existing.write("keep me") == 7,
            QStringLiteral("No existing file."));
    existing.close();
    const auto untouched = [&](const char* what) {
        QFile file(path);
        check(file.open(QIODevice::ReadOnly) && file.readAll() == "keep me" &&
                  target.entryList(QDir::Files).size() == 1,
              QStringLiteral("%1 changed the files: %2").arg(QLatin1String(what),
                  target.entryList(QDir::Files).join(QStringLiteral(", "))));
    };
    const AudioExportFormat wav{AudioExportCodec::Wav, 24, 48000, SpeakerLayout::Surround51};
    {
        AudioExportRequest request = makeRequest(source, path, SpeakerLayout::Surround51, wav, 3600.0);
        request.stems = true;
        AudioExportJob job(std::move(request));
        while (job.progress() <= 0.0 && !job.isFinished()) {
            QThread::msleep(1);
        }
        QElapsedTimer timer;
        timer.start();
        job.cancel();
        while (!job.isFinished()) {
            QThread::msleep(1);
        }
        std::printf("cancelled after %lld ms\n", static_cast<long long>(timer.elapsed()));
        check(job.result().cancelled && !job.result().succeeded() && timer.elapsed() < 1000,
              QStringLiteral("The export did not stop."));
    }
    untouched("A cancelled export");
    {
        // The destructor alone ends a running export as well.
        AudioExportJob job(makeRequest(source, path, SpeakerLayout::Surround51, wav, 3600.0));
    }
    untouched("A destroyed export");
    const auto fails = [&](const AudioExportRequest& request, const char* what) {
        const AudioExportJob::Result result = runJob(request);
        check(!result.error.isEmpty() && !result.succeeded() && result.files.isEmpty(),
              QStringLiteral("%1 was not reported.").arg(QLatin1String(what)));
        untouched(what);
    };
    fails(makeRequest(target.filePath(QStringLiteral("none.wav")), path, SpeakerLayout::Surround51, wav, 1.0),
          "A missing source");
    fails(makeRequest(source, path, SpeakerLayout::Surround51, wav, 0.0), "An empty timeline");
    fails(makeRequest(source, target.filePath(QStringLiteral("no/such/mix.wav")),
                      SpeakerLayout::Surround51, wav, 1.0), "A missing directory");
    fails(makeRequest(source, path, SpeakerLayout::Surround712,
                      {AudioExportCodec::Aiff, 32, 96000, SpeakerLayout::Surround712}, 3600.0),
          "An AIFF file beyond 4 GB");
    fails(makeRequest(source, path, SpeakerLayout::Stereo, wav, 1.0), "A layout the mix does not have");
    // Now it may be replaced.
    const AudioExportJob::Result done = runJob(makeRequest(source, path, SpeakerLayout::Surround51, wav, 1.0));
    check(done.succeeded() && probeAudio(path).channels == 6,
          QStringLiteral("An existing file was not replaced: ") + done.error);
}

void testSpeed(const QDir& directory, const QString& source) {
    std::printf("== speed\n");
    AudioExportRequest request =
        makeRequest(source, directory.filePath(QStringLiteral("speed.wav")), SpeakerLayout::Surround712,
                    {AudioExportCodec::Wav, 24, 48000, SpeakerLayout::Surround712}, 120.0);
    request.stems = true;
    QElapsedTimer timer;
    timer.start();
    const AudioExportJob::Result result = runJob(std::move(request));
    const double seconds = timer.nsecsElapsed() / 1e9;
    std::printf("2 min 7.1.2 with 2 stems in %.2f s: %.0f times real time\n", seconds, 120.0 / seconds);
    check(result.succeeded() && seconds < 30.0, QStringLiteral("The export is slow: ") + result.error);
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    QTemporaryDir temporary;
    require(temporary.isValid(), QStringLiteral("No temporary directory."));
    const QDir directory(temporary.path());
    const QString source = directory.filePath(QStringLiteral("source.wav"));
    ToneFileSpec tone;
    tone.container = QStringLiteral("wav");
    tone.audioCodec = QStringLiteral("pcm_s16le");
    tone.withVideo = false;
    tone.seconds = 125.0;
    QString error;
    require(writeToneFile(source, tone, &error), error);
    testRules();
    testFormats(directory);
    testHeaders(directory);
    testJobs(directory, source);
    testSameNames(directory, source);
    testBeds(directory);
    testAdm(directory, source);
    testSpeakerNames(directory);
    testAborts(directory, source);
    testSpeed(directory, source);
    return finish("audio_export_tests");
}
