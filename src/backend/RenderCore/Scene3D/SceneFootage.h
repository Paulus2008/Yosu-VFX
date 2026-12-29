#pragma once

#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <memory>
#include <vector>

struct SceneFootage;

// What a slot of a picture chain (EffectChain::media()) shows: a decoded picture
// or, for a 3D render inside the picture, the footage of that scene.
struct SceneMedia {
    std::shared_ptr<const VideoFrameDescriptor> frame; // null: not there (transparent)
    std::shared_ptr<const SceneFootage> scene;
};

// The footage of the pictures a scene wears: by the rows of
// SceneRecipe::pictures, then by the media slots of their chains. The host
// decodes it; SceneFrameSource makes the pictures of it.
struct SceneFootage {
    std::vector<std::vector<SceneMedia>> pictures;
};
