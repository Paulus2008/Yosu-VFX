#pragma once

#include "AutosaveStore.h"
#include "ProjectSnapshot.h"

#include <QObject>
#include <QTimer>

#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

// Saves the edits of the project beside the user's file while they work. The
// window says when something changed; the interval later its state is copied
// (ProjectSnapshot) and a thread of its own turns the copy into a file. The
// interface never waits for the drive: while a file is being written only the
// newest state waits for its turn.
class Autosave final : public QObject {
public:
    struct Host {
        std::function<ProjectSnapshot()> snapshot;
        std::function<QString()> project; // its file, empty: none yet
        std::function<bool()> busy;       // in the middle of a drag: later
        std::function<void(const QString& error)> failed;
    };

    Autosave(const QString& root, Host host, QObject* parent = nullptr);
    // A normal end: what waits is written, then the session is closed.
    ~Autosave() override;

    const QString& root() const noexcept { return root_; }
    void setMinutes(int minutes); // 0: off
    void setIntervalMs(int milliseconds); // tests

    void changed(); // the project was edited
    void settled(); // saved, or given up for another one
    void saveNow();
    // Waits for the thread. Tests.
    void finish();

private:
    struct Job {
        ProjectSnapshot state;
        QString project;
    };
    void run();

    QString root_;
    Host host_;
    QTimer timer_;
    AutosaveStore store_; // of the thread
    std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::optional<Job> next_;
    bool settle_ = false; // before next_
    bool working_ = false;
    bool ending_ = false;
    std::thread thread_; // last: everything it uses exists
};
