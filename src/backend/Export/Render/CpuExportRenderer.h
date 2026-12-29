#pragma once

#include "VulkanExportRenderer.h"
#include "backend/Color/ColorManagement.h"

#include <QImage>

// The export pipeline of VulkanExportRenderer on the CPU: exact OpenColorIO
// and the CPU reference of the effect kernels. Fallback without a Vulkan
// device and for comparisons. Stateless; any thread.
class CpuExportRenderer final {
public:
    // `size`: the output; `bits`: per channel, 32 = float; `alpha`: straight
    // alpha out.
    CpuExportRenderer(const ColorTransformRequest& color, const QSize& size, int bits, bool alpha);

    // Null if a source has no picture.
    QImage render(const ExportComposition& frame) const;
    // A frame without a clip: black, transparent with alpha; zeros as data.
    QImage empty(bool data = false) const;

private:
    QImage imageOf(const ExportFrameSource& source) const;
    QImage numbers(const QImage& source) const;

    ColorTransformRequest color_;
    QSize size_;
    bool deep_ = false; // more than 8 bit
    bool float_ = false;
    bool alpha_ = false;
    bool colorIdentity_ = true;
};
