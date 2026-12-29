// Writes the sounds and the music of the catalogue into a directory, as FLAC:
//   ninja make_sound_library && make_sound_library resources/audio/library [part of a name]

#include "backend/Audio/Library/MusicSynthesis.h"
#include "backend/Audio/Library/SoundSynthesis.h"
#include "backend/Export/Encode/AudioFileEncoder.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace {

QString write(const QDir& directory, const CatalogSound& sound, const std::vector<float>& samples) {
    const QString path = directory.filePath(QLatin1String(sound.file) + QStringLiteral(".flac"));
    QDir().mkpath(QFileInfo(path).path());
    QFile::remove(path);
    AudioExportFormat format;
    format.codec = AudioExportCodec::Flac;
    format.bitDepth = libraryBits(sound);
    format.sampleRate = SynthesisRate;
    format.layout = SpeakerLayout::Stereo;
    QString error;
    const std::unique_ptr<AudioFileEncoder> file = AudioFileEncoder::create(format.codec);
    const bool done = file && file->open(path, format, &error) && file->write(samples.data(), static_cast<qint64>(samples.size()) / 2, &error) &&
                      file->finish(Loudness{}, &error);
    return done ? QString() : path + QStringLiteral(": ") + error;
}

QString make(const QDir& directory, std::size_t index) {
    const CatalogSound& sound = SoundCatalog[index];
    if (!isMusic(sound.group)) {
        return write(directory, sound, synthesiseSound(index));
    }
    const auto parts = synthesiseTrack(index);
    QString error;
    for (std::size_t part = 0; part < parts.size() && error.isEmpty(); ++part) {
        error = write(directory, SoundCatalog[index + part], parts[part]);
    }
    return error;
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc < 2 || argc > 3 || !QDir(QString::fromLocal8Bit(argv[1])).exists()) {
        std::fprintf(stderr, "usage: make_sound_library <directory> [part of a file name]\n");
        return 2;
    }
    const QDir directory(QString::fromLocal8Bit(argv[1]));
    std::vector<std::size_t> work;
    for (std::size_t index = 0; index < SoundCatalog.size(); ++index) { // the stems are written with their mix
        if (SoundCatalog[index].part == MusicPart::Mix && (argc < 3 || QByteArray(SoundCatalog[index].file).contains(argv[2]))) {
            work.push_back(index);
        }
    }
    // The long ones first, so that the last thread does not begin one at the end.
    std::sort(work.begin(), work.end(), [](std::size_t a, std::size_t b) {
        const auto cost = [](std::size_t index) { return SoundCatalog[index].seconds * (isMusic(SoundCatalog[index].group) ? 100.0F : 1.0F); };
        return cost(a) > cost(b);
    });
    std::atomic<std::size_t> next{0};
    std::atomic<int> failed{0};
    std::vector<std::thread> threads;
    for (unsigned thread = 0; thread < std::max(2U, std::thread::hardware_concurrency() - 2U); ++thread) {
        threads.emplace_back([&] {
            for (std::size_t at = next++; at < work.size(); at = next++) {
                const auto begun = std::chrono::steady_clock::now();
                const QString error = make(directory, work[at]);
                const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count();
                std::printf("%6.1f s  %s\n", seconds, error.isEmpty() ? SoundCatalog[work[at]].file : qPrintable(error));
                failed += error.isEmpty() ? 0 : 1;
            }
        });
    }
    for (std::thread& each : threads) {
        each.join();
    }
    std::printf("%zu written, %d failed\n", work.size(), failed.load());
    return failed > 0 ? 1 : 0;
}
