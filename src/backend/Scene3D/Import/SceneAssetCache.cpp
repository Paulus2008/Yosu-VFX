#include "SceneAssetCache.h"

#include "backend/Scene3D/Model/Hash64.h"

#include <algorithm>
#include <cmath>
#include <system_error>
#include <unordered_set>

namespace {

// Of the files as they are and of how they are read; 0: the file is not there.
std::uint64_t versionOf(FileSet& files, const SceneImportOptions& options) {
    const std::uint64_t state = files.version();
    if (state == 0) {
        return 0;
    }
    Hasher64 hasher;
    hasher.add(state);
    hasher.add(options.assumed.up);
    hasher.add(options.assumed.handedness);
    hasher.add(options.assumed.metersPerUnit);
    hasher.add(options.overrideFileConvention);
    hasher.add(options.computeMissingNormals);
    hasher.add(options.normalCreaseDegrees);
    hasher.add(options.take);
    const std::uint64_t value = hasher.value();
    return value != 0 ? value : 1;
}

std::size_t sceneBytes(const Scene3D* scene) {
    if (!scene) {
        return 0;
    }
    std::unordered_set<const MeshData*> counted;
    std::size_t bytes = scene->nodeCount() * (sizeof(Mat4) + 16);
    for (const MeshHandle& mesh : scene->meshes) {
        if (mesh && counted.insert(mesh.get()).second) {
            bytes += mesh->byteSize();
        }
    }
    return bytes;
}

} // namespace

SceneAssetCache::SceneAssetCache(std::size_t capacityBytes) : capacity_(capacityBytes) {}

SceneAsset SceneAssetCache::load(const std::filesystem::path& path, const SceneImportOptions& options,
                                 double timeCode) {
    // One entry per file and import convention (the same file may be used
    // with different options); the version detects changes on disk.
    std::string key = path.generic_string();
    key += "|" + std::to_string(static_cast<int>(options.assumed.up)) +
           std::to_string(static_cast<int>(options.assumed.handedness)) + std::to_string(options.assumed.metersPerUnit) +
           (options.overrideFileConvention ? "o" : "-") + (options.computeMissingNormals ? "n" : "-") + std::to_string(options.take);
    SceneAsset known;
    std::shared_ptr<FileSet> files;
    std::shared_ptr<const SceneAnimation> moves;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto found = entries_.find(key);
        if (found != entries_.end()) {
            lru_.splice(lru_.begin(), lru_, found->second.lru);
            known = found->second.asset;
            files = found->second.files;
            moves = found->second.animation;
        }
    }
    if (files && versionOf(*files, options) == known.version) {
        return sampleOf(key, known, moves, timeCode);
    }
    if (versionOf(*std::make_unique<FileSet>(std::vector<std::filesystem::path>{path}), options) == 0) {
        SceneAsset missing;
        missing.error = "3D file not found: " + path.generic_string();
        return missing;
    }
    SceneImportResult imported = SceneImporterRegistry::instance().import(path, options);
    std::vector<std::filesystem::path> all{path};
    for (std::filesystem::path& file : imported.files) {
        if (std::find(all.begin(), all.end(), file) == all.end()) {
            all.push_back(std::move(file));
        }
    }
    files = std::make_shared<FileSet>(std::move(all));
    SceneAsset asset;
    asset.version = versionOf(*files, options);
    asset.warnings = std::move(imported.warnings);
    if (imported.ok()) {
        for (SceneFile& file : imported.scene.files) {
            std::vector<std::filesystem::path> made;
            for (const std::string& name : {file.path, file.alpha}) {
                if (!name.empty() && !file.bytes) {
                    made.push_back(std::filesystem::u8path(name));
                }
            }
            file.version = file.bytes ? xxHash64(file.bytes->data(), file.bytes->size()) : FileSet(std::move(made)).version();
        }
        asset.scene = std::make_shared<const Scene3D>(std::move(imported.scene));
    } else {
        asset.error = std::move(imported.error);
    }
    const std::shared_ptr<const SceneAnimation> animation = std::move(imported.animation);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++imports_;
        auto found = entries_.find(key);
        if (found != entries_.end()) {
            bytes_ -= found->second.bytes;
            lru_.erase(found->second.lru);
            entries_.erase(found);
        }
        lru_.push_front(key);
        Entry entry;
        entry.asset = asset;
        entry.files = files;
        entry.animation = animation;
        entry.bytes = sceneBytes(asset.scene.get());
        entry.lru = lru_.begin();
        bytes_ += entry.bytes;
        entries_.emplace(key, std::move(entry));
        evict();
    }
    return sampleOf(key, asset, animation, timeCode);
}

SceneAsset SceneAssetCache::sampleOf(const std::string& key, const SceneAsset& asset,
                                     std::shared_ptr<const SceneAnimation> animation, double timeCode) {
    if (!animation) {
        return asset;
    }
    const double time = std::isfinite(timeCode) ? std::clamp(timeCode, animation->first(), animation->last())
                                                : animation->first();
    const auto keptIn = [&](std::list<Sample>& samples) {
        return std::find_if(samples.begin(), samples.end(), [&](const Sample& sample) { return sample.timeCode == time; });
    };
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto entry = entries_.find(key);
        if (entry != entries_.end() && entry->second.animation == animation) {
            if (const auto kept = keptIn(entry->second.samples); kept != entry->second.samples.end()) {
                return kept->asset;
            }
        }
    }
    SceneAsset sample = asset;
    Scene3D moved = animation->sceneAt(time);
    if (asset.scene) {
        moved.files = asset.scene->files; // with their versions
    }
    sample.scene = std::make_shared<const Scene3D>(std::move(moved));
    Hasher64 version;
    version.add(asset.version);
    version.add(time);
    sample.version = version.value();
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto entry = entries_.find(key);
    if (entry != entries_.end() && entry->second.animation == animation &&
        keptIn(entry->second.samples) == entry->second.samples.end()) {
        entry->second.samples.push_front({time, sample});
        if (entry->second.samples.size() > KeptSamples) {
            entry->second.samples.pop_back();
        }
    }
    return sample;
}

void SceneAssetCache::evict() {
    // Keep at least the most recent entry, even if it alone exceeds the budget.
    while (bytes_ > capacity_ && lru_.size() > 1) {
        const auto found = entries_.find(lru_.back());
        bytes_ -= found->second.bytes;
        entries_.erase(found);
        lru_.pop_back();
    }
}

void SceneAssetCache::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    lru_.clear();
    bytes_ = 0;
}

std::size_t SceneAssetCache::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

std::size_t SceneAssetCache::bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return bytes_;
}

std::uint64_t SceneAssetCache::importCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return imports_;
}
