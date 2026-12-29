#include "FileSet.h"

#include "backend/Scene3D/Model/Hash64.h"

#include <chrono>
#include <cstring>
#include <fstream>

namespace {

constexpr std::uint64_t P1 = 0x9E3779B185EBCA87ULL;
constexpr std::uint64_t P2 = 0xC2B2AE3D27D4EB4FULL;
constexpr std::uint64_t P3 = 0x165667B19E3779F9ULL;
constexpr std::uint64_t P4 = 0x85EBCA77C2B2AE63ULL;
constexpr std::uint64_t P5 = 0x27D4EB2F165667C5ULL;
// A file changed this short a time before it was read may change again and keep its time.
constexpr std::int64_t Unsure = 1000000000;
constexpr std::int64_t Often = 250000000;

std::uint64_t turn(std::uint64_t x, int bits) { return (x << bits) | (x >> (64 - bits)); }
template <typename T>
T wordAt(const unsigned char* p) {
    T value;
    std::memcpy(&value, p, sizeof value);
    return value;
}
std::uint64_t round_(std::uint64_t lane, std::uint64_t word) { return turn(lane + word * P2, 31) * P1; }

std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

std::uint64_t xxHash64(const void* data, std::size_t size) {
    const auto* p = static_cast<const unsigned char*>(data);
    const unsigned char* const end = p + size;
    std::uint64_t h = P5;
    if (size >= 32) {
        std::uint64_t lanes[4] = {P1 + P2, P2, 0, 0 - P1};
        for (; end - p >= 32; p += 32) {
            for (int i = 0; i < 4; ++i) {
                lanes[i] = round_(lanes[i], wordAt<std::uint64_t>(p + 8 * i));
            }
        }
        h = turn(lanes[0], 1) + turn(lanes[1], 7) + turn(lanes[2], 12) + turn(lanes[3], 18);
        for (const std::uint64_t lane : lanes) {
            h = (h ^ round_(0, lane)) * P1 + P4;
        }
    }
    h += size;
    for (; end - p >= 8; p += 8) {
        h = turn(h ^ round_(0, wordAt<std::uint64_t>(p)), 27) * P1 + P4;
    }
    if (end - p >= 4) {
        h = turn(h ^ (wordAt<std::uint32_t>(p) * P1), 23) * P2 + P3;
        p += 4;
    }
    for (; p < end; ++p) {
        h = turn(h ^ (*p * P5), 11) * P1;
    }
    h = (h ^ (h >> 33)) * P2;
    h = (h ^ (h >> 29)) * P3;
    return h ^ (h >> 32);
}

FileSet::FileSet(std::vector<std::filesystem::path> files) {
    files_.reserve(files.size());
    for (std::filesystem::path& path : files) {
        files_.emplace_back().path = std::move(path);
    }
}

void FileSet::look(File* file) {
    std::error_code error;
    const std::filesystem::directory_entry entry(file->path, error); // asks the disk once
    const std::uint64_t size = error ? 0 : entry.file_size(error);
    const std::int64_t modified = error ? 0 : static_cast<std::int64_t>(entry.last_write_time(error).time_since_epoch().count());
    if (error) {
        *file = {std::move(file->path)};
        return;
    }
    const std::int64_t time = now();
    const bool same = file->there && file->size == size && file->modified == modified;
    if (size <= SmallFile && (!same || time - file->read >= Unsure)) {
        std::vector<char> bytes(static_cast<std::size_t>(size));
        std::ifstream in(file->path, std::ios::binary);
        if (in && (size == 0 || in.read(bytes.data(), static_cast<std::streamsize>(size)))) {
            file->content = xxHash64(bytes.data(), bytes.size());
            file->read = time;
        } // else it is being written: the next look tells
    }
    file->size = size;
    file->modified = modified;
    file->there = true;
}

std::uint64_t FileSet::version() {
    const std::lock_guard<std::mutex> lock(mutex_);
    Hasher64 hasher;
    const std::int64_t time = now();
    const bool all = looked_ == 0 || time - looked_ >= Often;
    looked_ = all ? time : looked_;
    for (File& file : files_) {
        if (all || &file == files_.data()) {
            look(&file);
        }
        hasher.addString(file.path.generic_string());
        hasher.add(file.there);
        hasher.add(file.size);
        hasher.add(file.size <= SmallFile ? file.content : static_cast<std::uint64_t>(file.modified));
    }
    const std::uint64_t value = hasher.value();
    return files_.empty() || !files_.front().there ? 0 : value != 0 ? value : 1;
}
