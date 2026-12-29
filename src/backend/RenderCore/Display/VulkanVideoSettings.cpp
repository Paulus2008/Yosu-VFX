#include "VulkanVideoSettings.h"

#include <QMutex>
#include <QMutexLocker>

#include <atomic>
#include <utility>

namespace {

std::atomic<int> requestedPrecision{static_cast<int>(VulkanWorkingPrecision::Rgba8)};
std::atomic<HdrScreen> requestedHdrScreen{HdrScreen::Automatic};
QMutex lutMutex;
ColorPipelineLuts currentLuts;
EffectChain currentEffects;
quint64 lutSerial = 1;
quint64 effectsSerial = 1;

} // namespace

void VulkanVideoSettings::setWorkingPrecision(VulkanWorkingPrecision precision) {
    requestedPrecision.store(static_cast<int>(precision));
}

VulkanWorkingPrecision VulkanVideoSettings::workingPrecision() {
    return static_cast<VulkanWorkingPrecision>(requestedPrecision.load());
}

void VulkanVideoSettings::setHdrScreen(HdrScreen use) { requestedHdrScreen.store(use); }

HdrScreen VulkanVideoSettings::hdrScreen() { return requestedHdrScreen.load(); }

void VulkanVideoSettings::setColorPipeline(ColorPipelineLuts luts) {
    QMutexLocker locker(&lutMutex);
    currentLuts = std::move(luts);
    ++lutSerial;
}

void VulkanVideoSettings::setWorkingEffects(EffectChain effects) {
    QMutexLocker locker(&lutMutex);
    if (effects == currentEffects) {
        return;
    }
    currentEffects = std::move(effects);
    ++effectsSerial;
}

EffectChain VulkanVideoSettings::workingEffects(quint64* serial) {
    QMutexLocker locker(&lutMutex);
    if (serial) {
        *serial = effectsSerial;
    }
    return currentEffects;
}

ColorPipelineLuts VulkanVideoSettings::colorPipeline(quint64* serial) {
    QMutexLocker locker(&lutMutex);
    if (serial) {
        *serial = lutSerial;
    }
    return currentLuts;
}
