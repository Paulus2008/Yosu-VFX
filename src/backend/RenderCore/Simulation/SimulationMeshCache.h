#pragma once

#include "backend/RenderCore/Scene3D/SceneTextureCache.h"
#include "backend/Simulation/SimulationMeshes.h"
#include "backend/Simulation/SimulationRecipe.h"

#include <QString>

#include <condition_variable>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// The meshes simulations have made last, round their liquids and of what they bend, and a
// thread that makes them for those who cannot wait. Any thread.
class SimulationMeshCache final {
public:
    struct Wish {
        std::shared_ptr<const SimulationRecipe> recipe;
        std::vector<ScenePicture> pictures; // SceneRenderJob::pictures
        std::uint64_t content = 0;          // equal = the same surface

        // hasMeshes(): content is that of the recipe, `baked` or not.
        static Wish of(const SimulationRecipe& recipe, const std::vector<ScenePicture>& pictures, std::uint64_t baked);
    };
    // Null with an error, or without one if `goesOn` said no.
    using Make = std::function<SimulationMeshesHandle(const Wish& wish, const std::function<bool()>& goesOn, QString* error)>;

    explicit SimulationMeshCache(Make make) : make_(std::move(make)) {}
    ~SimulationMeshCache();
    SimulationMeshCache(const SimulationMeshCache&) = delete;
    SimulationMeshCache& operator=(const SimulationMeshCache&) = delete;

    SimulationMeshesHandle get(const Wish& wish); // waits
    // False: it is being made, `ready` is called then; `out`: the last one of that
    // simulation until then, or null.
    bool tryGet(const Wish& wish, std::function<void()> ready, SimulationMeshesHandle* out);
    QString takeError();

private:
    static constexpr std::size_t Kept = 4;
    struct Entry {
        std::uint64_t content = 0;
        std::uint64_t simulation = 0;
        SimulationMeshesHandle surface;
    };
    SimulationMeshesHandle find(std::uint64_t content); // mutex_ held
    SimulationMeshesHandle made(const Wish& wish, const std::function<bool()>& goesOn);
    void work();

    const Make make_;
    std::mutex making_; // one at a time; before mutex_
    std::mutex mutex_;  // of the rest
    std::list<Entry> entries_; // last used in front
    std::uint64_t failed_ = 0; // content that could not be made
    QString error_;
    std::unique_ptr<const Wish> wanted_;
    std::function<void()> ready_;
    std::condition_variable wake_;
    bool stop_ = false;
    std::thread worker_;
};
