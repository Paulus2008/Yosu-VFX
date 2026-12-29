#pragma once

#include <QString>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

// What files are now, as a number: made of size and time of change (of a sequence:
// of every one of its files). Whoever keeps something made of a file keeps its stamp
// and compares. Asking costs a look-up: a thread of its own looks at the drive, twice a
// second, for as long as somebody asks. Any thread.
class FileStamps final {
public:
    static FileStamps& shared();

    FileStamps() = default;
    ~FileStamps();
    FileStamps(const FileStamps&) = delete;
    FileStamps& operator=(const FileStamps&) = delete;

    // The stamp of `path`, a file or a numbered sequence ("a.%04d.vdb"). Reads the drive
    // only the first time.
    std::uint64_t of(const QString& path);
    // Changes when one of the files asked for did.
    std::uint64_t revision() const noexcept { return revision_.load(std::memory_order_relaxed); }
    // Looks at all of them now.
    void refresh();

    // The sequence a file with a number at the end of its name belongs to, or `path`.
    static QString sequenceOf(const QString& path);

private:
    using Clock = std::chrono::steady_clock;
    struct Entry {
        std::uint64_t stamp = 0;
        Clock::time_point asked;
    };
    static std::uint64_t measure(const QString& path);
    void work();
    void look(Clock::time_point since);

    std::mutex mutex_;
    std::condition_variable wake_;
    std::unordered_map<std::string, Entry> entries_;
    std::atomic<std::uint64_t> revision_{0};
    std::thread worker_;
    bool stopping_ = false;
};
