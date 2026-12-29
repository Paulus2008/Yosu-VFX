#pragma once

#include "FileSet.h"
#include "SceneImporter.h"

#include <cstdint>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

// An imported 3D file, shared and immutable.
struct SceneAsset {
    std::shared_ptr<const Scene3D> scene; // null if the import failed
    // Identity of the loaded content: the state of every file it was made of (FileSet)
    // and the import options. Part of the 3D render cache key, so an edited
    // file renders anew and an unchanged one never does.
    std::uint64_t version = 0;
    std::string error;
    std::vector<std::string> warnings;
};

// Loaded 3D assets by path. A file is imported once and shared by every
// node and frame that uses it; if it changes, or a file it is made of (layers,
// payloads, material libraries, pictures), it is imported again on the next
// request. Least recently used entries
// beyond `capacityBytes` (vertex memory) are dropped from the cache (users
// keep theirs alive through the shared_ptr). Thread-safe; imports run
// outside the lock, so a slow import does not block other lookups.
class SceneAssetCache final {
public:
    explicit SceneAssetCache(std::size_t capacityBytes = std::size_t(512) << 20);

    // The file at `timeCode` (only for files that hold an animation; the
    // others are the same, with the same version, at every time).
    SceneAsset load(const std::filesystem::path& path, const SceneImportOptions& options, double timeCode = 0.0);
    void clear();

    std::size_t size() const;
    std::size_t bytes() const;
    // Imports performed so far (tests: a cache hit does not import).
    std::uint64_t importCount() const;

private:
    // An animated file at one time.
    struct Sample {
        double timeCode = 0.0;
        SceneAsset asset;
    };
    // This frame and the next, of a scene and of what is locked to it.
    static constexpr std::size_t KeptSamples = 4;
    struct Entry {
        SceneAsset asset;
        std::shared_ptr<FileSet> files;
        std::shared_ptr<const SceneAnimation> animation;
        std::list<Sample> samples; // front = most recent
        std::size_t bytes = 0;
        std::list<std::string>::iterator lru;
    };
    void evict();
    SceneAsset sampleOf(const std::string& key, const SceneAsset& asset, std::shared_ptr<const SceneAnimation> animation,
                        double timeCode);

    mutable std::mutex mutex_;
    std::unordered_map<std::string, Entry> entries_;
    std::list<std::string> lru_; // front = most recent
    std::size_t capacity_;
    std::size_t bytes_ = 0;
    std::uint64_t imports_ = 0;
};
