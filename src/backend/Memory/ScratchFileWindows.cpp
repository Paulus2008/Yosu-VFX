#include "ScratchTransfer.h"

#include <QDir>
#include <QUuid>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

class WindowsScratchFile final : public ScratchFile {
public:
    ~WindowsScratchFile() override {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            idle_.wait(lock, [this] { return pending_ == 0; });
        }
        if (thread_.joinable()) {
            PostQueuedCompletionStatus(port_, 0, 0, nullptr);
            thread_.join();
        }
        if (port_) {
            CloseHandle(port_);
        }
        if (file_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_); // FILE_FLAG_DELETE_ON_CLOSE
        }
    }

    bool open(const QString& directory, QString* error) {
        const QString path = QDir(directory).filePath(
            QStringLiteral("yosu-scratch-%1.tmp").arg(QUuid::createUuid().toString(QUuid::Id128)));
        file_ = CreateFileW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(path).utf16()),
                            GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_NO_BUFFERING |
                                FILE_FLAG_OVERLAPPED,
                            nullptr);
        if (file_ != INVALID_HANDLE_VALUE) {
            port_ = CreateIoCompletionPort(file_, nullptr, 0, 1);
        }
        if (!port_) {
            *error = QStringLiteral("Could not create %1: %2").arg(path, qt_error_string(static_cast<int>(GetLastError())));
            return false;
        }
        thread_ = std::thread([this] { complete(); });
        return true;
    }

    void write(std::uint64_t offset, const void* data, std::size_t bytes, Done done) override {
        transfer(true, offset, static_cast<char*>(const_cast<void*>(data)), bytes, std::move(done));
    }
    void read(std::uint64_t offset, void* data, std::size_t bytes, Done done) override {
        transfer(false, offset, static_cast<char*>(data), bytes, std::move(done));
    }

private:
    struct Piece {
        OVERLAPPED overlapped{}; // first: the port returns its address
        Transfer* transfer = nullptr;
        DWORD bytes = 0;
    };

    void transfer(bool writing, std::uint64_t offset, char* data, std::size_t bytes, Done done) {
        const std::size_t pieces = std::max<std::size_t>(1, (bytes + PieceBytes - 1) / PieceBytes);
        auto* transfer = new Transfer(pieces, std::move(done));
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            pending_ += pieces;
        }
        for (std::size_t i = 0; i < pieces; ++i) {
            const std::size_t first = i * PieceBytes;
            auto* piece = new Piece;
            piece->transfer = transfer;
            piece->bytes = static_cast<DWORD>(std::min(PieceBytes, bytes - first));
            piece->overlapped.Offset = static_cast<DWORD>(offset + first);
            piece->overlapped.OffsetHigh = static_cast<DWORD>((offset + first) >> 32);
            const BOOL started = writing ? WriteFile(file_, data + first, piece->bytes, nullptr, &piece->overlapped)
                                         : ReadFile(file_, data + first, piece->bytes, nullptr, &piece->overlapped);
            if (!started && GetLastError() != ERROR_IO_PENDING) {
                end(piece, false); // the port will not report it
            }
        }
    }

    void complete() {
        for (;;) {
            DWORD bytes = 0;
            ULONG_PTR key = 0;
            OVERLAPPED* overlapped = nullptr;
            const BOOL succeeded = GetQueuedCompletionStatus(port_, &bytes, &key, &overlapped, INFINITE);
            if (!overlapped) {
                return; // from the destructor
            }
            auto* piece = reinterpret_cast<Piece*>(overlapped);
            end(piece, succeeded && bytes == piece->bytes);
        }
    }

    void end(Piece* piece, bool succeeded) {
        piece->transfer->finish(succeeded);
        delete piece;
        const std::lock_guard<std::mutex> lock(mutex_);
        if (--pending_ == 0) {
            idle_.notify_all();
        }
    }

    HANDLE file_ = INVALID_HANDLE_VALUE;
    HANDLE port_ = nullptr;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable idle_;
    std::size_t pending_ = 0;
};

} // namespace

std::unique_ptr<ScratchFile> ScratchFile::create(const QString& directory, QString* error) {
    auto file = std::make_unique<WindowsScratchFile>();
    return file->open(directory, error) ? std::move(file) : nullptr;
}
