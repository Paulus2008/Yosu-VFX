#pragma once

#include "MediaIdentity.h"

#include <QHash>
#include <QString>

#include <QStringList>

#include <atomic>
#include <vector>

struct MissingMedia {
    QString path; // MediaAddress: a file or a sequence
    QString type; // as in ProjectMediaEntry
    MediaIdentity identity;
};

// Where missing files are now. A file is found by its name; of several with
// that name the one that is the file of the project (size, else length and
// timecode), then the one whose folders are named like the old ones. Without
// the name it is found by its size, if length and timecode agree.
// Any thread: a slow drive belongs into a BackgroundTask.
namespace MediaSearch {

struct Found {
    QHash<QString, QString> names; // missing address -> address now
    QStringList different;         // missing; only another file of that name is there
    int files = 0;                 // looked at
};

// `files`: looked at so far, for a display.
Found inFolder(const std::vector<MissingMedia>& missing, const QString& folder, const std::atomic<bool>& cancelled,
               std::atomic<int>* files = nullptr);
// One was located by hand: the others that moved the same way.
Found movedAlike(const std::vector<MissingMedia>& missing, const QString& from, const QString& to, const std::atomic<bool>& cancelled);

} // namespace MediaSearch
