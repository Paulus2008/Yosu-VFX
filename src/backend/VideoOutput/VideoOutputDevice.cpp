#include "VideoOutputDevice.h"

#include "Devices/LoopbackDevice.h"
#include "Devices/NdiDevice.h"

std::vector<std::shared_ptr<VideoOutputDevice>> VideoOutputDevice::all() {
    std::vector<std::shared_ptr<VideoOutputDevice>> devices;
    if (std::shared_ptr<VideoOutputDevice> ndi = NdiDevice::installed()) {
        devices.push_back(std::move(ndi));
    }
    devices.push_back(std::make_shared<LoopbackDevice>());
    return devices;
}
