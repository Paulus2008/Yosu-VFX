#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

// Fixed measuring points for the hot paths, CPU and GPU in one table.
//
// A probe is an enum value, not a string: recording is four relaxed atomic
// operations on a static table (no allocation, no lock, any thread), cheap
// enough to stay in release builds. CPU probes are scoped timers
// (ScopedProbe); GPU probes are fed by the Vulkan code from timestamp
// queries (VulkanContext::timestampPeriod), so GPU time is measured on the
// GPU, not as the CPU's wait.
//
// Read with perf::stats(); the Simplified View shows the table (key P).
enum class Probe : std::uint8_t {
    SceneViews = 0,   // MainWindow::updateSceneViews (when it does work)
    GraphCompile,     // EffectStack::sceneAtOutput inside it
    SceneEvaluate,    // recipe -> Scene3D + world matrices (Simplified View)
    PreviewRecord,    // frame data + command recording + submit (CPU)
    PreviewConvert,   // fence wait + half -> RGB32 table conversion (CPU)
    GpuPreview,       // the preview render on the GPU
    GpuSceneRender,   // renderToDevice (Final Render / export 3D pass) on the GPU
    GpuUpload,        // viewer frame upload + conversion on the GPU
    GpuEffects,       // effect passes of an exported frame on the GPU
    LaneIndex,        // TimelineLanes built anew
    HistoryRecord,    // TimelineHistory: what changed since the last record
    InspectorShow,    // MainWindow::refreshClipInspector
    EffectPanels,     // MainWindow::refreshEffectPanels
    FrameCompose,     // the shown picture composed (graph, looks, media)
    DecoderReuse,     // a media decoder taken from one video for another
    Count
};

struct ProbeStats {
    std::uint64_t count = 0;
    std::uint64_t totalNs = 0;
    std::uint64_t lastNs = 0;
    std::uint64_t maxNs = 0;
    double averageMs() const noexcept { return count ? static_cast<double>(totalNs) / count / 1e6 : 0.0; }
    double lastMs() const noexcept { return static_cast<double>(lastNs) / 1e6; }
};

namespace perf {

inline constexpr std::size_t ProbeCount = static_cast<std::size_t>(Probe::Count);

struct Slot {
    std::atomic<std::uint64_t> count{0};
    std::atomic<std::uint64_t> totalNs{0};
    std::atomic<std::uint64_t> lastNs{0};
    std::atomic<std::uint64_t> maxNs{0};
};

inline std::array<Slot, ProbeCount>& table() {
    static std::array<Slot, ProbeCount> entries;
    return entries;
}

inline void record(Probe probe, std::uint64_t nanoseconds) {
    Slot& slot = table()[static_cast<std::size_t>(probe)];
    slot.count.fetch_add(1, std::memory_order_relaxed);
    slot.totalNs.fetch_add(nanoseconds, std::memory_order_relaxed);
    slot.lastNs.store(nanoseconds, std::memory_order_relaxed);
    std::uint64_t previous = slot.maxNs.load(std::memory_order_relaxed);
    while (nanoseconds > previous &&
           !slot.maxNs.compare_exchange_weak(previous, nanoseconds, std::memory_order_relaxed)) {
    }
}

inline ProbeStats stats(Probe probe) {
    const Slot& slot = table()[static_cast<std::size_t>(probe)];
    ProbeStats out;
    out.count = slot.count.load(std::memory_order_relaxed);
    out.totalNs = slot.totalNs.load(std::memory_order_relaxed);
    out.lastNs = slot.lastNs.load(std::memory_order_relaxed);
    out.maxNs = slot.maxNs.load(std::memory_order_relaxed);
    return out;
}

inline void reset() {
    for (Slot& slot : table()) {
        slot.count = 0;
        slot.totalNs = 0;
        slot.lastNs = 0;
        slot.maxNs = 0;
    }
}

inline const char* name(Probe probe) {
    static constexpr const char* names[ProbeCount] = {
        "scene views", "graph compile", "scene evaluate", "preview record",
        "preview convert", "GPU preview", "GPU 3D render", "GPU upload",
        "GPU effects", "lane index", "history record", "inspector",
        "effect panels", "frame compose", "decoder reuse"};
    const auto index = static_cast<std::size_t>(probe);
    return index < ProbeCount ? names[index] : "?";
}

} // namespace perf

// Records the time from construction to destruction into `probe`.
class ScopedProbe final {
public:
    explicit ScopedProbe(Probe probe) noexcept : probe_(probe), start_(std::chrono::steady_clock::now()) {}
    ~ScopedProbe() {
        const auto elapsed = std::chrono::steady_clock::now() - start_;
        perf::record(probe_, static_cast<std::uint64_t>(
                                 std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()));
    }
    ScopedProbe(const ScopedProbe&) = delete;
    ScopedProbe& operator=(const ScopedProbe&) = delete;

private:
    Probe probe_;
    std::chrono::steady_clock::time_point start_;
};
