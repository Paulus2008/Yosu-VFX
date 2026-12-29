#include "AudioExportJob.h"

#include "backend/Audio/Stream/OfflineMix.h"
#include "backend/Export/Audio/AdmDocument.h"
#include "backend/Export/Audio/LoudnessNormalizer.h"
#include "backend/Export/Encode/PcmFileWriter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace {

// A file that gets its name when it is complete.
struct PendingFile {
    PendingFile(QString target, std::unique_ptr<AudioFileEncoder> writer)
        : path(std::move(target)), partPath(path + QStringLiteral(".part")),
          encoder(std::move(writer)) {}
    ~PendingFile() {
        encoder.reset(); // closes the file
        if (!committed) {
            QFile::remove(partPath);
        }
    }
    bool commit(QString* error) {
        if (QFile::exists(path) && !QFile::remove(path)) {
            *error = QObject::tr("%1 is in use and cannot be replaced.").arg(path);
            return false;
        }
        committed = QFile::rename(partPath, path);
        if (!committed) {
            *error = QObject::tr("Could not write %1.").arg(path);
        }
        return committed;
    }

    QString path;
    QString partPath;
    std::unique_ptr<AudioFileEncoder> encoder;
    bool committed = false;
};

} // namespace

AudioExportJob::AudioExportJob(AudioExportRequest request)
    : request_(std::move(request)), thread_([this] {
          run();
          finished_.store(true, std::memory_order_release);
      }) {}

AudioExportJob::~AudioExportJob() {
    cancel();
    thread_.join();
}

double AudioExportJob::progress() const noexcept {
    if (request_.totalSamples <= 0) {
        return 0.0;
    }
    const double written = static_cast<double>(writtenSamples_.load(std::memory_order_relaxed)) /
                           static_cast<double>(request_.totalSamples);
    return request_.targetLufs ? 0.5 * (measured_.load(std::memory_order_relaxed) + written) : written;
}

QString AudioExportJob::stemPath(const QString& path, const QString& trackName) {
    static const QRegularExpression reserved(QStringLiteral("[<>:\"/\\\\|?*\\x00-\\x1f]"));
    QString name = trackName;
    name.replace(reserved, QStringLiteral("_"));
    const QFileInfo info(path);
    return info.dir().filePath(QStringLiteral("%1 - %2.%3")
                                   .arg(info.completeBaseName(), name, info.suffix()));
}

void AudioExportJob::run() {
    AudioExportFormat format = request_.format.normalized();
    const bool adm = format.codec == AudioExportCodec::Adm;
    if (adm) {
        format.layout = request_.plan.layout;
    }
    QString* const error = &result_.error;
    if (request_.totalSamples <= 0) {
        *error = QObject::tr("There is nothing on the timeline to export.");
        return;
    }
    if (request_.plan.sampleRate != format.sampleRate ||
        (format.layout != request_.plan.layout && format.layout != SpeakerLayout::Stereo)) {
        *error = QObject::tr("The mix does not fit the export format.");
        return;
    }
    if (!PcmFileWriter::fits(format, request_.totalSamples)) {
        *error = QObject::tr("AIFF files end at 4 GB; use WAV for a mix of this length.");
        return;
    }
    const OfflineMix::Form form = adm ? OfflineMix::Form::Objects : OfflineMix::Form::Mix;
    AudioMixPlan plan = request_.plan;
    float trim = 1.0F;
    if (request_.targetLufs) {
        LoudnessNormalizer::prepare(plan);
        const std::optional<float> found = LoudnessNormalizer::trimFor(
            plan, format.layout, form, request_.totalSamples, *request_.targetLufs,
            [this](double progress) {
                measured_.store(progress, std::memory_order_relaxed);
                return !cancelled_.load(std::memory_order_relaxed);
            },
            error);
        if (!found) {
            result_.cancelled = error->isEmpty();
            return;
        }
        measured_.store(1.0, std::memory_order_relaxed);
        trim = *found;
    }
    OfflineMix mix(std::move(plan), format.layout, form);
    mix.setTrim(trim);
    if (!mix.checkSources(error)) {
        return;
    }
    const int channels = mix.outputChannels();
    const AdmDocument document(mix.plan(), mix.objects(), request_.trackNames, format.bitDepth);
    if (adm && (document.channels() > AdmDocument::MaximumChannels ||
                document.objects() > AdmDocument::MaximumObjects)) {
        *error = QObject::tr("An ADM file holds at most %1 objects and %2 channels.")
                     .arg(AdmDocument::MaximumObjects).arg(AdmDocument::MaximumChannels);
        return;
    }
    // The mix, then one file per audible track in the order of its plan.
    std::vector<std::unique_ptr<PendingFile>> files;
    const bool writeStems = request_.stems && !adm;
    if (adm) {
        auto writer = std::make_unique<PcmFileWriter>();
        PcmFileWriter* const file = writer.get();
        files.push_back(std::make_unique<PendingFile>(request_.path, std::move(writer)));
        if (!file->openAdm(files.back()->partPath, format, document, error)) {
            return;
        }
    } else {
        files.push_back(std::make_unique<PendingFile>(request_.path, AudioFileEncoder::create(format.codec)));
    }
    if (writeStems) {
        for (const AudioMixdownTrack& track : mix.plan().tracks) {
            const auto name = request_.trackNames.find(track.trackId);
            const QString label = name != request_.trackNames.end() ? name->second : QObject::tr("Track %1").arg(track.trackId);
            // Tracks may have the same name; their files must not.
            QString path = stemPath(request_.path, label);
            for (int next = 2; std::any_of(files.begin(), files.end(), [&path](const auto& file) {
                     return file->path.compare(path, Qt::CaseInsensitive) == 0;
                 }); ++next) {
                path = stemPath(request_.path, QStringLiteral("%1 (%2)").arg(label).arg(next));
            }
            files.push_back(std::make_unique<PendingFile>(path, AudioFileEncoder::create(format.codec)));
        }
    }
    for (const auto& file : files) {
        if (!adm && !file->encoder->open(file->partPath, format, error)) {
            return;
        }
    }
    std::vector<float> block(static_cast<std::size_t>(OfflineMix::BlockFrames) *
                             static_cast<std::size_t>(channels));
    int frames = 0;
    bool stemsWritten = true;
    OfflineMix::StemSink stems;
    // Every stem says its own loudness, not that of the mix.
    std::vector<LoudnessMeter> stemMeters;
    std::vector<float> planar;
    if (writeStems) {
        stemMeters.resize(mix.plan().tracks.size());
        for (LoudnessMeter& meter : stemMeters) {
            meter.configure(format.layout, format.sampleRate);
        }
        planar.resize(block.size());
        stems = [&](std::size_t track, const float* samples) {
            for (int channel = 0; channel < channels; ++channel) {
                for (int frame = 0; frame < frames; ++frame) {
                    planar[static_cast<std::size_t>(channel * OfflineMix::BlockFrames + frame)] =
                        samples[frame * channels + channel];
                }
            }
            stemMeters[track].process({planar.data(), channels, OfflineMix::BlockFrames}, frames);
            stemsWritten = stemsWritten && files[track + 1]->encoder->write(samples, frames, error);
        };
    }
    for (qint64 sample = 0; sample < request_.totalSamples; sample += frames) {
        if (cancelled_.load(std::memory_order_relaxed)) {
            result_.cancelled = true;
            return;
        }
        frames = static_cast<int>(
            std::min<qint64>(OfflineMix::BlockFrames, request_.totalSamples - sample));
        if (!mix.render(sample, frames, block.data(), stems)) {
            *error = mix.error();
            return;
        }
        if (!stemsWritten || !files.front()->encoder->write(block.data(), frames, error)) {
            return;
        }
        for (int index = 0; index < frames * channels; ++index) {
            result_.peak = std::max(result_.peak, std::abs(block[static_cast<std::size_t>(index)]));
        }
        writtenSamples_.store(sample + frames, std::memory_order_relaxed);
    }
    result_.loudness = mix.loudness();
    for (std::size_t index = 0; index < files.size(); ++index) {
        const Loudness loudness = index == 0 ? result_.loudness : stemMeters[index - 1].result();
        if (!files[index]->encoder->finish(loudness, error)) {
            return;
        }
    }
    for (const auto& file : files) {
        if (!file->commit(error)) {
            return;
        }
        result_.files.append(file->path);
    }
}
