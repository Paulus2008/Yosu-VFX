#include "ParticleStore.h"

#include <QObject>

#include <algorithm>

ParticleStore::ParticleStore(std::shared_ptr<MemoryTierManager> memory, std::shared_ptr<VulkanHostFramePool> pool, const std::vector<std::int32_t>& capacities)
    : memory_(std::move(memory)), pool_(std::move(pool)), capacities_(capacities), used_(capacities.size(), 0), chunks_(capacities.size()) {
    for (std::size_t i = 0; i < capacities.size(); ++i) {
        chunks_[i].resize(static_cast<std::size_t>(ParticleChunk::countOf(capacities[i])));
    }
}

ParticleStore::Place ParticleStore::placeOf(std::size_t block) const {
    auto left = static_cast<std::int64_t>(block);
    for (std::size_t i = 0; i < used_.size(); ++i) {
        const std::int32_t chunks = ParticleChunk::countOf(used_[i]);
        if (left < chunks) {
            const auto chunk = static_cast<std::int32_t>(left);
            return {i, chunk, std::min(used_[i] - (chunk << ParticleChunk::Shift), ParticleChunk::Particles)};
        }
        left -= chunks;
    }
    return {};
}

ParticleBlock ParticleStore::read(std::size_t block, QString* error) const {
    const Place place = placeOf(block);
    const std::int32_t span = ParticleChunk::spanOf(capacities_[place.system]);
    const TierBlock& chunk = chunks_[place.system][static_cast<std::size_t>(place.chunk)];
    if (!chunk) { // nobody was born there yet
        return {place.count, span, std::shared_ptr<const std::uint32_t>(new std::uint32_t[bytesOf(span) / 4](), std::default_delete<std::uint32_t[]>())};
    }
    const TierBlock::Data data = chunk.acquire();
    if (!data) {
        *error = QObject::tr("A part of the simulation could not be read back from the scratch drive.");
        return {};
    }
    return {place.count, span, std::shared_ptr<const std::uint32_t>(data, reinterpret_cast<const std::uint32_t*>(data->data))};
}
void ParticleStore::prefetch(std::size_t block) const {
    const Place place = placeOf(block);
    chunks_[place.system][static_cast<std::size_t>(place.chunk)].prefetch();
}

std::uint64_t ParticleStore::bytes() const {
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < chunks_.size(); ++i) {
        sum += static_cast<std::uint64_t>(std::count_if(chunks_[i].begin(), chunks_[i].end(), [](const TierBlock& b) { return static_cast<bool>(b); })) * bytesOf(capacities_[i]);
    }
    return sum;
}
