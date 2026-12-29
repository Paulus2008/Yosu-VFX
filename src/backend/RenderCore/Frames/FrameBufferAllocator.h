#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

// A block of CPU-writable memory that a decoder writes planes into. A
// consumer that owns the memory (the Vulkan host frame pool) can read it on
// the GPU without copying. The block stays valid while a shared_ptr lives.
struct FrameBufferBlock {
    virtual ~FrameBufferBlock() = default;
    std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

// Decoders depend only on this interface, never on Vulkan.
class FrameBufferAllocator {
public:
    virtual ~FrameBufferAllocator() = default;
    // Thread-safe. At least `size` bytes, 64-byte aligned, or null when the
    // allocator is exhausted (the decoder then uses its own memory).
    virtual std::shared_ptr<FrameBufferBlock> allocate(std::size_t size) = 0;
};
