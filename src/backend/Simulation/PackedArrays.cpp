#include "PackedArrays.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/Scene3D/Model/Hash64.h"

#include <zstd.h>

#include <algorithm>
#include <atomic>
#include <cstring>

namespace {

constexpr std::size_t Piece = std::size_t(1) << 20;
constexpr int Level = 1;

template <bool Apart>
void shuffle(const unsigned char* from, unsigned char* to, std::size_t bytes, std::size_t width) {
    const std::size_t count = bytes / width;
    for (std::size_t b = 0; b < width; ++b) {
        for (std::size_t i = 0; i < count; ++i) {
            if constexpr (Apart) {
                to[b * count + i] = from[i * width + b];
            } else {
                to[i * width + b] = from[b * count + i];
            }
        }
    }
}

struct Chunk { // a piece of one array
    unsigned char* data;
    std::size_t bytes;
    std::size_t width;
};
std::vector<Chunk> chunksOf(const std::vector<PackedArray>& arrays) {
    std::vector<Chunk> chunks;
    for (const PackedArray& array : arrays) {
        for (std::size_t at = 0; at < array.bytes; at += Piece) {
            chunks.push_back({static_cast<unsigned char*>(array.data) + at, std::min(Piece, array.bytes - at), array.width});
        }
    }
    return chunks;
}
std::uint64_t checkOf(const std::vector<Chunk>& chunks) {
    std::vector<std::uint64_t> parts(chunks.size());
    parallelFor(static_cast<int>(chunks.size()), [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            Hasher64 hasher;
            hasher.addBytes(chunks[static_cast<std::size_t>(i)].data, chunks[static_cast<std::size_t>(i)].bytes);
            parts[static_cast<std::size_t>(i)] = hasher.value();
        }
    }, 1);
    Hasher64 hasher;
    hasher.addArray(parts);
    return hasher.value();
}

} // namespace

PackedArrays packArrays(const std::vector<PackedArray>& arrays) {
    const std::vector<Chunk> chunks = chunksOf(arrays);
    std::vector<QByteArray> packed(chunks.size());
    parallelFor(static_cast<int>(chunks.size()), [&](int from, int to) {
        std::vector<unsigned char> apart(Piece);
        for (int i = from; i < to; ++i) {
            const Chunk& chunk = chunks[static_cast<std::size_t>(i)];
            shuffle<true>(chunk.data, apart.data(), chunk.bytes, chunk.width);
            QByteArray& out = packed[static_cast<std::size_t>(i)];
            out.resize(static_cast<qsizetype>(ZSTD_compressBound(chunk.bytes)));
            const std::size_t size = ZSTD_compress(out.data(), static_cast<std::size_t>(out.size()), apart.data(), chunk.bytes, Level);
            out.resize(ZSTD_isError(size) ? 0 : static_cast<qsizetype>(size));
        }
    }, 1);
    PackedArrays result;
    result.check = checkOf(chunks);
    result.pieces = static_cast<std::uint32_t>(chunks.size());
    qsizetype total = 0;
    for (const QByteArray& piece : packed) {
        const auto size = static_cast<std::uint32_t>(piece.size());
        result.sizes.append(reinterpret_cast<const char*>(&size), sizeof size);
        total += piece.size();
    }
    result.data.reserve(total);
    for (const QByteArray& piece : packed) {
        result.data.append(piece);
    }
    return result;
}

bool unpackArrays(const QByteArray& file, std::size_t at, std::uint32_t pieces, std::uint64_t check, const std::vector<PackedArray>& arrays) {
    const std::vector<Chunk> chunks = chunksOf(arrays);
    const auto size = static_cast<std::size_t>(file.size());
    if (chunks.size() != pieces || at > size || size - at < chunks.size() * 4) {
        return false;
    }
    std::vector<std::uint32_t> sizes(chunks.size());
    if (!sizes.empty()) {
        std::memcpy(sizes.data(), file.constData() + at, sizes.size() * 4);
    }
    at += sizes.size() * 4;
    std::vector<std::size_t> offsets(chunks.size());
    for (std::size_t i = 0; i < chunks.size(); ++i) {
        offsets[i] = at;
        at += sizes[i];
    }
    if (at != size) {
        return false;
    }
    std::atomic<bool> good{true};
    parallelFor(static_cast<int>(chunks.size()), [&](int from, int to) {
        std::vector<unsigned char> apart(Piece);
        for (int i = from; i < to; ++i) {
            const auto c = static_cast<std::size_t>(i);
            if (ZSTD_decompress(apart.data(), chunks[c].bytes, file.constData() + offsets[c], sizes[c]) != chunks[c].bytes) {
                good = false;
                return;
            }
            shuffle<false>(apart.data(), chunks[c].data, chunks[c].bytes, chunks[c].width);
        }
    }, 1);
    return good && checkOf(chunks) == check;
}
