#pragma once

#include <QFileInfo>
#include <QString>
#include <QStringList>

// The endings of films and sounds; all other media are pictures
// (StillImageReader::extensions, ImageSequence::handles).
namespace MediaKind {

inline const QStringList& films() {
    static const QStringList list{QStringLiteral("mp4"), QStringLiteral("mov"), QStringLiteral("m4v"), QStringLiteral("mkv"),
                                  QStringLiteral("avi"), QStringLiteral("webm"), QStringLiteral("wmv"), QStringLiteral("mpg"),
                                  QStringLiteral("mpeg"), QStringLiteral("mxf"), QStringLiteral("mts"), QStringLiteral("m2ts")};
    return list;
}
inline const QStringList& sounds() {
    static const QStringList list{QStringLiteral("wav"), QStringLiteral("mp3"), QStringLiteral("m4a"), QStringLiteral("aac"),
                                  QStringLiteral("flac"), QStringLiteral("ogg"), QStringLiteral("opus"), QStringLiteral("wma"),
                                  QStringLiteral("aif"), QStringLiteral("aiff"), QStringLiteral("bwf")};
    return list;
}
inline bool isFilm(const QString& path) { return films().contains(QFileInfo(path).suffix(), Qt::CaseInsensitive); }
inline bool isSound(const QString& path) { return sounds().contains(QFileInfo(path).suffix(), Qt::CaseInsensitive); }

} // namespace MediaKind
