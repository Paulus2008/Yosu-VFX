#pragma once

#include "backend/RenderCore/Device/VulkanContext.h"

#include <memory>

// The second half of multiscatter_twoway_coupling_tests.
void testTwoWayBodies(const std::shared_ptr<VulkanContext>& context);
