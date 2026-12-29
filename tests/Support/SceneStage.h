#pragma once

// Renders 3D scenes on the GPU for the tests: square pictures in 32-bit float,
// every layer read back.

#include "TestCheck.h"

#include "backend/Color/ColorManagement.h"
#include "backend/Export/Render/ExportPictureRenderer.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/RenderCore/Scene3D/VulkanSceneRenderer.h"
#include "backend/Scene3D/Model/Scene3D.h"
#include "backend/Scene3D/Render/SceneFrameData.h"

#include <QImage>
#include <QPointF>

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fxtest {

using Pixel = std::array<float, 4>;

inline Pixel pixelAt(const QImage& image, int x, int y) {
    const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
    return {row[4 * x], row[4 * x + 1], row[4 * x + 2], row[4 * x + 3]};
}

// No light but that of the scene.
inline Render3DOptions dark() {
    Render3DOptions options;
    options.ambient = 0.0F;
    options.headlight = false;
    return options;
}

struct Shot {
    std::array<QImage, SceneLayerCount> layers;
    SceneFrameData data;
    int size = 0;

    Pixel at(int x, int y, SceneLayer layer = SceneLayer::Picture) const {
        return pixelAt(layers[static_cast<std::size_t>(layer)], x, y);
    }
    // At the pixel a point of the world lands on.
    Pixel at(const Vec3& point, SceneLayer layer = SceneLayer::Picture) const {
        const QPointF p = pixelOf(point);
        return at(std::clamp(static_cast<int>(p.x()), 0, size - 1), std::clamp(static_cast<int>(p.y()), 0, size - 1), layer);
    }
    QPointF pixelOf(const Vec3& point) const {
        Mat4 matrix;
        std::copy(std::begin(data.camera.viewProjection), std::end(data.camera.viewProjection), matrix.m.begin());
        const Vec3 ndc = projectPoint(matrix, point);
        return {(ndc.x * 0.5F + 0.5F) * static_cast<float>(size), (ndc.y * 0.5F + 0.5F) * static_cast<float>(size)};
    }
};

class Stage final {
public:
    explicit Stage(std::shared_ptr<VulkanContext> context, int size = 128) : size_(size), pictures_(VulkanContext::Queue::Graphics, nullptr) {
        QString error;
        renderer = VulkanSceneRenderer::create(std::move(context), &error);
        require(renderer != nullptr, error);
        require(pictures_.setColor({}, &error), error);
    }

    // A picture made of `colour(u, v)`, v = 0 at the top; its row.
    std::int32_t picture(int width, int height, const std::function<Pixel(float, float)>& colour, bool data = false) {
        QImage image(width, height, QImage::Format_RGBA32FPx4);
        for (int y = 0; y < height; ++y) {
            auto* row = reinterpret_cast<float*>(image.scanLine(y));
            for (int x = 0; x < width; ++x) {
                const Pixel p = colour((static_cast<float>(x) + 0.5F) / static_cast<float>(width),
                                       (static_cast<float>(y) + 0.5F) / static_cast<float>(height));
                std::copy(p.begin(), p.end(), row + 4 * x);
            }
        }
        EffectChain chain;
        chain.appendMedia({QStringLiteral("test"), 0}, MediaFit::InPlace);
        QString error;
        ScenePicture made;
        made.image = pictures_.render(chain, {VideoFrameDescriptor::fromImage(image)}, true, {}, &error);
        require(made.image != nullptr, error);
        made.identity = ++serial_;
        made.data = data;
        rows.push_back(std::move(made));
        return static_cast<std::int32_t>(rows.size() - 1);
    }

    Shot shoot(const Scene3D& scene, const Render3DOptions& options = dark(), const SceneMoments& moments = {},
               unsigned layers = sceneLayerBit(SceneLayer::Picture)) {
        std::string reason;
        require(scene.validate(&reason), QString::fromStdString(reason));
        Shot shot;
        shot.size = size_;
        buildFrameData(scene, evaluateWorld(scene), options, CameraOptics{}, size_, size_, &shot.data, moments);
        std::vector<SceneFrameData> blur;
        const SceneMotion::Shutter shutter = moments.next ? SceneMotion::shutterOf(options) : SceneMotion::Shutter{};
        const bool samples = shutter.isOpen() && options.motionBlur == Render3DOptions::MotionBlur::Samples;
        for (int i = 0; samples && i < options.motionSamples; ++i) {
            SceneMoments moment = moments;
            moment.later = shutter.moment(i, options.motionSamples);
            const Scene3D there = SceneMotion::sceneAt(scene, *moments.next, moment.later);
            buildFrameData(there, evaluateWorld(there), options, CameraOptics{}, size_, size_, &blur.emplace_back(), moment);
        }
        SceneRenderJob job{shot.data};
        job.moments = &blur;
        job.shutter = samples ? SceneMotion::Shutter{} : shutter;
        job.precision = Render3DOptions::Precision::Float;
        job.layers = layers;
        job.pictures = &rows;
        SceneLayerImages images;
        QString error;
        require(renderer->renderToDevice(job, &images, &error), error);
        for (std::size_t layer = 0; layer < images.size(); ++layer) {
            if (images[layer]) {
                shot.layers[layer] = images[layer]->readback(&error);
                require(!shot.layers[layer].isNull(), error);
            }
        }
        return shot;
    }

    std::unique_ptr<VulkanSceneRenderer> renderer;
    std::vector<ScenePicture> rows;

private:
    int size_;
    ExportPictureRenderer pictures_;
    std::uint64_t serial_ = 0;
};

} // namespace fxtest
