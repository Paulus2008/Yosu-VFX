#pragma once

#include <QString>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// How particles lie in memory, on the GPU, in RAM, on the drive and in files alike:
// chunks of 2^18, each number of theirs an array of its own (Shaders/Simulation/
// chunks.glsl). A chunk is the unit everything moves in: a simulation of any size goes
// through the GPU chunk by chunk.
namespace ParticleChunk {
enum Stream : std::uint8_t { X, Y, Z, VelocityX, VelocityY, VelocityZ, Age, Life, SizeSeed, Color, Streams };

inline constexpr int Shift = 18;
inline constexpr std::int32_t Particles = 1 << Shift;
inline constexpr std::size_t ParticleBytes = Streams * sizeof(std::uint32_t);
inline constexpr std::size_t Words = static_cast<std::size_t>(Particles) * Streams;
inline constexpr std::size_t Bytes = Words * sizeof(std::uint32_t); // whole pages of a drive
static_assert(ParticleBytes == 40 && Bytes % 4096 == 0);
inline constexpr std::int32_t Group = 256; // of the shaders

inline constexpr std::int32_t countOf(std::int32_t particles) { return static_cast<std::int32_t>((static_cast<std::int64_t>(particles) + Particles - 1) >> Shift); }
// Places in an array of a system: a small one does not take a whole chunk.
inline constexpr std::int32_t spanOf(std::int32_t capacity) { return capacity > Particles ? Particles : (capacity + Group - 1) / Group * Group; }
inline constexpr std::size_t wordsOf(std::int32_t capacity) {
    return static_cast<std::size_t>(spanOf(capacity)) * static_cast<std::size_t>(countOf(capacity)) * Streams;
}
} // namespace ParticleChunk

// One particle taken together. SizeSeed: a half float the size is multiplied by, 16
// random bits. Color: RGBA8 the look is multiplied by.
struct ParticleRecord {
    float x = 0, y = 0, z = 0;
    float vx = 0, vy = 0, vz = 0;
    float age = 0, life = 0;
    std::uint32_t sizeSeed = 0x3C00;
    std::uint32_t color = 0xFFFFFFFF;
    bool alive() const noexcept { return age < life; }
};
static_assert(sizeof(ParticleRecord) == ParticleChunk::ParticleBytes);

// Up to a chunk of particles, never changed any more: arrays of `span` each, the first
// `count` places in use.
struct ParticleBlock {
    std::int32_t count = 0;
    std::int32_t span = 0;
    std::shared_ptr<const std::uint32_t> words;

    const std::uint32_t* stream(int which) const noexcept { return words.get() + static_cast<std::ptrdiff_t>(which) * span; }
    ParticleRecord at(std::int32_t place) const {
        std::uint32_t values[ParticleChunk::Streams];
        for (int s = 0; s < ParticleChunk::Streams; ++s) {
            values[s] = stream(s)[place];
        }
        ParticleRecord record;
        std::memcpy(&record, values, sizeof record);
        return record;
    }
    bool operator==(const ParticleBlock& o) const { // bit by bit
        bool same = count == o.count;
        for (int s = 0; same && s < ParticleChunk::Streams; ++s) {
            same = count == 0 || std::memcmp(stream(s), o.stream(s), static_cast<std::size_t>(count) * sizeof(std::uint32_t)) == 0;
        }
        return same;
    }
    static ParticleBlock of(const std::vector<ParticleRecord>& records) {
        const std::size_t count = records.size();
        std::shared_ptr<std::uint32_t> words(new std::uint32_t[std::max<std::size_t>(count, 1) * ParticleChunk::Streams], std::default_delete<std::uint32_t[]>());
        for (std::size_t i = 0; i < count; ++i) {
            std::uint32_t values[ParticleChunk::Streams];
            std::memcpy(values, &records[i], sizeof values);
            for (std::size_t s = 0; s < ParticleChunk::Streams; ++s) {
                words.get()[s * count + i] = values[s];
            }
        }
        return {static_cast<std::int32_t>(count), static_cast<std::int32_t>(count), std::move(words)};
    }
};

// Blocks that do not all lie in memory: on the scratch drive or in a file.
class ParticlePages {
public:
    virtual ~ParticlePages() = default;
    // Waits for the drive (never on the thread of the interface). No words: `error`.
    virtual ParticleBlock read(std::size_t block, QString* error) const = 0;
    // It will be asked for soon.
    virtual void prefetch(std::size_t) const {}
};
