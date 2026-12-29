#pragma once

#include "backend/RenderCore/Frames/DeviceImage.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QSize>
#include <QString>

#include <memory>
#include <vector>

class EffectChain;
class VulkanHostFramePool;
struct ColorTransformRequest;

// Renders a branch of the 2D graph into a picture a 3D surface wears. The 3D
// side knows no more of the 2D renderer than this.
class ScenePictureRenderer {
public:
    virtual ~ScenePictureRenderer() = default;

    // How footage gets into the working space. Before the first picture.
    virtual bool setColor(const ColorTransformRequest& color, QString* error) = 0;
    // `media` by the slots of the chain (null: transparent). The picture has the
    // size of the first one that is there, else `fallback`. `data`: numbers,
    // taken as they are. The image (straight alpha) is complete for whatever is
    // submitted to the queue of the scene renderer afterwards.
    virtual std::shared_ptr<const DeviceImage> render(const EffectChain& chain,
                                                      const std::vector<std::shared_ptr<const VideoFrameDescriptor>>& media,
                                                      bool data, const QSize& fallback, QString* error) = 0;
    // Memory of the host that whoever reads the results sees too; may be null.
    virtual std::shared_ptr<VulkanHostFramePool> frameMemory() const = 0;
};
