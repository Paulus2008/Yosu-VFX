#pragma once

#include "Rigid/RigidFrame.h"
#include "SimulationFrame.h"

#include "ContainerBake.h"

#include <QString>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

// Baked simulations on the drive (the third tier: next to what the caches put there,
// but kept): a directory a simulation, named by SimulationRecipe::identity, with a
// file a frame, one for its rigid bodies, their shapes, and an index that is written last. So a bake counts from the moment it
// is whole, and one whose parameters changed is simply not found any more. Files are
// compressed without loss and checked when read (SimulationFile.h). Thread-safe.
class SimulationStore final : public ContainerBakes {
public:
    using Bake = ContainerBake;

    explicit SimulationStore(QString directory);
    // The one of the application; `directory` (empty: that of the user's local data)
    // counts from the next bake() or find() on.
    static SimulationStore& shared();
    static void configureShared(const QString& directory);

    // A bake that is whole; else an empty one.
    Bake find(std::uint64_t identity) const override;
    // All of an owner. Reads the drive only the first time.
    std::vector<Bake> bakesOf(const QString& owner) const;
    // The frame at `step` (the last ones beyond the end); null with an error if it is
    // not there or damaged.
    // `preview`: at most MostPreviewParticles of them, each larger.
    std::shared_ptr<const SimulationFrame> load(std::uint64_t identity, std::int32_t step, QString* error, bool preview = false) const;
    static constexpr std::int64_t MostPreviewParticles = std::int64_t(8) << ParticleChunk::Shift;
    // The same of its rigid bodies (Bake::bodies).
    RigidFrameHandle loadBodies(std::uint64_t identity, std::int32_t step, QString* error) const;

    // A bake: begin() clears what an earlier try left, write() each step, finish()
    // makes it count and removes the older bakes of the owner that are not locked.
    bool begin(std::uint64_t identity, QString* error);
    bool write(std::uint64_t identity, const SimulationFrame& frame, QString* error);
    bool writeBodies(std::uint64_t identity, const RigidFrame& frame, QString* error);
    bool finish(const Bake& bake, QString* error);
    bool lock(std::uint64_t identity, bool locked, QString* error);
    void remove(std::uint64_t identity);
    QString pictureAddress(const Bake& bake, int slot, const FrameRate& rate) const override;
    // The file of a frame of the source.
    QString pictureFile(std::uint64_t identity, int slot, std::int64_t frame) const;

    QString directory() const;
    // Changes with every bake that was finished or removed.
    std::uint64_t revision() const noexcept;

private:
    QString pathOf(std::uint64_t identity) const;
    void setDirectory(const QString& directory);
    bool writeIndex(const Bake& bake, QString* error) const;
    RigidSolidHandle solid(std::uint64_t identity, std::uint64_t key) const;

    mutable std::mutex mutex_;
    QString directory_;
    mutable std::vector<Bake> known_; // found before: asked for with every frame
    mutable bool listed_ = false;     // all there are
    mutable std::vector<std::pair<std::uint64_t, std::weak_ptr<const RigidSolid>>> solids_; // in use, by key
    std::atomic<std::uint64_t> revision_{0};
};
