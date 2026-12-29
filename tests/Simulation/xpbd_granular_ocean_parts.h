#pragma once

#include "backend/RenderCore/Device/VulkanContext.h"

#include <memory>

// The parts of xpbd_granular_ocean_tests, a file each.
void testOcean(const std::shared_ptr<VulkanContext>& context);
void testGranular(const std::shared_ptr<VulkanContext>& context);
void testDeformers(const std::shared_ptr<VulkanContext>& context);
