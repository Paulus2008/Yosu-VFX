#pragma once

#include <QMetaObject>
#include <QObject>

#include <atomic>
#include <functional>
#include <thread>
#include <utility>

// One piece of work beside the interface, with one result. start() and
// cancel() belong to the thread of `receiver`, on which `done` is called; after
// cancel() it is not called any more. The work looks at `cancelled` often
// enough to end soon, since cancel() waits for it.
template <typename Result>
class BackgroundTask final {
public:
    using Work = std::function<Result(const std::atomic<bool>& cancelled)>;

    BackgroundTask() = default;
    ~BackgroundTask() { cancel(); }
    BackgroundTask(const BackgroundTask&) = delete;
    BackgroundTask& operator=(const BackgroundTask&) = delete;

    // The task before, if it still runs, is cancelled.
    void start(Work work, QObject* receiver, std::function<void(const Result&)> done) {
        cancel();
        cancelled_ = false;
        const int run = ++run_;
        thread_ = std::thread([this, run, work = std::move(work), receiver, done = std::move(done)] {
            Result result = work(cancelled_);
            if (!cancelled_) {
                QMetaObject::invokeMethod(
                    receiver,
                    [this, run, done, result = std::move(result)] {
                        if (run == run_) { // not cancelled while the call was on its way
                            running_ = false;
                            done(result);
                        }
                    },
                    Qt::QueuedConnection);
            }
        });
        running_ = true;
    }
    void cancel() {
        cancelled_ = true;
        ++run_;
        running_ = false;
        if (thread_.joinable()) {
            thread_.join();
        }
    }
    bool isRunning() const noexcept { return running_; }

private:
    std::thread thread_;
    std::atomic<bool> cancelled_{false};
    int run_ = 0;          // of the receiver's thread, as is running_
    bool running_ = false;
};
