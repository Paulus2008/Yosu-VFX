#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <vector>

// XXH64 (seed 0) of a block, as other tools print it.
std::uint64_t xxHash64(const void* data, std::size_t size);

// The files something was made of, and whether they are still the same. Small files are
// known by their content: saved again without a change they stay the same, and a change
// that keeps size and time is seen within a second. Large ones by size and time.
// Thread-safe. Every question looks at the first file's entry in its folder, at those of
// the others four times a second.
class FileSet final {
public:
    static constexpr std::uint64_t SmallFile = 1 << 20; // bytes

    explicit FileSet(std::vector<std::filesystem::path> files);
    // Of the state they are in now; 0: the first one is not there.
    std::uint64_t version();

private:
    struct File {
        std::filesystem::path path;
        std::uint64_t size = 0;
        std::int64_t modified = 0;
        std::uint64_t content = 0; // of a small one
        std::int64_t read = 0;     // when that was, nanoseconds
        bool there = false;
    };
    static void look(File* file);

    std::mutex mutex_;
    std::vector<File> files_;
    std::int64_t looked_ = 0; // at all of them, nanoseconds
};
