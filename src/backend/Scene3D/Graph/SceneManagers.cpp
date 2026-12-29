#include "SceneManagers.h"

#include <algorithm>
#include <cmath>

namespace {

float valueAt(const std::vector<float>& values, int index, float fallback) {
    return index >= 0 && static_cast<std::size_t>(index) < values.size() ? values[static_cast<std::size_t>(index)]
                                                                         : fallback;
}

int choiceAt(const std::vector<float>& values, int index, int fallback, int count) {
    return std::clamp(static_cast<int>(std::lround(valueAt(values, index, static_cast<float>(fallback)))), 0,
                      count - 1);
}

bool slotInRange(int slot) noexcept { return slot >= 0 && slot < SceneValues::ManagerSlots; }

void set(std::vector<float>* values, int index, float value) {
    if (index >= 0 && static_cast<std::size_t>(index) < values->size()) {
        (*values)[static_cast<std::size_t>(index)] = value;
    }
}

} // namespace

const std::vector<CameraProfile>& cameraProfiles() {
    // Common camera bodies (gate in mm). Anamorphic keeps the squeeze in
    // the pixel aspect, so the picture is desqueezed by the projection.
    static const std::vector<CameraProfile> profiles = {
        {"From camera", 0.0F, 0.0F, 0.0F},
        {"Full Frame (36 x 24)", 36.0F, 24.0F, 1.0F},
        {"Super 35 (24.89 x 18.66)", 24.89F, 18.66F, 1.0F},
        {"ARRI Alexa 35 Open Gate (27.99 x 19.22)", 27.99F, 19.22F, 1.0F},
        {"ARRI Alexa LF Open Gate (36.70 x 25.54)", 36.70F, 25.54F, 1.0F},
        {"APS-C (23.6 x 15.6)", 23.6F, 15.6F, 1.0F},
        {"Micro Four Thirds (17.3 x 13.0)", 17.3F, 13.0F, 1.0F},
        {"Super 16 (12.52 x 7.41)", 12.52F, 7.41F, 1.0F},
        {"Anamorphic 2x (21.95 x 18.6)", 21.95F, 18.6F, 2.0F},
    };
    return profiles;
}

bool managerSlotOn(SceneOp manager, const std::vector<float>& values, int slot) {
    using namespace SceneValues;
    if (!slotInRange(slot)) {
        return false;
    }
    switch (manager) {
    case SceneOp::MeshManager: return choiceAt(values, MeshManagerVisible + slot, 1, 2) == 1;
    case SceneOp::LightManager: return choiceAt(values, LightManagerOn + slot, 1, 2) == 1;
    case SceneOp::CameraManager: return choiceAt(values, cameraSlotValue(slot, CameraSlotOn), 1, 2) == 1;
    default: return false;
    }
}

int activeCameraSlot(const std::vector<float>& values, std::int64_t frame, std::uint64_t usableSlots) {
    using namespace SceneValues;
    static_assert(ManagerSlots <= 64, "a bit per slot");
    for (int slot = 0; slot < ManagerSlots; ++slot) {
        if ((usableSlots & (std::uint64_t{1} << slot)) == 0 || !managerSlotOn(SceneOp::CameraManager, values, slot)) {
            continue;
        }
        const auto start = std::llround(valueAt(values, cameraSlotValue(slot, CameraSlotStart), 0.0F));
        const auto end = std::llround(valueAt(values, cameraSlotValue(slot, CameraSlotEnd), 0.0F));
        if (frame >= start && frame <= end) {
            return slot;
        }
    }
    return -1;
}

void applyManager(SceneOp manager, const std::vector<float>& managerValues, int slot,
                  std::vector<float>* generatorValues) {
    using namespace SceneValues;
    if (!generatorValues) {
        return;
    }
    switch (manager) {
    case SceneOp::MeshManager: {
        // 0 = as mesh, else the mesh's Shading choice plus one.
        const int shading = choiceAt(managerValues, MeshManagerShading, 0, 4);
        if (shading > 0) {
            set(generatorValues, MeshUnlit, static_cast<float>(shading - 1));
        }
        break;
    }
    case SceneOp::LightManager: {
        for (int i = 0; i < 3; ++i) {
            const float tint = std::max(0.0F, valueAt(managerValues, LightManagerTint + i, 1.0F));
            set(generatorValues, LightColor + i, valueAt(*generatorValues, LightColor + i, 1.0F) * tint);
        }
        const float master = std::max(0.0F, valueAt(managerValues, LightManagerIntensity, 1.0F));
        set(generatorValues, LightIntensity, valueAt(*generatorValues, LightIntensity, 1.0F) * master);
        break;
    }
    case SceneOp::CameraManager: {
        if (!slotInRange(slot)) {
            break;
        }
        const std::vector<CameraProfile>& profiles = cameraProfiles();
        const int profile =
            choiceAt(managerValues, cameraSlotValue(slot, CameraSlotProfile), 0, static_cast<int>(profiles.size()));
        if (profile > 0) {
            const CameraProfile& body = profiles[static_cast<std::size_t>(profile)];
            set(generatorValues, FilmbackWidth, body.filmbackWidthMm);
            set(generatorValues, FilmbackHeight, body.filmbackHeightMm);
            set(generatorValues, PixelAspect, body.pixelAspect);
        }
        break;
    }
    default: break;
    }
}
