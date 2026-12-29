#include "SceneHost.h"


#include <mutex>

namespace {

std::mutex& hostMutex() {
    static std::mutex mutex;
    return mutex;
}

std::shared_ptr<const SceneHost>& hostSlot() {
    static std::shared_ptr<const SceneHost> host;
    return host;
}

} // namespace

void SceneHost::setShared(std::shared_ptr<const SceneHost> host) {
    const std::lock_guard<std::mutex> lock(hostMutex());
    hostSlot() = std::move(host);
}

std::shared_ptr<const SceneHost> SceneHost::shared() {
    const std::lock_guard<std::mutex> lock(hostMutex());
    return hostSlot();
}

SceneEvaluation SceneHost::evaluateShared(const SceneRecipe& recipe, CameraOptics* camera) {
    const std::shared_ptr<const SceneHost> host = shared();
    if (host && host->evaluate) {
        if (camera) {
            *camera = host->defaultCamera;
        }
        return host->evaluate(recipe);
    }
    // No host (a tool or test without 3D import): no scene, so no cards are
    // placed; meshes still render through the Render 3D slot as usual.
    if (camera) {
        *camera = CameraOptics();
    }
    SceneEvaluation none;
    none.scene = std::make_shared<const Scene3D>();
    none.messages.emplace_back("no scene host");
    return none;
}
