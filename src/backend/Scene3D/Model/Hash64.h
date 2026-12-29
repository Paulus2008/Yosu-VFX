#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

// Fast, stable 64-bit content hash for cache keys (scene recipes, mesh
// contents, render keys). Not cryptographic. Processes 8 bytes per step
// (multiply / xor-shift mixing), so hashing a million-vertex mesh takes a
// few milliseconds; the value depends only on the bytes, never on
// addresses, so it is the same in every run and on every machine with the
// same endianness.
class Hasher64 final {
public:
    explicit Hasher64(std::uint64_t seed = 0x9E3779B97F4A7C15ULL) : state_(seed) {}

    void addBytes(const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        std::size_t offset = 0;
        for (; offset + 8 <= size; offset += 8) {
            std::uint64_t word = 0;
            std::memcpy(&word, bytes + offset, 8);
            mix(word);
        }
        std::uint64_t tail = 0;
        if (offset < size) {
            std::memcpy(&tail, bytes + offset, size - offset);
        }
        mix(tail ^ (static_cast<std::uint64_t>(size) << 56));
    }

    template <typename T>
    void add(const T& value) {
        static_assert(std::is_trivially_copyable<T>::value, "hash plain data only");
        addBytes(&value, sizeof(T));
    }
    template <typename T>
    void addArray(const std::vector<T>& values) {
        static_assert(std::is_trivially_copyable<T>::value, "hash plain data only");
        add(static_cast<std::uint64_t>(values.size()));
        if (!values.empty()) {
            addBytes(values.data(), values.size() * sizeof(T));
        }
    }
    void addString(const std::string& text) { addBytes(text.data(), text.size()); }

    std::uint64_t value() const {
        std::uint64_t h = state_;
        h ^= h >> 33;
        h *= 0xFF51AFD7ED558CCDULL;
        h ^= h >> 33;
        h *= 0xC4CEB9FE1A85EC53ULL;
        h ^= h >> 33;
        return h;
    }

private:
    void mix(std::uint64_t word) {
        word *= 0x87C37B91114253D5ULL;
        word = (word << 31) | (word >> 33);
        word *= 0x4CF5AD432745937FULL;
        state_ ^= word;
        state_ = ((state_ << 27) | (state_ >> 37)) * 5 + 0x52DCE729ULL;
    }

    std::uint64_t state_;
};
