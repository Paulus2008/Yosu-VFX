#pragma once

#include "AnalysisRequest.h"
#include "FootageReaders.h"
#include "FrameAnalyses.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

// The mask wired into the Mask port of a tracker, for its analysis: shapes and
// splines, keys, AI mattes, anything the CPU reference of the effects computes
// from the footage. Pictures are read at the size of the analysis, by decoders
// of its own.
//
// Made on the GUI thread; weights() then belongs to one worker.
class FootageMask final {
public:
    // The footage behind a path (empty = the clip's own); nullopt: unknown.
    using Footage = std::function<std::optional<AnalysisFootage>(const QString& path)>;

    // Null if nothing is wired into the Mask port of `nodeId`.
    static std::shared_ptr<FootageMask> of(const EffectStack& stack, int nodeId, const Footage& footage);

    // The alpha of the mask at `frame` (of the clip's source), w * h values in
    // 0..1. Throws std::runtime_error with the reason if a picture is missing.
    std::vector<float> weights(std::int64_t frame, int width, int height);
    // Changes with everything the mask is computed from.
    std::uint64_t key(std::int64_t frame) const;

private:
    explicit FootageMask(EffectStack masks);
    EffectChain chainAt(std::int64_t frame) const;
    QImage pictureOf(const EffectMediaRequest& request, int height);
    QImage footageAt(const QString& path, std::int64_t frame, int height);

    EffectStack masks_; // the mask on Media Out
    bool readsClip_ = false;
    std::map<QString, AnalysisFootage> footage_;
    FootageReaders readers_;
    FrameAnalyses analyses_;
};
