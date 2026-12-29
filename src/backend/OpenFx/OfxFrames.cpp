#include "OfxFrames.h"

#include "Host/OfxInstance.h"

#include <algorithm>
#include <mutex>

namespace {

// Each is a whole picture in the memory of the GPU.
constexpr std::size_t MostFrames = 32;

struct Asked {
    std::shared_ptr<const OfxPluginInfo> plugin;
    std::unique_ptr<OfxInstance> instance; // null: it cannot be started, the render says why
};

} // namespace

std::vector<OfxFrameInput> ofxFramesNeeded(const OfxRecipe& recipe) {
    static std::mutex mutex;
    static std::vector<Asked> all; // a handful: one per plugin in use
    const std::lock_guard<std::mutex> lock(mutex);
    auto found = std::find_if(all.begin(), all.end(), [&recipe](const Asked& each) { return each.plugin == recipe.plugin; });
    if (found == all.end()) {
        QString error;
        std::unique_ptr<OfxInstance> instance = OfxInstance::create(recipe.plugin, &error);
        found = all.insert(all.end(), {recipe.plugin, std::move(instance)});
    }
    return found->instance ? found->instance->framesNeeded(recipe, MostFrames) : std::vector<OfxFrameInput>();
}
