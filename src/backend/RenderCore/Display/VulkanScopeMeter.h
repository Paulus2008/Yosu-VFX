#pragma once

#include "backend/Color/Signal/VideoScopes.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <memory>
#include <optional>

class GpuColorPipeline;
class GpuVideoFrame;

// What the scopes are to show: the output (after the display transform and the
// legalizer) or the values of the working space, `setup.signal` being that of it.
struct ScopeRequest {
    ScopeSetup setup;
    bool working = false;

    bool operator==(const ScopeRequest& o) const { return setup == o.setup && working == o.working; }
};

// Counts the frame the viewer shows into VideoScopes on the GPU (scopes.comp): every
// pixel, 32-bit float, no picture is read back. One measurement is under way at a
// time and nobody waits for it. One thread (the window's).
class VulkanScopeMeter final {
public:
    explicit VulkanScopeMeter(std::shared_ptr<VulkanContext> context);
    ~VulkanScopeMeter();

    // The measurement that has finished since the last call, if any; then starts the
    // next one if frame, colours or request are not those measured last.
    std::optional<VideoScopes> poll(const std::shared_ptr<const GpuVideoFrame>& frame,
                                    const std::shared_ptr<const GpuColorPipeline>& colors, const ScopeRequest& request);
    // Time of the last measurement on the GPU; 0 if the queue has no clock.
    double milliseconds() const noexcept;
    const QString& error() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
