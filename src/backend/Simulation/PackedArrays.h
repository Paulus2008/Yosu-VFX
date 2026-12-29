#pragma once

#include <QByteArray>

#include <cstddef>
#include <cstdint>
#include <vector>

// Arrays of numbers for a file, packed without loss (zstd) on all cores: the bytes of
// the numbers lie apart, first all lowest ones, which packs better.
struct PackedArray {
    void* data = nullptr;
    std::size_t bytes = 0;
    std::size_t width = 4; // bytes of a number
};
template <typename T>
PackedArray packedArray(const std::vector<T>& values, std::size_t width) {
    return {const_cast<T*>(values.data()), values.size() * sizeof(T), width};
}

struct PackedArrays {
    std::uint64_t check = 0; // of the raw bytes
    std::uint32_t pieces = 0;
    QByteArray sizes; // of the pieces, 4 bytes each
    QByteArray data;
};
PackedArrays packArrays(const std::vector<PackedArray>& arrays);
// `at`: the sizes, then the data, up to the end of `file`, into arrays of the right
// size. False: damaged.
bool unpackArrays(const QByteArray& file, std::size_t at, std::uint32_t pieces, std::uint64_t check, const std::vector<PackedArray>& arrays);
