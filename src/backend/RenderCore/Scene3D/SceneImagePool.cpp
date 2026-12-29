#include "SceneImagePool.h"

SceneImagePool::~SceneImagePool() {
    for (Draining& batch : draining_) {
        finish(batch);
    }
    for (GpuImage& image : retired_) {
        gpu_.destroy(image);
    }
    for (Free& entry : free_) {
        gpu_.destroy(entry.image);
    }
}

bool SceneImagePool::acquire(VkFormat format, int width, int height, GpuImage* out, QString* error) {
    for (auto it = free_.begin(); it != free_.end(); ++it) {
        if (it->image.format == format && it->image.width == width && it->image.height == height) {
            *out = it->image;
            freeBytes_ -= it->image.bytes;
            free_.erase(it);
            ++statistics_.reused;
            return true;
        }
    }
    GpuImageShape shape;
    shape.format = format;
    shape.width = width;
    shape.height = height;
    shape.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                  VK_IMAGE_USAGE_STORAGE_BIT;
    if (!gpu_.createImage(shape, out, error)) {
        return false;
    }
    ++statistics_.created;
    return true;
}

void SceneImagePool::give(const GpuImage& image, std::uint64_t frame) {
    if (!image) {
        return;
    }
    free_.push_back({image, frame});
    freeBytes_ += image.bytes;
    while (freeBytes_ > FreeBudget) {
        Free oldest = free_.front();
        free_.erase(free_.begin());
        freeBytes_ -= oldest.image.bytes;
        gpu_.retire(oldest.image, oldest.frame);
    }
}

void SceneImagePool::retire(const GpuImage& image) {
    const std::lock_guard<std::mutex> lock(retireMutex_);
    retired_.push_back(image);
    retiredBytes_ += image.bytes;
}

bool SceneImagePool::isDone(const Draining& batch) const {
    for (VkFence fence : batch.fences) {
        if (gpu_.context().status(fence) == VK_NOT_READY) { // on a lost device all is over
            return false;
        }
    }
    return true;
}

void SceneImagePool::finish(Draining& batch) {
    for (VkFence fence : batch.fences) {
        vkDestroyFence(gpu_.device(), fence, nullptr);
    }
    for (const GpuImage& image : batch.images) {
        give(image, 0); // the fences are behind every use
    }
    batch = Draining{};
    ++statistics_.flushes;
}

void SceneImagePool::recycle() {
    for (auto batch = draining_.begin(); batch != draining_.end();) {
        if (isDone(*batch)) {
            finish(*batch);
            batch = draining_.erase(batch);
        } else {
            ++batch;
        }
    }
    Draining batch;
    {
        const std::lock_guard<std::mutex> lock(retireMutex_);
        if (retired_.empty() || (retiredBytes_ < FlushBytes && retired_.size() < FlushCount)) {
            return;
        }
        batch.images.swap(retired_);
        retiredBytes_ = 0;
    }
    const VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    const VkSubmitInfo empty{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    for (const auto queue : {VulkanContext::Queue::Graphics, VulkanContext::Queue::Upload}) {
        VkFence fence = VK_NULL_HANDLE;
        if (vkCreateFence(gpu_.device(), &info, nullptr, &fence) == VK_SUCCESS) {
            batch.fences.push_back(fence);
            if (gpu_.context().submit(queue, empty, fence) == VK_SUCCESS) {
                continue;
            }
        }
        gpu_.context().waitIdle(); // out of fences or a lost device: the slow, safe way
        finish(batch);
        return;
    }
    draining_.push_back(std::move(batch));
}
