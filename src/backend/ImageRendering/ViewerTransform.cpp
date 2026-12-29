#include "ViewerTransform.h"

#include "backend/Geometry/Transform2D.h"

#include <algorithm>
#include <cmath>

QRect ViewerTransform::fitRect(const QSize& picture, const QSize& target) {
    if (picture.isEmpty() || target.isEmpty()) {
        return {};
    }
    // As VulkanVideoWindow's display pass: truncation, then centring.
    const double sourceAspect = static_cast<double>(picture.width()) / picture.height();
    const double targetAspect = static_cast<double>(target.width()) / target.height();
    int width = target.width();
    int height = target.height();
    if (targetAspect > sourceAspect) {
        width = std::max(1, static_cast<int>(height * sourceAspect));
    } else {
        height = std::max(1, static_cast<int>(width / sourceAspect));
    }
    return {(target.width() - width) / 2, (target.height() - height) / 2, width, height};
}

ViewerMapping::ViewerMapping(const ViewerTransform& transform, const QSize& picture,
                             const QSize& target, double devicePixelRatio, const QPointF& origin)
    : transform_(transform), picture_(picture), target_(target), ratio_(devicePixelRatio > 0.0 ? devicePixelRatio : 1.0),
      origin_(origin) {
    const QRect fit = ViewerTransform::fitRect(picture, target);
    if (fit.isEmpty()) {
        return;
    }
    if (transform.isFit()) {
        deviceRect_ = QRectF(fit); // exactly the display pass's pixels
    } else {
        const double zoom =
            std::clamp(transform.zoom, ViewerTransform::MinimumZoom, ViewerTransform::MaximumZoom);
        const QPointF centre(target.width() / 2.0 + transform.pan.x() * ratio_,
                             target.height() / 2.0 + transform.pan.y() * ratio_);
        const QSizeF size(fit.width() * zoom, fit.height() * zoom);
        deviceRect_ = QRectF(centre.x() - size.width() / 2.0, centre.y() - size.height() / 2.0,
                             size.width(), size.height());
    }
    const QRectF rect = widgetRect();
    toWidget_ = QTransform(rect.width() / picture.width(), 0.0, 0.0, rect.height() / picture.height(), rect.x(), rect.y());
    toPicture_ = toWidget_.inverted();
}

ViewerMapping ViewerMapping::ofRaster(const QSize& raster, const Matrix2D& toPicture) const {
    if (!isValid()) {
        return *this;
    }
    ViewerMapping result = *this;
    result.picture_ = raster;
    const Matrix2D& m = toPicture;
    result.toWidget_ = QTransform(m.a, m.c, m.b, m.d, m.tx, m.ty) * toWidget_;
    result.toPicture_ = result.toWidget_.inverted();
    return result;
}

QRectF ViewerMapping::widgetRect() const {
    return {origin_.x() + deviceRect_.x() / ratio_, origin_.y() + deviceRect_.y() / ratio_,
            deviceRect_.width() / ratio_, deviceRect_.height() / ratio_};
}

QPointF ViewerMapping::toPicture(const QPointF& widget) const { return toPicture_.map(widget); }

QPointF ViewerMapping::toWidget(const QPointF& picture) const { return toWidget_.map(picture); }

QPointF ViewerMapping::toNormalized(const QPointF& widget) const {
    if (!isValid()) {
        return {};
    }
    const QPointF pixel = toPicture(widget);
    return {pixel.x() / picture_.width(), pixel.y() / picture_.height()};
}

QPointF ViewerMapping::fromNormalized(const QPointF& normalized) const {
    return toWidget({normalized.x() * picture_.width(), normalized.y() * picture_.height()});
}

double ViewerMapping::scale() const { return isValid() ? std::sqrt(std::abs(toWidget_.determinant())) : 1.0; }

ViewerTransform ViewerMapping::zoomedAt(double factor, const QPointF& anchor) const {
    if (!isValid()) {
        return transform_;
    }
    ViewerTransform result = transform_;
    result.zoom = std::clamp(transform_.zoom * factor, ViewerTransform::MinimumZoom, ViewerTransform::MaximumZoom);
    // Back to fit when it is (nearly) the fit size again.
    if (std::abs(result.zoom - 1.0) < 1e-3) {
        result.zoom = 1.0;
    }
    const ViewerMapping after(result, picture_, target_, ratio_, origin_);
    result.pan += anchor - after.toWidget(toPicture(anchor));
    if (result.zoom == 1.0 && result.pan.manhattanLength() < 0.5) {
        result.pan = {};
    }
    return result;
}

