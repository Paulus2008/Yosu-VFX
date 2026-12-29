#pragma once

#include <QJsonObject>
#include <QString>

// What tells a file from another one of the same name: saved with the project,
// so a file that has moved is found again and a wrong one is not taken for it
// (MediaSearch). Zero or empty: not known.
struct MediaIdentity {
    qint64 bytes = 0;  // of the file; 0 for a sequence
    qint64 frames = 0; // of the picture; milliseconds of a sound
    QString timecode;  // of the first frame, as the file states it
    QString reel;

    QJsonObject toJson() const {
        QJsonObject object;
        if (bytes > 0) {
            object.insert(QStringLiteral("bytes"), static_cast<double>(bytes));
        }
        if (frames > 0) {
            object.insert(QStringLiteral("frames"), static_cast<double>(frames));
        }
        if (!timecode.isEmpty()) {
            object.insert(QStringLiteral("timecode"), timecode);
        }
        if (!reel.isEmpty()) {
            object.insert(QStringLiteral("reel"), reel);
        }
        return object;
    }
    static MediaIdentity fromJson(const QJsonObject& object) {
        return {static_cast<qint64>(object.value(QStringLiteral("bytes")).toDouble()),
                static_cast<qint64>(object.value(QStringLiteral("frames")).toDouble()),
                object.value(QStringLiteral("timecode")).toString(), object.value(QStringLiteral("reel")).toString()};
    }
    bool operator==(const MediaIdentity& o) const {
        return bytes == o.bytes && frames == o.frames && timecode == o.timecode && reel == o.reel;
    }
};
