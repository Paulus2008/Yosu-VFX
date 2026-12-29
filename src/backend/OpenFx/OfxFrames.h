#pragma once

#include "OfxRecipe.h"

// Which other frames of its inputs a plugin with OfxPluginInfo::temporal wants for
// `recipe`. Asks the plugin itself, an instance kept for that beside the one that
// renders. The inputs come without rows. Any thread.
std::vector<OfxFrameInput> ofxFramesNeeded(const OfxRecipe& recipe);
