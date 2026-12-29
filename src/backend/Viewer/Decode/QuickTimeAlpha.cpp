#include "QuickTimeAlpha.h"

#include <QFile>
#include <QtEndian>

namespace {

struct Atom {
    qint64 begin = 0; // of its content
    qint64 end = 0;
};

// The first atom `type` in [begin, end). Only headers are read, never the
// media data between them.
std::optional<Atom> findAtom(QFile& file, qint64 begin, qint64 end, const char* type) {
    constexpr int MaximumAtoms = 4096; // of a damaged file
    for (int i = 0; i < MaximumAtoms && begin + 8 <= end; ++i) {
        if (!file.seek(begin)) {
            return std::nullopt;
        }
        const QByteArray header = file.read(16);
        if (header.size() < 8) {
            return std::nullopt;
        }
        qint64 size = qFromBigEndian<quint32>(header.constData());
        qint64 headerSize = 8;
        if (size == 1 && header.size() == 16) {
            size = static_cast<qint64>(qFromBigEndian<quint64>(header.constData() + 8));
            headerSize = 16;
        } else if (size == 0) {
            size = end - begin; // up to the end of the file
        }
        if (size < headerSize || size > end - begin) {
            return std::nullopt;
        }
        if (header.sliced(4, 4) == type) {
            return Atom{begin + headerSize, begin + size};
        }
        begin += size;
    }
    return std::nullopt;
}

} // namespace

std::optional<QuickTimeAlpha> readQuickTimeAlpha(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    const std::optional<Atom> movie = findAtom(file, 0, file.size(), "moov");
    if (!movie) {
        return std::nullopt;
    }
    std::optional<Atom> track = findAtom(file, movie->begin, movie->end, "trak");
    for (; track; track = findAtom(file, track->end, movie->end, "trak")) {
        std::optional<Atom> atom = track;
        for (const char* type : {"mdia", "minf", "vmhd"}) {
            atom = atom ? findAtom(file, atom->begin, atom->end, type) : std::nullopt;
        }
        if (!atom) {
            continue; // audio, time code
        }
        // Version and flags, then the mode (QuickTime File Format, "Graphics modes").
        if (!file.seek(atom->begin + 4)) {
            return std::nullopt;
        }
        const QByteArray mode = file.read(2);
        switch (mode.size() == 2 ? qFromBigEndian<quint16>(mode.constData()) : 0) {
        case 0x100: // straight alpha
        case 0x104: // straight alpha blend
            return QuickTimeAlpha::Straight;
        case 0x101: // premultiplied with white
        case 0x102: // premultiplied with black
            return QuickTimeAlpha::Premultiplied;
        default:
            return std::nullopt;
        }
    }
    return std::nullopt;
}
