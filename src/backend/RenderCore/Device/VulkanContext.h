#pragma once

#include <vulkan/vulkan.h>

#include <QByteArray>
#include <QString>

#include <array>
#include <cstdint>
#include <memory>

class QVulkanInstance;
class QWindow;

// The one Vulkan instance and device of the process. Every viewer window,
// the frame uploader and the host frame pool share it, so a decoded frame is
// uploaded and converted once no matter how many viewports show it.
//
// Queue access is serialized internally: the upload worker submits from its
// own thread while windows submit and present from the GUI thread. When the
// graphics/compute family has a second queue, uploads use it.
class VulkanContext final {
public:
    enum class Queue {
        Graphics,
        Upload,
        Transfer // copies between RAM and GPU beside the others (transferFamily())
    };

    // Returns the live context or creates it (first call on the GUI thread).
    // Returns null and the reason if Vulkan is unavailable; a failure is
    // remembered so later calls fail fast. A lost device is never given out:
    // the next call on the GUI thread makes another beside it, other threads get
    // null until then. What was made with the lost one goes with its last user.
    static std::shared_ptr<VulkanContext> shared(QString* error);

    ~VulkanContext();
    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    QVulkanInstance* instance() const noexcept;
    // Tells the screen what an HDR swapchain holds; null where that is not known.
    PFN_vkSetHdrMetadataEXT setHdrMetadata() const noexcept;
    VkPhysicalDevice physicalDevice() const noexcept;
    VkDevice device() const noexcept;
    std::uint32_t queueFamily() const noexcept;
    // A family that only copies, if there is one, else queueFamily().
    std::uint32_t transferFamily() const noexcept;
    // Lets both families use a buffer without handing it over.
    void shareWithTransfer(VkBufferCreateInfo* info) const noexcept;
    QString deviceName() const;
    const VkPhysicalDeviceLimits& limits() const noexcept;
    // The optional features that are on: what the GPU offers of anisotropic
    // filtering, shading per sample, line fill, blending per attachment and
    // fragment shaders that write buffers.
    const VkPhysicalDeviceFeatures& features() const noexcept;
    // Whether shaders may take any entry of a list of pictures or buffers whose length
    // the layout leaves open (VK_EXT_descriptor_indexing).
    bool hasOpenLists() const noexcept;
    // Whether the GPU follows rays itself: acceleration structures, ray queries in
    // shaders (SPIR-V of Vulkan 1.2) and addresses of buffers.
    bool hasRayQueries() const noexcept;
    bool hasSeparateUploadQueue() const noexcept;

    // `work`: a name for it, to tell what ran when the driver crashed.
    VkResult submit(Queue queue, const VkSubmitInfo& info, VkFence fence, const char* work = "");
    VkResult present(const VkPresentInfoKHR& info);
    // Every wait for the GPU goes through one of these: they notice a crash.
    VkResult wait(VkFence fence);
    VkResult status(VkFence fence); // VK_NOT_READY while it runs

    // The driver has crashed (DriverGuard): nothing works on this device any more.
    bool isLost() const noexcept;
    // Memory was refused; a crash right after it is one of memory.
    void noteRefusal();
    // For tests: the device is lost after so many more submissions, 0: now.
    void loseAfter(int submissions);
    // Waits until the graphics queue has done and presented all it was given.
    void waitGraphics();
    // Waits until all queues are idle (holds their locks meanwhile).
    void waitIdle();
    bool supportsPresent(QWindow* window) const;

    // Index of a memory type with all `required` flags; types that also have
    // `preferred` win. UINT32_MAX if none.
    std::uint32_t findMemoryType(std::uint32_t typeBits, VkMemoryPropertyFlags required,
                                 VkMemoryPropertyFlags preferred = 0) const;
    VkMemoryPropertyFlags memoryTypeFlags(std::uint32_t type) const;

    // Device-local memory this process may still allocate, as the driver sees
    // it now (VK_EXT_memory_budget: other programs count). Without the
    // extension the size of the heap.
    std::uint64_t availableDeviceMemory() const;
    std::uint64_t deviceMemory() const; // all there is
    // The same for main memory the GPU works in over the bus; some of what is free stays free.
    std::uint64_t availableSharedMemory() const;
    // A type for what may leave the GPU; UINT32_MAX if none. NVIDIA keeps it on the GPU while
    // there is room, counts it there in any case, and moves it out for what has to stay.
    std::uint32_t sharedMemoryType(std::uint32_t typeBits) const;
    void countShared(std::int64_t bytes); // allocated of such a type, or freed (below 0)

    // Memory handed to another API on the same GPU (CUDA for NVENC):
    // allocated with VkExportMemoryAllocateInfo{SharedHandleType}. The caller
    // closes the handle (CloseHandle). Null where the driver cannot share.
    static constexpr VkExternalMemoryHandleTypeFlagBits SharedHandleType =
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    bool canShareMemory() const noexcept;
    void* sharedHandle(VkDeviceMemory memory) const;
    // The GPU's UUID, as CUDA reports it; zero if unknown.
    std::array<std::uint8_t, VK_UUID_SIZE> deviceUuid() const noexcept;

    // SPIR-V from resources/shaders (ProgramFiles).
    QByteArray loadShader(const QString& fileName, QString* error) const;
    VkShaderModule createShaderModule(const QByteArray& code, QString* error) const;

    static QString vkFailure(const char* operation, VkResult result);

private:
    VulkanContext();
    bool initialize(QString* error);
    VkResult asked();
    VkResult seen(VkResult result, double waitedMs = 0.0);

    class Impl;
    std::unique_ptr<Impl> impl_;
};
