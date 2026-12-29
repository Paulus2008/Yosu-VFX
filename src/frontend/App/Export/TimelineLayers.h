#pragma once

#include "App/Timeline/TimelineModel.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Export/Format/ExportLayer.h"

#include <map>
#include <memory>
#include <vector>

// The layers beside the picture that arrive at Media Out in the clips of a
// timeline: those of their EXR files, what Shuffle nodes make and the depth of
// Render 3D. Every frame of a sequence gets all of them; a clip without one
// leaves it empty.
class TimelineLayers final {
public:
    TimelineLayers() = default;
    // Reads the headers of the EXR files.
    TimelineLayers(const TimelineModel& timeline, const FrameRate& rate);

    const std::vector<ExportLayer>& layers() const noexcept { return layers_; }
    // The graph of clip `clipId` with layers()[layer] at Media Out; null if it
    // does not have that layer.
    const EffectStack* graphOf(int clipId, std::size_t layer) const;

private:
    std::vector<ExportLayer> layers_;
    std::map<int, std::vector<std::shared_ptr<const EffectStack>>> graphs_; // by clip, per layer
};
