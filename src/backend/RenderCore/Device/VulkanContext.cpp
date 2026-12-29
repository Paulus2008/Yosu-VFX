#include "VulkanContext.h"

#include "DriverGuard.h"
#include "GpuWatch.h"

#include "backend/Files/ProgramFiles.h"
#include "backend/Memory/MemoryTierManager.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QStringList>
#include <QThread>
#include <QVersionNumber>
#include <QVulkanInstance>
#include <QWindow>

#include <algorithm>
#include <atomic>
#include <limits>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#endif

namespace {

Q_LOGGING_CATEGORY(lcVulkanContext, "fx.video.viewer")

QMutex sharedMutex;
std::weak_ptr<VulkanContext> sharedContext;
QString sharedFailure;

const char* deviceTypeName(VkPhysicalDeviceType type) {
    switch (type) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return "cpu";
    default: return "other";
    }
}

} // namespace

class VulkanContext::Impl final {
public:
    QVulkanInstance instance;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkDevice device = VK_NULL_HANDLE;
    std::uint32_t family = 0;
    VkQueue graphicsQueue = VK_NULL_HANDLE;
    VkQueue uploadQueue = VK_NULL_HANDLE;
    // One lock per VkQueue; both point to graphicsMutex with a single queue.
    QMutex graphicsMutex;
    QMutex uploadMutex;
    bool separateUpload = false;
    VkQueue transferQueue = VK_NULL_HANDLE; // null: copies go to the upload queue
    QMutex transferMutex;
    std::array<std::uint32_t, 2> families{}; // of graphics, of transfers
    // Optional extensions (Vulkan 1.0 device): null / false when absent.
    PFN_vkGetPhysicalDeviceMemoryProperties2KHR memoryProperties2 = nullptr;
    VkPhysicalDeviceFeatures features{};
    bool hdrMetadata = false;
    PFN_vkSetHdrMetadataEXT setHdrMetadata = nullptr;
    bool memoryBudget = false;
    bool countsSharedAsOwn = false;       // VulkanContext::sharedMemoryType()
    std::atomic<std::int64_t> shared{0};  // bytes
    VkPhysicalDeviceDescriptorIndexingFeaturesEXT openLists{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES_EXT};
    VkPhysicalDeviceBufferDeviceAddressFeatures addresses{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR structures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR rayQueries{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    std::array<std::uint8_t, VK_UUID_SIZE> uuid{};
    VkPhysicalDeviceFaultFeaturesEXT faults{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    PFN_vkGetDeviceFaultInfoEXT faultInfo = nullptr;
    std::atomic<bool> lost{false};
    std::atomic<int> untilLost{-1}; // VulkanContext::loseAfter()
    QElapsedTimer clock;
    std::atomic<qint64> refused{-1}; // ms of `clock`
    // The last pieces of work, for DriverGuard::Loss.
    struct Work {
        const char* name = "";
        qint64 at = 0;
    };
    QMutex workMutex;
    std::array<Work, 6> works{};
    std::size_t nextWork = 0;
#if defined(_WIN32)
    PFN_vkGetMemoryWin32HandleKHR memoryHandle = nullptr;
#endif

    QMutex& lockFor(Queue queue) {
        if (queue == Queue::Transfer && transferQueue) {
            return transferMutex;
        }
        return queue != Queue::Graphics && separateUpload ? uploadMutex : graphicsMutex;
    }
    VkQueue queueFor(Queue queue) const {
        return queue == Queue::Transfer && transferQueue ? transferQueue : queue != Queue::Graphics ? uploadQueue : graphicsQueue;
    }

    // Adds what the device offers of memory budget, open lists, rays and memory sharing;
    // true if memory can be shared. What the device demands (MoltenVK) is added as well.
    bool selectOptionalExtensions(std::vector<const char*>* extensions) {
        const VkInstance handle = instance.vkInstance();
        const QByteArrayList enabled = instance.extensions();
        std::uint32_t count = 0;
        vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> offered(count);
        vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, offered.data());
        const auto offers = [&offered](const char* name) {
            return std::any_of(offered.begin(), offered.end(), [name](const VkExtensionProperties& entry) {
                return qstrcmp(entry.extensionName, name) == 0;
            });
        };
        // Vulkan on top of Metal says with it that not all of Vulkan is there; a device
        // that offers it must be created with it.
        constexpr const char* PortabilitySubset = "VK_KHR_portability_subset";
        if (offers(PortabilitySubset)) {
            extensions->push_back(PortabilitySubset);
        }
        hdrMetadata = enabled.contains(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME) && offers(VK_EXT_HDR_METADATA_EXTENSION_NAME);
        if (hdrMetadata) {
            extensions->push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
        }
        if (!enabled.contains(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME)) {
            return false;
        }
        memoryProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2KHR>(
            vkGetInstanceProcAddr(handle, "vkGetPhysicalDeviceMemoryProperties2KHR"));
        memoryBudget = memoryProperties2 && offers(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        VkPhysicalDeviceProperties made{};
        vkGetPhysicalDeviceProperties(physicalDevice, &made);
        countsSharedAsOwn = made.vendorID == 0x10DE;
        if (memoryBudget) {
            extensions->push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        }
        const auto features2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2KHR>(vkGetInstanceProcAddr(handle, "vkGetPhysicalDeviceFeatures2KHR"));
        if (features2 && offers(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME) && offers(VK_KHR_MAINTENANCE3_EXTENSION_NAME)) {
            VkPhysicalDeviceDescriptorIndexingFeaturesEXT can{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES_EXT};
            VkPhysicalDeviceFeatures2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            all.pNext = &can;
            features2(physicalDevice, &all);
            if (can.shaderSampledImageArrayNonUniformIndexing && can.shaderStorageBufferArrayNonUniformIndexing && can.runtimeDescriptorArray &&
                can.descriptorBindingVariableDescriptorCount && can.descriptorBindingPartiallyBound) {
                openLists.shaderSampledImageArrayNonUniformIndexing = openLists.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
                openLists.runtimeDescriptorArray = openLists.descriptorBindingVariableDescriptorCount = openLists.descriptorBindingPartiallyBound = VK_TRUE;
                extensions->push_back(VK_KHR_MAINTENANCE3_EXTENSION_NAME);
                extensions->push_back(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);
            }
        }
        // A 1.0 instance may not use more of a device than 1.0.
        const bool modern = instance.apiVersion() >= QVersionNumber(1, 2) && properties.apiVersion >= VK_API_VERSION_1_2;
        if (features2 && modern && openLists.runtimeDescriptorArray && offers(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
            offers(VK_KHR_RAY_QUERY_EXTENSION_NAME) && offers(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME)) {
            VkPhysicalDeviceRayQueryFeaturesKHR queries = rayQueries;
            VkPhysicalDeviceAccelerationStructureFeaturesKHR trees = structures;
            VkPhysicalDeviceBufferDeviceAddressFeatures places = addresses;
            VkPhysicalDeviceFeatures2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            all.pNext = &queries;
            queries.pNext = &trees;
            trees.pNext = &places;
            features2(physicalDevice, &all);
            if (queries.rayQuery && trees.accelerationStructure && places.bufferDeviceAddress) {
                rayQueries.rayQuery = structures.accelerationStructure = addresses.bufferDeviceAddress = VK_TRUE;
                rayQueries.pNext = &structures;
                structures.pNext = &addresses;
                addresses.pNext = &openLists;
                extensions->push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
                extensions->push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
                extensions->push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
            }
        }
        if (features2 && offers(VK_EXT_DEVICE_FAULT_EXTENSION_NAME)) {
            VkPhysicalDeviceFaultFeaturesEXT can{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
            VkPhysicalDeviceFeatures2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            all.pNext = &can;
            features2(physicalDevice, &all);
            if (can.deviceFault) {
                faults.deviceFault = VK_TRUE;
                extensions->push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
            }
        }
#if defined(_WIN32)
        const auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
            vkGetInstanceProcAddr(handle, "vkGetPhysicalDeviceProperties2KHR"));
        if (properties2 && enabled.contains(VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME) &&
            offers(VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME) &&
            offers(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME)) {
            VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
            VkPhysicalDeviceProperties2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
            all.pNext = &id;
            properties2(physicalDevice, &all);
            std::copy(std::begin(id.deviceUUID), std::end(id.deviceUUID), uuid.begin());
            extensions->push_back(VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME);
            extensions->push_back(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
            return true;
        }
#endif
        return false;
    }
};

VulkanContext::VulkanContext()
    : impl_(std::make_unique<Impl>()) {}

VulkanContext::~VulkanContext() {
    if (impl_->device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(impl_->device);
        vkDestroyDevice(impl_->device, nullptr);
    }
    impl_->instance.destroy();
}

std::shared_ptr<VulkanContext> VulkanContext::shared(QString* error) {
    QMutexLocker locker(&sharedMutex);
    if (std::shared_ptr<VulkanContext> existing = sharedContext.lock(); existing && !existing->isLost()) {
        return existing;
    }
    const bool crashed = DriverGuard::instance().generation() > 0;
    if (crashed && QCoreApplication::instance() && QThread::currentThread() != QCoreApplication::instance()->thread()) {
        if (error) {
            *error = QObject::tr("The graphics driver has crashed and is not back yet.");
        }
        return {};
    }
    static qint64 notBefore = 0; // ms since the epoch
    if (crashed) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now < std::max(notBefore, DriverGuard::instance().last().at + DriverGuard::instance().pauseMs())) {
            if (error) {
                *error = QObject::tr("The graphics driver has crashed and is not back yet.");
            }
            return {};
        }
        notBefore = now + 2000; // should this one fail
    }
    if (!sharedFailure.isEmpty()) {
        if (error) {
            *error = sharedFailure;
        }
        return {};
    }
    std::shared_ptr<VulkanContext> context(new VulkanContext);
    QString reason;
    if (!context->initialize(&reason)) {
        sharedFailure = crashed ? QString() : reason; // a driver that crashed comes back
        qCWarning(lcVulkanContext).noquote() << "Vulkan unavailable:" << reason;
        if (error) {
            *error = reason;
        }
        return {};
    }
    sharedContext = context;
    notBefore = 0;
    return context;
}

bool VulkanContext::initialize(QString* error) {
    Impl& d = *impl_;
#if defined(Q_OS_MACOS)
    // The loader in the bundle; it finds MoltenVK through Resources/vulkan/icd.d. Qt makes
    // the CAMetalLayer of a window and its surface (VK_EXT_metal_surface).
    const QString loader = QCoreApplication::applicationDirPath() + QStringLiteral("/../Frameworks/libvulkan.1.dylib");
    if (!qEnvironmentVariableIsSet("QT_VULKAN_LIB") && QFile::exists(loader)) {
        qputenv("QT_VULKAN_LIB", QFile::encodeName(loader));
    }
#endif
    // 1.0 is enough; ray queries want 1.2, which a loader of 1.0 would refuse.
    d.instance.setApiVersion(d.instance.supportedApiVersion() >= QVersionNumber(1, 2) ? QVersionNumber(1, 2) : QVersionNumber(1, 0));
    // Unknown ones are dropped by Qt.
    d.instance.setExtensions({VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
                              VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
                              VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME});
    if (!d.instance.create()) {
        *error = QStringLiteral("Could not create a Vulkan instance (error %1).")
                     .arg(static_cast<int>(d.instance.errorCode()));
        return false;
    }

    std::uint32_t count = 0;
    vkEnumeratePhysicalDevices(d.instance.vkInstance(), &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(d.instance.vkInstance(), &count, devices.data());

    // Prefer a discrete GPU with a graphics+compute family and swapchains.
    int bestScore = -1;
    for (std::uint32_t index = 0; index < count; ++index) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(devices[index], &properties);
        qCInfo(lcVulkanContext).nospace() << "Vulkan device " << index << ": "
                                          << properties.deviceName << " ("
                                          << deviceTypeName(properties.deviceType) << ")";
        std::uint32_t extensionCount = 0;
        vkEnumerateDeviceExtensionProperties(devices[index], nullptr, &extensionCount, nullptr);
        std::vector<VkExtensionProperties> extensions(extensionCount);
        vkEnumerateDeviceExtensionProperties(devices[index], nullptr, &extensionCount,
                                             extensions.data());
        bool swapchain = false;
        for (const VkExtensionProperties& extension : extensions) {
            swapchain = swapchain ||
                        qstrcmp(extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
        }
        std::uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devices[index], &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(devices[index], &familyCount, families.data());
        int family = -1;
        for (std::uint32_t candidate = 0; candidate < familyCount; ++candidate) {
            const VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
            if ((families[candidate].queueFlags & required) == required) {
                family = static_cast<int>(candidate);
                break;
            }
        }
        if (!swapchain || family < 0) {
            continue;
        }
        const int score =
            properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3
            : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (score > bestScore) {
            bestScore = score;
            d.physicalDevice = devices[index];
            d.properties = properties;
            d.family = static_cast<std::uint32_t>(family);
            d.separateUpload = families[static_cast<std::size_t>(family)].queueCount > 1;
            d.families = {d.family, d.family};
            for (std::uint32_t other = 0; other < familyCount; ++other) {
                constexpr VkQueueFlags Kinds = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT | VK_QUEUE_VIDEO_DECODE_BIT_KHR | VK_QUEUE_VIDEO_ENCODE_BIT_KHR;
                if ((families[other].queueFlags & Kinds) == VK_QUEUE_TRANSFER_BIT) {
                    d.families[1] = other;
                    break;
                }
            }
        }
    }
    if (d.physicalDevice == VK_NULL_HANDLE) {
        *error = QStringLiteral("No Vulkan device with graphics, compute and swapchain support.");
        return false;
    }
    vkGetPhysicalDeviceMemoryProperties(d.physicalDevice, &d.memory);

    const float priorities[] = {1.0F, 1.0F};
    VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queueInfo.queueFamilyIndex = d.family;
    queueInfo.queueCount = d.separateUpload ? 2 : 1;
    queueInfo.pQueuePriorities = priorities;
    std::vector<VkDeviceQueueCreateInfo> queues{queueInfo};
    if (d.families[1] != d.families[0]) {
        queueInfo.queueFamilyIndex = d.families[1];
        queueInfo.queueCount = 1;
        queues.push_back(queueInfo);
    }
    std::vector<const char*> extensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    const bool sharing = d.selectOptionalExtensions(&extensions);
    VkPhysicalDeviceFeatures offered{};
    vkGetPhysicalDeviceFeatures(d.physicalDevice, &offered);
    d.features.samplerAnisotropy = offered.samplerAnisotropy;
    d.features.sampleRateShading = offered.sampleRateShading;
    d.features.fillModeNonSolid = offered.fillModeNonSolid;
    d.features.independentBlend = offered.independentBlend;
    d.features.fragmentStoresAndAtomics = offered.fragmentStoresAndAtomics;
    d.features.shaderSampledImageArrayDynamicIndexing = offered.shaderSampledImageArrayDynamicIndexing;
    d.features.shaderStorageBufferArrayDynamicIndexing = offered.shaderStorageBufferArrayDynamicIndexing;
    VkDeviceCreateInfo deviceInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    deviceInfo.pNext = d.rayQueries.rayQuery ? static_cast<const void*>(&d.rayQueries) : d.openLists.runtimeDescriptorArray ? &d.openLists : nullptr;
    if (d.faults.deviceFault) {
        d.faults.pNext = const_cast<void*>(deviceInfo.pNext);
        deviceInfo.pNext = &d.faults;
    }
    deviceInfo.pEnabledFeatures = &d.features;
    deviceInfo.queueCreateInfoCount = static_cast<std::uint32_t>(queues.size());
    deviceInfo.pQueueCreateInfos = queues.data();
    deviceInfo.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    deviceInfo.ppEnabledExtensionNames = extensions.data();
    const VkResult result = vkCreateDevice(d.physicalDevice, &deviceInfo, nullptr, &d.device);
    if (result != VK_SUCCESS) {
        *error = vkFailure("vkCreateDevice", result);
        return false;
    }
    d.clock.start();
    if (d.faults.deviceFault) {
        d.faultInfo = reinterpret_cast<PFN_vkGetDeviceFaultInfoEXT>(vkGetDeviceProcAddr(d.device, "vkGetDeviceFaultInfoEXT"));
    }
    if (d.hdrMetadata) {
        d.setHdrMetadata = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(vkGetDeviceProcAddr(d.device, "vkSetHdrMetadataEXT"));
    }
#if defined(_WIN32)
    if (sharing) {
        d.memoryHandle = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(
            vkGetDeviceProcAddr(d.device, "vkGetMemoryWin32HandleKHR"));
    }
#else
    Q_UNUSED(sharing);
#endif
    vkGetDeviceQueue(d.device, d.family, 0, &d.graphicsQueue);
    if (d.separateUpload) {
        vkGetDeviceQueue(d.device, d.family, 1, &d.uploadQueue);
    } else {
        d.uploadQueue = d.graphicsQueue;
    }
    if (d.families[1] != d.families[0]) {
        vkGetDeviceQueue(d.device, d.families[1], 0, &d.transferQueue);
    }
    qCInfo(lcVulkanContext).nospace()
        << "Shared Vulkan device: " << d.properties.deviceName << ", queue family "
        << d.family << (d.separateUpload ? ", separate upload queue" : ", one queue")
        << (d.transferQueue ? ", transfer queue" : "");
    return true;
}

QVulkanInstance* VulkanContext::instance() const noexcept { return &impl_->instance; }
PFN_vkSetHdrMetadataEXT VulkanContext::setHdrMetadata() const noexcept { return impl_->setHdrMetadata; }
VkPhysicalDevice VulkanContext::physicalDevice() const noexcept { return impl_->physicalDevice; }
VkDevice VulkanContext::device() const noexcept { return impl_->device; }
std::uint32_t VulkanContext::queueFamily() const noexcept { return impl_->family; }
std::uint32_t VulkanContext::transferFamily() const noexcept { return impl_->families[1]; }
void VulkanContext::shareWithTransfer(VkBufferCreateInfo* info) const noexcept {
    const bool several = impl_->families[0] != impl_->families[1];
    info->sharingMode = several ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
    info->queueFamilyIndexCount = several ? 2 : 0;
    info->pQueueFamilyIndices = several ? impl_->families.data() : nullptr;
}
const VkPhysicalDeviceLimits& VulkanContext::limits() const noexcept {
    return impl_->properties.limits;
}
const VkPhysicalDeviceFeatures& VulkanContext::features() const noexcept {
    return impl_->features;
}

bool VulkanContext::hasOpenLists() const noexcept { return impl_->openLists.runtimeDescriptorArray == VK_TRUE; }

bool VulkanContext::hasRayQueries() const noexcept { return impl_->rayQueries.rayQuery == VK_TRUE; }

bool VulkanContext::hasSeparateUploadQueue() const noexcept { return impl_->separateUpload; }

QString VulkanContext::deviceName() const {
    return QString::fromUtf8(impl_->properties.deviceName);
}

VkResult VulkanContext::submit(Queue queue, const VkSubmitInfo& info, VkFence fence, const char* work) {
    Impl& d = *impl_;
    if (int left = d.untilLost.load(); left >= 0 && d.untilLost.fetch_sub(1) == 0) {
        loseAfter(0);
    }
    if (isLost()) {
        return VK_ERROR_DEVICE_LOST;
    }
    {
        QMutexLocker noting(&d.workMutex);
        d.works[d.nextWork++ % d.works.size()] = {work, d.clock.elapsed()};
    }
    VkResult result = VK_SUCCESS;
    {
        QMutexLocker locker(&d.lockFor(queue));
        result = vkQueueSubmit(d.queueFor(queue), 1, &info, fence);
    }
    return seen(result);
}

VkResult VulkanContext::wait(VkFence fence) {
    if (isLost()) {
        return VK_ERROR_DEVICE_LOST;
    }
    QElapsedTimer waiting;
    waiting.start();
    // Never without an end: after a crash some fences are not signalled any more, and it may
    // be another thread that is told of the loss.
    constexpr std::uint64_t LookNs = 500'000'000;
    constexpr int LooksToAsk = 4; // more often than Windows gives up
    constexpr int LooksToTell = static_cast<int>(GpuWatch::StallSeconds * 1e9 / static_cast<double>(LookNs));
    bool told = false;
    VkResult result = VK_TIMEOUT;
    for (int looks = 1; result == VK_TIMEOUT && !isLost(); ++looks) {
        result = vkWaitForFences(impl_->device, 1, &fence, VK_TRUE, LookNs);
        if (result == VK_TIMEOUT && looks % LooksToAsk == 0) {
            result = asked() == VK_ERROR_DEVICE_LOST ? VK_ERROR_DEVICE_LOST : result;
        }
        if (result == VK_TIMEOUT && looks == LooksToTell) {
            constexpr std::uint64_t Full = std::uint64_t(256) << 20;
            const GpuWatch::Stall stall{GpuWatch::StallSeconds, availableDeviceMemory() < Full};
            qCWarning(lcVulkanContext).noquote() << GpuWatch::describe(stall);
            GpuWatch::instance().stalled(stall);
            told = true;
        }
    }
    if (told) {
        GpuWatch::instance().wentOn();
    }
    return seen(isLost() ? VK_ERROR_DEVICE_LOST : result, static_cast<double>(waiting.elapsed()));
}

VkResult VulkanContext::status(VkFence fence) {
    return isLost() ? VK_ERROR_DEVICE_LOST : seen(vkGetFenceStatus(impl_->device, fence));
}

bool VulkanContext::isLost() const noexcept { return impl_->lost.load(std::memory_order_acquire); }

// An empty submission: a lost device refuses it. Not while somebody else has the queue.
VkResult VulkanContext::asked() {
    Impl& d = *impl_;
    if (!d.graphicsMutex.tryLock()) {
        return VK_NOT_READY;
    }
    const VkResult result = vkQueueSubmit(d.graphicsQueue, 0, nullptr, VK_NULL_HANDLE);
    d.graphicsMutex.unlock();
    return result;
}

void VulkanContext::noteRefusal() {
    impl_->refused.store(impl_->clock.elapsed(), std::memory_order_relaxed);
    if (!isLost()) {
        seen(asked()); // a device that is gone refuses memory, too
    }
}

void VulkanContext::loseAfter(int submissions) {
    if (submissions > 0) {
        impl_->untilLost.store(submissions);
        return;
    }
    waitIdle(); // it works in truth: nothing may still run when its users let go
    seen(VK_ERROR_DEVICE_LOST);
}

// The first to see a loss finds out what there is to know of it and reports it.
VkResult VulkanContext::seen(VkResult result, double waitedMs) {
    Impl& d = *impl_;
    if (result != VK_ERROR_DEVICE_LOST || d.lost.exchange(true, std::memory_order_acq_rel)) {
        return result;
    }
    constexpr double HangMs = 1500.0; // Windows gives up after 2 s
    constexpr qint64 RefusedMs = 5000;
    DriverGuard::Loss loss;
    const qint64 now = d.clock.elapsed();
    const qint64 refused = d.refused.load(std::memory_order_relaxed);
    loss.cause = refused >= 0 && now - refused < RefusedMs ? DriverGuard::Cause::Memory : waitedMs >= HangMs ? DriverGuard::Cause::Hang : DriverGuard::Cause::Unknown;
    loss.device = deviceName();
    {
        QMutexLocker noting(&d.workMutex);
        QStringList works;
        for (std::size_t back = 1; back <= std::min(d.nextWork, d.works.size()); ++back) {
            const Impl::Work& work = d.works[(d.nextWork - back) % d.works.size()];
            works << QStringLiteral("%1 (%2 ms before)").arg(QLatin1String(*work.name ? work.name : "other work")).arg(now - work.at);
        }
        loss.work = works.join(QStringLiteral(", "));
    }
    if (d.faultInfo) {
        VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
        if (d.faultInfo(d.device, &counts, nullptr) == VK_SUCCESS) {
            std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
            std::vector<VkDeviceFaultVendorInfoEXT> vendor(counts.vendorInfoCount);
            counts.vendorBinarySize = 0;
            VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
            info.pAddressInfos = addresses.data();
            info.pVendorInfos = vendor.data();
            if (d.faultInfo(d.device, &counts, &info) >= VK_SUCCESS) {
                QStringList texts{QString::fromUtf8(info.description)};
                for (std::uint32_t i = 0; i < counts.vendorInfoCount; ++i) {
                    texts << QString::fromUtf8(vendor[i].description);
                }
                texts.removeAll(QString());
                loss.driver = texts.join(QStringLiteral("; "));
            }
        }
    }
    static constexpr const char* Causes[] = {"unknown", "a piece of work took too long", "too little memory on the GPU"};
    qCCritical(lcVulkanContext).noquote() << "The graphics driver crashed on" << loss.device << "- cause:" << Causes[static_cast<int>(loss.cause)]
                                          << "- last work:" << loss.work << (loss.driver.isEmpty() ? QString() : QStringLiteral("- driver: ") + loss.driver);
    DriverGuard::instance().report(std::move(loss));
    return result;
}

VkResult VulkanContext::present(const VkPresentInfoKHR& info) {
    if (isLost()) {
        return VK_ERROR_DEVICE_LOST;
    }
    VkResult result = VK_SUCCESS;
    {
        QMutexLocker locker(&impl_->graphicsMutex);
        result = vkQueuePresentKHR(impl_->graphicsQueue, &info);
    }
    return seen(result);
}

void VulkanContext::waitGraphics() {
    QMutexLocker locker(&impl_->graphicsMutex);
    vkQueueWaitIdle(impl_->graphicsQueue);
}

void VulkanContext::waitIdle() {
    QMutexLocker graphics(&impl_->graphicsMutex);
    if (impl_->transferQueue) {
        QMutexLocker transfer(&impl_->transferMutex);
        vkQueueWaitIdle(impl_->transferQueue);
    }
    if (impl_->separateUpload) {
        QMutexLocker upload(&impl_->uploadMutex);
        vkQueueWaitIdle(impl_->uploadQueue);
    }
    vkQueueWaitIdle(impl_->graphicsQueue);
}

bool VulkanContext::supportsPresent(QWindow* window) const {
    return impl_->instance.supportsPresent(impl_->physicalDevice, impl_->family, window);
}

std::uint32_t VulkanContext::findMemoryType(std::uint32_t typeBits,
                                            VkMemoryPropertyFlags required,
                                            VkMemoryPropertyFlags preferred) const {
    std::uint32_t fallback = std::numeric_limits<std::uint32_t>::max();
    for (std::uint32_t index = 0; index < impl_->memory.memoryTypeCount; ++index) {
        if ((typeBits & (1U << index)) == 0) {
            continue;
        }
        const VkMemoryPropertyFlags flags = impl_->memory.memoryTypes[index].propertyFlags;
        if ((flags & required) != required) {
            continue;
        }
        if ((flags & preferred) == preferred) {
            return index;
        }
        if (fallback == std::numeric_limits<std::uint32_t>::max()) {
            fallback = index;
        }
    }
    return fallback;
}

VkMemoryPropertyFlags VulkanContext::memoryTypeFlags(std::uint32_t type) const {
    return type < impl_->memory.memoryTypeCount
        ? impl_->memory.memoryTypes[type].propertyFlags : 0;
}

std::uint64_t VulkanContext::deviceMemory() const {
    std::uint64_t most = 0;
    for (std::uint32_t heap = 0; heap < impl_->memory.memoryHeapCount; ++heap) {
        const VkMemoryHeap& own = impl_->memory.memoryHeaps[heap];
        most = (own.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0 ? std::max<std::uint64_t>(most, own.size) : most;
    }
    return most;
}
std::uint64_t VulkanContext::availableDeviceMemory() const {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    if (impl_->memoryBudget) {
        VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
        properties.pNext = &budget;
        impl_->memoryProperties2(impl_->physicalDevice, &properties);
    }
    std::uint64_t available = 0;
    for (std::uint32_t heap = 0; heap < impl_->memory.memoryHeapCount; ++heap) {
        if ((impl_->memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0) {
            continue;
        }
        std::uint64_t used = budget.heapUsage[heap];
        if (impl_->countsSharedAsOwn) {
            used -= std::min(used, static_cast<std::uint64_t>(impl_->shared.load())); // makes way
        }
        const std::uint64_t free = !impl_->memoryBudget ? impl_->memory.memoryHeaps[heap].size
            : budget.heapBudget[heap] > used ? budget.heapBudget[heap] - used : 0;
        available = std::max(available, free);
    }
    return available;
}

std::uint32_t VulkanContext::sharedMemoryType(std::uint32_t typeBits) const {
    for (std::uint32_t type = 0; type < impl_->memory.memoryTypeCount; ++type) {
        if ((typeBits & (1U << type)) != 0 && (impl_->memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0) {
            return type;
        }
    }
    return UINT32_MAX;
}

void VulkanContext::countShared(std::int64_t bytes) { impl_->shared += bytes; }

std::uint64_t VulkanContext::availableSharedMemory() const {
    constexpr std::uint64_t Spared = std::uint64_t(3) << 30; // for this program and all others
    if (!impl_->memoryBudget) {
        return 0;
    }
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    properties.pNext = &budget;
    impl_->memoryProperties2(impl_->physicalDevice, &properties);
    std::uint64_t available = 0;
    std::uint64_t staying = 0; // still on the GPU, but may have to go here
    for (std::uint32_t heap = 0; heap < impl_->memory.memoryHeapCount; ++heap) {
        if (impl_->countsSharedAsOwn && (impl_->memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
            const std::uint64_t over = budget.heapUsage[heap] - std::min(budget.heapUsage[heap], budget.heapBudget[heap]);
            const auto shared = static_cast<std::uint64_t>(impl_->shared.load());
            staying = std::max(staying, shared - std::min(shared, over));
        }
        if ((impl_->memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0 && budget.heapBudget[heap] > budget.heapUsage[heap]) {
            available = std::max<std::uint64_t>(available, budget.heapBudget[heap] - budget.heapUsage[heap]);
        }
    }
    const std::uint64_t free = MemoryTierManager::freeHostMemory();
    return std::min(available, free > Spared + staying ? free - Spared - staying : 0);
}

bool VulkanContext::canShareMemory() const noexcept {
#if defined(_WIN32)
    return impl_->memoryHandle != nullptr;
#else
    return false;
#endif
}

void* VulkanContext::sharedHandle(VkDeviceMemory memory) const {
#if defined(_WIN32)
    if (impl_->memoryHandle) {
        VkMemoryGetWin32HandleInfoKHR info{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
        info.memory = memory;
        info.handleType = SharedHandleType;
        HANDLE handle = nullptr;
        if (impl_->memoryHandle(impl_->device, &info, &handle) == VK_SUCCESS) {
            return handle;
        }
    }
#else
    Q_UNUSED(memory);
#endif
    return nullptr;
}

std::array<std::uint8_t, VK_UUID_SIZE> VulkanContext::deviceUuid() const noexcept { return impl_->uuid; }

QByteArray VulkanContext::loadShader(const QString& fileName, QString* error) const {
    QFile file(ProgramFiles::resource(QStringLiteral("shaders/") + fileName));
    if (!file.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("Could not load Vulkan shader: %1").arg(file.fileName());
        return {};
    }
    QByteArray bytes = file.readAll();
    if (bytes.isEmpty() || bytes.size() % 4 != 0) {
        *error = QStringLiteral("Vulkan shader %1 has an invalid SPIR-V size.").arg(fileName);
        return {};
    }
    return bytes;
}

VkShaderModule VulkanContext::createShaderModule(const QByteArray& code,
                                                 QString* error) const {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = static_cast<std::size_t>(code.size());
    info.pCode = reinterpret_cast<const std::uint32_t*>(code.constData());
    VkShaderModule module = VK_NULL_HANDLE;
    const VkResult result = vkCreateShaderModule(impl_->device, &info, nullptr, &module);
    if (result != VK_SUCCESS) {
        *error = vkFailure("vkCreateShaderModule", result);
    }
    return module;
}

QString VulkanContext::vkFailure(const char* operation, VkResult result) {
    return QStringLiteral("%1 failed with Vulkan error %2")
        .arg(QString::fromLatin1(operation))
        .arg(static_cast<int>(result));
}
