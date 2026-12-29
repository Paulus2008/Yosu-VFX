#pragma once

#include "OfxPlugin.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// An input of a plugin at another frame than the one it renders.
struct OfxFrameInput {
    std::int32_t clip = 0;   // of OfxPluginInfo::clips
    std::int32_t offset = 0; // in frames
    std::int32_t row = -1;   // of OfxRecipe::pictures
};

// One picture of an OpenFX node, evaluated at a frame: the graph compiler makes it,
// OfxRenderer renders it (EffectMediaRequest::plugin). Data only, like SceneRecipe.
struct OfxRecipe {
    std::shared_ptr<const OfxPluginInfo> plugin;
    std::vector<double> values;     // of the parameters that are no texts, one after the other
    std::vector<std::string> texts; // of those that are
    std::vector<ScenePictureSource> pictures;
    std::vector<std::int32_t> clips; // per input of the plugin its row of `pictures`; -1: open
    std::vector<OfxFrameInput> others;
    double frame = 0.0; // of the source, at the rate of the timeline
    double first = 0.0; // the frame the clip begins with
    double frames = 1.0;
    double rate = 25.0;
    double width = 0.0; // the picture in pixels of the timeline; 0: as it comes
    double height = 0.0;
    std::uint64_t node = 0; // which node of which clip; not in the hash
    std::uint64_t hash = 0;

    void finalize();
};
