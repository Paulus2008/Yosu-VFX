#include "ScratchTransfer.h"

#include <QDir>
#include <QFile>

#include <algorithm>
#include <array>
#include <cerrno>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include <fcntl.h>
#include <unistd.h>

namespace {

// Pieces on two threads that block in pread / pwrite.
class PosixScratchFile final : public ScratchFile {
public:
    ~PosixScratchFile() override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        for (std::thread& thread : threads_) {
            if (thread.joinable()) {
                thread.join(); // after the last piece
            }
        }
        if (file_ >= 0) {
            ::close(file_);
        }
    }

    bool open(const QString& directory, QString* error) {
        QByteArray path = QFile::encodeName(QDir(directory).filePath(QStringLiteral("yosu-scratch-XXXXXX")));
        file_ = ::mkstemp(path.data());
        if (file_ < 0) {
            *error = QStringLiteral("Could not create a file in %1: %2").arg(directory, QString::fromLocal8Bit(std::strerror(errno)));
            return false;
        }
        ::unlink(path.constData()); // gone with the descriptor
#if defined(O_DIRECT)
        // Refused by some file systems (tmpfs): then with their cache.
        ::fcntl(file_, F_SETFL, ::fcntl(file_, F_GETFL) | O_DIRECT);
#endif
        for (std::thread& thread : threads_) {
            thread = std::thread([this] { work(); });
        }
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
        Transfer* transfer = nullptr;
        char* data = nullptr;
        std::size_t bytes = 0;
        std::uint64_t offset = 0;
        bool writing = false;
    };

    void transfer(bool writing, std::uint64_t offset, char* data, std::size_t bytes, Done done) {
        const std::size_t pieces = std::max<std::size_t>(1, (bytes + PieceBytes - 1) / PieceBytes);
        auto* transfer = new Transfer(pieces, std::move(done));
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            for (std::size_t i = 0; i < pieces; ++i) {
                const std::size_t first = i * PieceBytes;
                pieces_.push_back({transfer, data + first, std::min(PieceBytes, bytes - first), offset + first, writing});
            }
        }
        wake_.notify_all();
    }

    void work() {
        for (;;) {
            Piece piece;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [this] { return stopping_ || !pieces_.empty(); });
                if (pieces_.empty()) {
                    return;
                }
                piece = pieces_.front();
                pieces_.pop_front();
            }
            std::size_t moved = 0;
            while (moved < piece.bytes) {
                const auto position = static_cast<off_t>(piece.offset + moved);
                const ssize_t count = piece.writing
                    ? ::pwrite(file_, piece.data + moved, piece.bytes - moved, position)
                    : ::pread(file_, piece.data + moved, piece.bytes - moved, position);
                if (count > 0) {
                    moved += static_cast<std::size_t>(count);
                } else if (count == 0 || errno != EINTR) {
                    break;
                }
            }
            piece.transfer->finish(moved == piece.bytes);
        }
    }

    int file_ = -1;
    std::array<std::thread, 2> threads_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Piece> pieces_;
    bool stopping_ = false;
};

} // namespace

std::unique_ptr<ScratchFile> ScratchFile::create(const QString& directory, QString* error) {
    auto file = std::make_unique<PosixScratchFile>();
    return file->open(directory, error) ? std::move(file) : nullptr;
}
