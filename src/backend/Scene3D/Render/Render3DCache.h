#pragma once

#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Model/Hash64.h"

#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>

// Identity of one 3D render. Equal keys give identical pictures, so a key
// that is already cached is never rendered again:
//  - recipeHash:   the evaluated 3D subgraph (values at the frame, so the
//                  exact time is part of it), render options included,
//  - assetVersion: the loaded files (path, size, modification time, and the
//                  time code of animated ones),
//  - pictures:     the 2D pictures the surfaces wear,
//  - next:         the scene one frame later (velocity),
//  - size, precision: the render target,
//  - overlays:     viewer helpers (grid, axes); never on in the export.
struct Render3DKey {
    std::uint64_t recipeHash = 0;
    std::uint64_t assetVersion = 0;
    std::uint64_t pictures = 0;
    std::uint64_t next = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    Render3DOptions::Precision precision = Render3DOptions::Precision::Half;
    bool overlays = false;

    bool operator==(const Render3DKey& o) const {
        return recipeHash == o.recipeHash && assetVersion == o.assetVersion && pictures == o.pictures && next == o.next &&
               width == o.width &&
               height == o.height && precision == o.precision && overlays == o.overlays;
    }
    std::uint64_t hash() const {
        Hasher64 hasher;
        hasher.add(recipeHash);
        hasher.add(assetVersion);
        hasher.add(pictures);
        hasher.add(next);
        hasher.add(width);
        hasher.add(height);
        hasher.add(precision);
        hasher.add(overlays);
        return hasher.value();
    }
};

struct Render3DKeyHash {
    std::size_t operator()(const Render3DKey& key) const { return static_cast<std::size_t>(key.hash()); }
};

// Least-recently-used cache of shared, immutable results with a byte
// budget. Thread-safe. A hit moves the entry to the front; inserting beyond
// the budget drops the oldest entries (holders keep theirs alive).
template <typename Value>
class Render3DCache final {
public:
    explicit Render3DCache(std::size_t capacityBytes) : capacity_(capacityBytes) {}

    std::shared_ptr<const Value> find(const Render3DKey& key) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = entries_.find(key);
        if (found == entries_.end()) {
            ++misses_;
            return nullptr;
        }
        ++hits_;
        order_.splice(order_.begin(), order_, found->second.position);
        return found->second.value;
    }

    void insert(const Render3DKey& key, std::shared_ptr<const Value> value, std::size_t bytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = entries_.find(key);
        if (found != entries_.end()) {
            bytes_ -= found->second.bytes;
            order_.erase(found->second.position);
            entries_.erase(found);
        }
        order_.push_front(key);
        entries_.emplace(key, Entry{std::move(value), bytes, order_.begin()});
        bytes_ += bytes;
        trim();
    }

    // The newest entry stays, however large it is.
    void setCapacity(std::size_t bytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        capacity_ = bytes;
        trim();
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
        order_.clear();
        bytes_ = 0;
    }
    std::size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_.size();
    }
    std::size_t bytes() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return bytes_;
    }
    std::uint64_t hits() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return hits_;
    }
    std::uint64_t misses() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return misses_;
    }

private:
    void trim() {
        while (bytes_ > capacity_ && order_.size() > 1) {
            const auto oldest = entries_.find(order_.back());
            bytes_ -= oldest->second.bytes;
            entries_.erase(oldest);
            order_.pop_back();
        }
    }

    struct Entry {
        std::shared_ptr<const Value> value;
        std::size_t bytes = 0;
        typename std::list<Render3DKey>::iterator position;
    };
    mutable std::mutex mutex_;
    std::unordered_map<Render3DKey, Entry, Render3DKeyHash> entries_;
    std::list<Render3DKey> order_;
    std::size_t capacity_;
    std::size_t bytes_ = 0;
    std::uint64_t hits_ = 0;
    std::uint64_t misses_ = 0;
};
