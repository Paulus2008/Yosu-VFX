#pragma once

// Pictures of layers and what can be measured in them, for the suites that
// follow a clip from its look to the pixel in viewer, export and CPU reference.

#include "TestCheck.h"

#include "backend/Effects/Catalog/ClipLook.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Geometry/Transform2D.h"
#include "backend/RenderCore/Frames/VideoFrameProcessing.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"

#include <QImage>
#include <QRect>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <memory>
#include <utility>
#include <vector>

namespace fxtest {

using LookValues = std::vector<std::pair<int, float>>; // ClipLook::PictureValue, value

inline std::shared_ptr<const EffectInstance> lookWith(const LookValues& values) {
    EffectInstance look = ClipLook::blank(true);
    for (const auto& [index, value] : values) {
        look.values[static_cast<std::size_t>(index)] = value;
    }
    return std::make_shared<const EffectInstance>(std::move(look));
}

// White in `box`, clear elsewhere.
inline QImage plate(const QSize& size, const QRect& box) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    image.fill(Qt::transparent);
    for (int y = box.top(); y <= box.bottom(); ++y) {
        std::fill_n(reinterpret_cast<float*>(image.scanLine(y)) + box.left() * 4, box.width() * 4, 1.0F);
    }
    return image;
}

struct Shape {
    double x = 0.0; // centre of mass
    double y = 0.0;
    double axis = 0.0; // of the long side, degrees clockwise
    double mass = 0.0; // sum of the channel, in pixels
};

inline Shape shapeOf(const QImage& image, int channel) {
    double m = 0.0, mx = 0.0, my = 0.0, xx = 0.0, yy = 0.0, xy = 0.0;
    for (int y = 0; y < image.height(); ++y) {
        const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const double a = static_cast<double>(row[x * 4 + channel]);
            if (a == 0.0) {
                continue;
            }
            const double px = x + 0.5;
            const double py = y + 0.5;
            m += a;
            mx += a * px;
            my += a * py;
            xx += a * px * px;
            yy += a * py * py;
            xy += a * px * py;
        }
    }
    require(m > 0.0, "The picture is empty.");
    Shape shape{mx / m, my / m, 0.0, m};
    shape.axis = 0.5 * Turn2D::degreesOf(xx / m - shape.x * shape.x - yy / m + shape.y * shape.y,
                                         2.0 * (xy / m - shape.x * shape.y));
    return shape;
}

// The largest difference of two values of light: colour times alpha, and alpha.
// (The colour of a pixel that is hardly there is a quotient of two rounding
// errors; opaque pixels are compared as they are.)
inline double difference(const QImage& a, const QImage& b) {
    if (a.size() != b.size()) {
        return 1e9;
    }
    float worst = 0.0F;
    for (int y = 0; y < a.height(); ++y) {
        const auto* p = reinterpret_cast<const float*>(a.constScanLine(y));
        const auto* q = reinterpret_cast<const float*>(b.constScanLine(y));
        for (int x = 0; x < a.width(); ++x) {
            const float* s = p + x * 4;
            const float* t = q + x * 4;
            for (int c = 0; c < 3; ++c) {
                worst = std::max(worst, std::abs(s[c] * s[3] - t[c] * t[3]));
            }
            worst = std::max(worst, std::abs(s[3] - t[3]));
        }
    }
    return static_cast<double>(worst);
}

// `frame` as the viewer's GPU worker makes it, in the working space.
inline std::shared_ptr<const GpuVideoFrame> viewerFrame(const std::shared_ptr<const VideoFrameDescriptor>& frame) {
    QString error;
    const std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(&error);
    require(uploader != nullptr, error);
    std::promise<std::shared_ptr<const GpuVideoFrame>> promise;
    std::future<std::shared_ptr<const GpuVideoFrame>> result = promise.get_future();
    const int requester = uploader->registerRequester([](const QString& message) { require(false, message); });
    uploader->request(requester, frame, [&promise](std::shared_ptr<const GpuVideoFrame> done) { promise.set_value(std::move(done)); });
    require(result.wait_for(std::chrono::seconds(20)) == std::future_status::ready, "The viewer frame did not arrive.");
    uploader->unregisterRequester(requester);
    return result.get();
}

inline QImage onViewer(const std::shared_ptr<const VideoFrameDescriptor>& frame) {
    QString error;
    const QImage image = viewerFrame(frame)->readback(&error);
    require(!image.isNull(), error);
    return image;
}

} // namespace fxtest
