#pragma once

#include <QString>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

// A temporary file for large blocks, read and written past the cache of the
// operating system (Windows: FILE_FLAG_NO_BUFFERING with overlapped I/O and
// a completion port; Linux: O_DIRECT on two I/O threads): the data would
// otherwise stay in RAM a second time. The file disappears with the object,
// also after a crash.
//
// Offsets, sizes and memory are multiples of Alignment. A transfer is split
// into pieces that are under way at the same time. read() and write() return
// at once, except that a file system may extend the file inside write(); call
// that one from a worker. `done` runs on a thread of the file.
class ScratchFile {
public:
    static constexpr std::size_t Alignment = 4096;
    static constexpr std::size_t PieceBytes = std::size_t(8) << 20;
    using Done = std::function<void(bool succeeded)>;

    static std::unique_ptr<ScratchFile> create(const QString& directory, QString* error);
    // Waits for the transfers under way.
    virtual ~ScratchFile() = default;

    virtual void write(std::uint64_t offset, const void* data, std::size_t bytes, Done done) = 0;
    virtual void read(std::uint64_t offset, void* data, std::size_t bytes, Done done) = 0;

    static constexpr std::size_t aligned(std::size_t bytes) { return (bytes + Alignment - 1) / Alignment * Alignment; }
    static bool isAligned(const void* data) { return reinterpret_cast<std::uintptr_t>(data) % Alignment == 0; }

protected:
    ScratchFile() = default;

    // One read() or write() in pieces: the last one reports.
    struct Transfer;
};
