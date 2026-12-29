#include "ObjectPicker.h"

#include "App/Viewer/FrameGrabber.h"
#include "backend/Effects/Channels/LayerTap.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/Viewer/Decode/SequenceStream.h"

#include <QCoreApplication>

#include <cmath>

namespace {

QString text(const char* source) { return QCoreApplication::translate("ObjectPicker", source); }

struct Place {
    QString media; // address with the layer of the places
    std::int64_t frame = 0;
};

// Worker: the object at `at` of `picture`, which holds pixels of the file.
std::optional<Cryptomatte::Selection::Object> objectAt(const QImage& picture, const QPointF& at, const Place& place, const QString& set) {
    const int x = static_cast<int>(std::floor(at.x() * picture.width()));
    const int y = static_cast<int>(std::floor(at.y() * picture.height()));
    if (picture.format() != QImage::Format_RGBA32FPx4 || !picture.valid(x, y)) {
        return std::nullopt;
    }
    const float* pixel = reinterpret_cast<const float*>(picture.constScanLine(y)) + x * 4;
    const QString file = SequenceStream::fileAt(place.media, place.frame);
    if (pixel[3] < 0.5F || file.isEmpty()) {
        return std::nullopt; // beside the picture
    }
    const std::string path = file.toStdString();
    ExrInfo info;
    std::string error;
    if (!ExrFile::info(path, &info, &error)) {
        return std::nullopt;
    }
    const std::optional<std::uint32_t> id =
        Cryptomatte::idAt(path, info, set.toStdString(), static_cast<int>(std::floor(pixel[0] / pixel[3])), static_cast<int>(std::floor(pixel[1] / pixel[3])), &error);
    return id ? std::make_optional(Cryptomatte::Selection::Object{*id, Cryptomatte::nameOf(path, set, *id)}) : std::nullopt;
}

} // namespace

std::shared_ptr<ViewerOverlay> ObjectPicker::overlayFor(int nodeId) {
    if (!overlay_ || overlayNode_ != nodeId) {
        overlayNode_ = nodeId;
        overlay_ = std::make_shared<PickOverlay>(
            [this, nodeId](const QPointF& at, Qt::KeyboardModifiers modifiers) { pick(nodeId, at, modifiers.testFlag(Qt::ShiftModifier)); });
    }
    return overlay_;
}

void ObjectPicker::pick(int nodeId, const QPointF& at, bool adds) {
    const EffectStack stack = host_.stack();
    const int index = stack.indexOfNode(nodeId);
    const EffectInstance* node = index < 0 ? nullptr : &stack.instances()[static_cast<std::size_t>(index)];
    const QString set = node ? Cryptomatte::Selection::parse(node->text).set : QString();
    if (set.isEmpty()) {
        host_.message(text("Choose the Cryptomatte of the file first."));
        return;
    }
    const std::optional<EffectStack> graph = layerTap(stack, node->input, Cryptomatte::Request{set, Cryptomatte::Request::Kind::Place, {}}.toLayer());
    if (!graph) {
        host_.message(text("Nothing is wired into this node."));
        return;
    }
    auto place = std::make_shared<Place>();
    grabber_.grab(
        [this, graph = *graph, place]() -> std::optional<FrameGrabber::Frame> {
            std::optional<ExportComposition> frame = host_.compose(graph);
            if (!frame) {
                return std::nullopt;
            }
            for (const EffectMediaRequest& request : frame->composition.primaryMedia()) {
                if (Cryptomatte::Request::parse(MediaAddress::parse(request.media).layer)) {
                    *place = {request.media, request.frame};
                }
            }
            frame->data = true;
            return FrameGrabber::Frame{std::move(*frame), std::nullopt};
        },
        [this, nodeId, clip = host_.clip(), place, set, at, adds](const QImage& picture) -> std::function<void()> {
            const std::optional<Cryptomatte::Selection::Object> object = objectAt(picture, at, *place, set);
            return [this, nodeId, clip, object, adds] {
                if (clip != host_.clip()) {
                    return;
                }
                if (object) {
                    host_.picked(nodeId, *object, adds);
                } else {
                    host_.message(text("There is no object at this place."));
                }
            };
        },
        [this] { host_.message(text("The ids of this frame are not available.")); });
}
