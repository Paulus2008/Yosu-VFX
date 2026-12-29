#pragma once

#include <cstdint>
#include <iterator>
#include <map>
#include <optional>

// Free places in the scratch file: first fit, neighbours joined, so the file
// only grows when no hole is large enough. Not thread-safe.
class ScratchSpace final {
public:
    explicit ScratchSpace(std::uint64_t limit = 0) : limit_(limit) {}

    std::optional<std::uint64_t> allocate(std::uint64_t bytes) {
        for (auto hole = holes_.begin(); hole != holes_.end(); ++hole) {
            if (hole->second >= bytes) {
                const std::uint64_t offset = hole->first;
                const std::uint64_t rest = hole->second - bytes;
                holes_.erase(hole);
                if (rest > 0) {
                    holes_.emplace(offset + bytes, rest);
                }
                used_ += bytes;
                return offset;
            }
        }
        if (end_ + bytes > limit_) {
            return std::nullopt;
        }
        const std::uint64_t offset = end_;
        end_ += bytes;
        used_ += bytes;
        return offset;
    }

    void free(std::uint64_t offset, std::uint64_t bytes) {
        used_ -= bytes;
        auto next = holes_.lower_bound(offset);
        if (next != holes_.begin()) {
            const auto before = std::prev(next);
            if (before->first + before->second == offset) {
                offset = before->first;
                bytes += before->second;
                holes_.erase(before);
            }
        }
        if (next != holes_.end() && offset + bytes == next->first) {
            bytes += next->second;
            holes_.erase(next);
        }
        if (offset + bytes == end_) {
            end_ = offset;
        } else {
            holes_.emplace(offset, bytes);
        }
    }

    // What was taken beyond a smaller one stays.
    void setLimit(std::uint64_t limit) noexcept { limit_ = limit; }

    std::uint64_t used() const noexcept { return used_; }
    std::uint64_t end() const noexcept { return end_; }

private:
    std::uint64_t limit_;
    std::uint64_t end_ = 0;
    std::uint64_t used_ = 0;
    std::map<std::uint64_t, std::uint64_t> holes_; // offset -> bytes
};
