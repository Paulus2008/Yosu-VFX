#include "FootageMask.h"

#include "backend/Effects/Stack/MatteRequest.h"
#include "backend/Effects/Stack/PlateRequest.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <QCoreApplication>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace {

QString tr(const char* text) { return QCoreApplication::translate("FootageMask", text); }

[[noreturn]] void fail(const QString& reason) {
    throw std::runtime_error(tr("The mask of the tracker cannot be computed: %1").arg(reason).toStdString());
}

QString pathOf(const EffectMediaRequest& request) {
    return request.matte ? request.matte->footage : request.plate ? request.plate->footage : request.media;
}

} // namespace

FootageMask::FootageMask(EffectStack masks) : masks_(std::move(masks)) {}

std::shared_ptr<FootageMask> FootageMask::of(const EffectStack& stack, int nodeId, const Footage& footage) {
    const int index = stack.indexOfNode(nodeId);
    const int source = index < 0 ? EffectStack::Unconnected : stack.instances()[static_cast<std::size_t>(index)].mask;
    EffectStack masks = stack;
    if (source == EffectStack::Unconnected || !masks.connect(source, EffectStack::MediaOut) || !masks.isConnected()) {
        return nullptr;
    }
    std::shared_ptr<FootageMask> mask(new FootageMask(std::move(masks)));
    const EffectStack& graph = mask->masks_;
    mask->readsClip_ = source == EffectStack::MediaIn;
    for (const int rendered : graph.renderedNodes()) {
        const int node = graph.instances()[static_cast<std::size_t>(rendered)].nodeId;
        const std::vector<EffectPort> ports = graph.portsOf(node);
        mask->readsClip_ = mask->readsClip_ || std::any_of(ports.begin(), ports.end(), [&](const EffectPort& port) {
            return graph.sourceOf(node, port.index) == EffectStack::MediaIn;
        });
    }
    const auto remember = [&](const QString& path) {
        if (footage && mask->footage_.count(path) == 0) {
            if (std::optional<AnalysisFootage> found = footage(path)) {
                mask->footage_.emplace(path, std::move(*found));
            }
        }
    };
    if (mask->readsClip_) {
        remember({});
    }
    for (const EffectMediaRequest& request : mask->chainAt(0).media()) {
        if (!request.isTable() && !request.isRendered()) {
            remember(pathOf(request));
        }
    }
    return mask;
}

EffectChain FootageMask::chainAt(std::int64_t frame) const {
    EffectContext context;
    context.frame = frame;
    context.totalFrames = std::max<std::int64_t>(1, frame + 1);
    context.sourceFrame = frame;
    return masks_.chain(context);
}

QImage FootageMask::footageAt(const QString& path, std::int64_t frame, int height) {
    const auto found = footage_.find(path);
    if (found == footage_.end()) {
        fail(path.isEmpty() ? tr("the clip has no footage of its own") : tr("%1 is not in the Media Bin").arg(path));
    }
    QString error;
    const QImage picture = readers_.frame(found->second.reader, height, frame, &error);
    if (picture.isNull()) {
        fail(error);
    }
    return found->second.toWorking(picture);
}

QImage FootageMask::pictureOf(const EffectMediaRequest& request, int height) {
    if (request.isTable()) {
        return {}; // the reference reads them from the request
    }
    if (request.isRendered()) {
        fail(tr("it reads a 3D render or a deep picture"));
    }
    if (!request.isAnalysis()) {
        if (MediaAddress::sourceOf(request.media) != request.media) {
            fail(tr("it reads a layer of an EXR file"));
        }
        return footageAt(request.media, request.frame, height);
    }
    const auto found = footage_.find(pathOf(request));
    if (found == footage_.end()) {
        fail(tr("the footage of a matte is unknown"));
    }
    QString error;
    const auto picture = analyses_.compute(AnalysisRequest(request, found->second), &error);
    if (!picture) {
        fail(error);
    }
    return CpuVideoFrameRenderer::renderVideoFrame(*picture, true);
}

std::vector<float> FootageMask::weights(std::int64_t frame, int width, int height) {
    const EffectChain chain = chainAt(frame);
    QImage picture;
    if (readsClip_) {
        picture = footageAt({}, frame, height);
        if (picture.size() != QSize(width, height)) {
            picture = picture.scaled(width, height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }
    } else {
        picture = QImage(width, height, QImage::Format_RGBA32FPx4);
        picture.fill(Qt::transparent);
    }
    std::vector<QImage> pictures;
    pictures.reserve(chain.media().size());
    for (const EffectMediaRequest& request : chain.media()) {
        pictures.push_back(pictureOf(request, height));
    }
    const QImage result = chain.applyReference(std::move(picture), pictures).convertToFormat(QImage::Format_RGBA32FPx4);
    std::vector<float> weights;
    weights.reserve(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y) {
        const auto* row = reinterpret_cast<const float*>(result.constScanLine(y));
        for (int x = 0; x < width; ++x) {
            weights.push_back(std::clamp(row[x * 4 + 3], 0.0F, 1.0F));
        }
    }
    return weights;
}

std::uint64_t FootageMask::key(std::int64_t frame) const {
    TrackHash hash;
    const EffectChain chain = chainAt(frame);
    for (const EffectPass& pass : chain.passes()) {
        hash.add(static_cast<int>(pass.kernel));
        for (const float value : pass.parameters) {
            hash.add(value);
        }
    }
    if (!chain.media().empty()) {
        hash.add(chain.identity());
    }
    for (const auto& [path, footage] : footage_) {
        const QByteArray file = (path + footage.reader.path + footage.colorKey).toUtf8();
        hash.add(file.constData(), static_cast<std::size_t>(file.size()));
    }
    return hash.value();
}
