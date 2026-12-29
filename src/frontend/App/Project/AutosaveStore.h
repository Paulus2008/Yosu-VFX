#pragma once

#include "ProjectDocument.h"

#include <QDateTime>
#include <QLockFile>
#include <QString>

#include <memory>
#include <vector>

// The files of the autosave, in a folder of the user:
//
//   versions/<project>/<time>.yosuvfx   the last KeptVersions of a project
//   sessions/<id>.json + .lock          one per running program: which project
//                                       has edits that are not saved, and the
//                                       version that holds them
//
// A session whose program ended without end() can be recovered: its lock is
// free but its file is still there. One thread at a time; the static functions
// from any.
class AutosaveStore final {
public:
    static constexpr int KeptVersions = 50;
    static constexpr qint64 KeptBytes = 256LL << 20; // of one project

    struct Version {
        QString path;
        QDateTime time;
        qint64 bytes = 0;
    };
    struct Recoverable {
        QString session; // its file
        QString project; // where the user saved it, empty: never
        Version version;
    };

    explicit AutosaveStore(const QString& root);
    AutosaveStore(const AutosaveStore&) = delete;
    AutosaveStore& operator=(const AutosaveStore&) = delete;

    static QString defaultRoot();

    // One more version of the project with edits not saved at `project`.
    bool write(const ProjectDocument& document, const QString& project, QString* error);
    // The edits are saved or given up. A project that was never saved leaves
    // no versions behind.
    void settle();

    // Newest first.
    static std::vector<Version> versions(const QString& root, const QString& project);
    // Left by programs that crashed, newest first.
    static std::vector<Recoverable> recoverable(const QString& root);
    static void forget(const Recoverable& session);

private:
    QString folderOf(const QString& project) const;

    QString root_;
    QString session_;
    QLockFile lock_;
    QString unsaved_; // folder of versions of a project without a file
};
