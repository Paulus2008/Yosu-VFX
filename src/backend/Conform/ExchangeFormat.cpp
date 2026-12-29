#include "ExchangeFormat.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <algorithm>

namespace {

constexpr qint64 LargestFile = 512LL * 1024 * 1024;

QString tr(const char* text) { return QCoreApplication::translate("Conform", text); }

bool save(const QString& path, const QByteArray& data, QString* error, QStringList* written) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        *error = tr("%1 cannot be written: %2").arg(QFileInfo(path).fileName(), file.errorString());
        return false;
    }
    if (written) {
        written->append(path);
    }
    return true;
}

} // namespace

namespace ExchangeFormat {

const std::vector<Description>& all() {
    static const std::vector<Description> formats{{Kind::Otio, "OpenTimelineIO (*.otio)", "otio"},
                                                  {Kind::FcpXml, "Final Cut Pro XML (*.fcpxml *.xml)", "fcpxml"},
                                                  {Kind::Aaf, "AAF - Avid, Pro Tools (*.aaf)", "aaf"},
                                                  {Kind::Edl, "EDL - CMX 3600 (*.edl)", "edl"}};
    return formats;
}

std::optional<Kind> kindOf(const QString& path) {
    const QString ending = QFileInfo(path).suffix().toLower();
    if (ending == QLatin1String("xml")) {
        return Kind::FcpXml;
    }
    for (const Description& each : all()) {
        if (ending == QLatin1String(each.ending)) {
            return each.kind;
        }
    }
    return std::nullopt;
}

std::optional<ExchangeTimeline> read(const QString& path, const FrameRate& rate, QString* error) {
    const std::optional<Kind> kind = kindOf(path);
    QFile file(path);
    if (!kind) {
        *error = tr("%1 is none of the known formats.").arg(QFileInfo(path).fileName());
        return std::nullopt;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        *error = file.errorString();
        return std::nullopt;
    }
    if (file.size() > LargestFile) {
        *error = tr("The file is too large.");
        return std::nullopt;
    }
    // Mapped where that works: the text is not copied before it is parsed.
    const uchar* mapped = file.size() > 0 ? file.map(0, file.size()) : nullptr;
    const QByteArray data = mapped ? QByteArray::fromRawData(reinterpret_cast<const char*>(mapped), file.size()) : file.readAll();
    std::optional<ExchangeTimeline> result;
    switch (*kind) {
    case Kind::Otio: result = readOtio(data, error); break;
    case Kind::FcpXml: result = readFcpXml(data, error); break;
    case Kind::Edl: result = readEdl(data, rate, error); break;
    case Kind::Aaf: result = readAaf(data, error); break;
    }
    if (result) {
        result->tidy();
        if (result->name.isEmpty()) {
            result->name = QFileInfo(path).completeBaseName();
        }
    }
    return result;
}

bool write(ExchangeTimeline& timeline, const QString& path, QString* error, QStringList* written) {
    const std::optional<Kind> kind = kindOf(path);
    if (!kind) {
        *error = tr("%1 is none of the known formats.").arg(QFileInfo(path).fileName());
        return false;
    }
    switch (*kind) {
    case Kind::Otio: return save(path, writeOtio(timeline), error, written);
    case Kind::FcpXml: return save(path, writeFcpXml(timeline), error, written);
    case Kind::Aaf: return save(path, writeAaf(timeline), error, written);
    case Kind::Edl: break;
    }
    // From the bottom: V1 has the sound and the plain name.
    std::vector<int> pictures;
    for (int track = static_cast<int>(timeline.tracks.size()) - 1; track >= 0; --track) {
        if (!timeline.tracks[static_cast<std::size_t>(track)].audio &&
            std::any_of(timeline.clips.begin(), timeline.clips.end(), [track](const ExchangeClip& clip) { return clip.track == track; })) {
            pictures.push_back(track);
        }
    }
    if (pictures.empty()) {
        pictures.push_back(-1);
    }
    const QFileInfo info(path);
    for (std::size_t index = 0; index < pictures.size(); ++index) {
        const QString name = index == 0 ? path : info.path() + QLatin1Char('/') + info.completeBaseName() + QStringLiteral(".V%1.edl").arg(index + 1);
        ExchangeTimeline part = timeline;
        if (index > 0) { // the sound is in the first one
            part.clips.erase(std::remove_if(part.clips.begin(), part.clips.end(),
                                            [&part](const ExchangeClip& clip) { return part.tracks[static_cast<std::size_t>(clip.track)].audio; }),
                             part.clips.end());
        }
        if (!save(name, writeEdl(part, pictures[index]), error, written)) {
            return false;
        }
        for (const QString& note : part.notes) {
            timeline.note(note);
        }
    }
    if (pictures.size() > 1) {
        timeline.note(tr("An EDL holds one video track: each further track has a file of its own."));
    }
    return true;
}

} // namespace ExchangeFormat
