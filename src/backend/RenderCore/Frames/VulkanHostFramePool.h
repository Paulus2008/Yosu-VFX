#pragma once

#include "FrameBufferAllocator.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <memory>
#include <mutex>

// Host-visible Vulkan buffers handed to FFmpeg as frame memory (get_buffer2).
// The decoder writes planes straight into mapped GPU-readable memory, so the
// frame uploader binds the buffer instead of copying it: zero-copy.
//
// Blocks are recycled by size. The pool stops handing out blocks above its
// byte budget; the decoder then falls back to ordinary memory and the
// uploader copies that frame into its staging ring as before. Idle blocks
// beyond MaximumIdleBytes go back to the system.
//
// After a crash of the driver new blocks are of the next device, once there is one. The old
// ones stay readable, the GPU gets them by a copy like any other memory. Thread-safe.
class VulkanHostFramePool final : public FrameBufferAllocator {
public:
    // GOP cache plus prefetch queue of the viewer (FFmpegVideoDecoder).
    static constexpr std::size_t DefaultBudgetBytes = 1024ULL * 1024 * 1024;
    static constexpr std::size_t MaximumIdleBytes = 256ULL * 1024 * 1024;

    explicit VulkanHostFramePool(std::shared_ptr<VulkanContext> context,
                                 std::size_t budgetBytes = DefaultBudgetBytes);
    ~VulkanHostFramePool() override;

    std::shared_ptr<FrameBufferBlock> allocate(std::size_t size) override;
    // At least DefaultBudgetBytes; more for caches that manage it (MemoryTierManager).
    void setBudget(std::size_t bytes);

    // The Vulkan buffer behind a block of this pool, or VK_NULL_HANDLE for
    // memory from anywhere else.
    VkBuffer bufferFor(const FrameBufferBlock* block) const;
    // Makes CPU writes visible to the GPU for non-coherent memory (no-op for
    // coherent memory). Call before the GPU reads the block.
    bool flush(const FrameBufferBlock* block, QString* error) const;

    // And the other way round, after the GPU has written it and before the CPU reads.
    bool invalidate(const FrameBufferBlock* block, QString* error) const;

    std::size_t allocatedBytes() const;
    // Part of allocatedBytes() kept for reuse.
    std::size_t idleBytes() const;

    // Public only so the block type in the .cpp can name it.
    class Impl;

private:
    std::shared_ptr<Impl> now() const; // the present one
    std::shared_ptr<Impl> alive();     // and none of a lost device; null: there is no other yet

    mutable std::mutex moving_; // of impl_
    std::shared_ptr<Impl> impl_;
};
