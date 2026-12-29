#include "FrameComposition.h"

#include "TransitionProgram.h"
#include "backend/Concurrency/Parallel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

// CPU reference of the composition kernels in Shaders/working_effects.comp
// (Mix, Fit); same order of operations, float math.

namespace {

QImage toFloat(const QImage& image) {
    return image.format() == QImage::Format_RGBA32FPx4
        ? image : image.convertToFormat(QImage::Format_RGBA32FPx4);
}

} // namespace

EffectChain FrameComposition::flattened() const {
    EffectChain chain = primary.chain();
    chain.appendStage(timeline);
    return chain;
}

std::vector<EffectMediaRequest> FrameComposition::primaryMedia() const {
    if (!usesCanvas()) {
        return flattened().media();
    }
    std::vector<EffectMediaRequest> media = primary.chain().media();
    for (const Below& layer : below) {
        if (!layer.isMade()) {
            media.push_back(layer.source);
        }
        const EffectChain chain = layer.layer.chain();
        media.insert(media.end(), chain.media().begin(), chain.media().end());
    }
    media.insert(media.end(), timeline.media().begin(), timeline.media().end());
    return media;
}

QImage FrameComposition::mergeReference(const QImage& layer, const QImage& background, MergeMode mode) {
    EffectChain chain;
    chain.append({EffectKernel::Push, {}});
    chain.append({EffectKernel::MediaSource, {0.0F, static_cast<float>(MediaFit::Stretch)}});
    chain.append({EffectKernel::Merge, {static_cast<float>(mode), 1.0F}});
    return chain.applyReference(background, {layer});
}

std::vector<float> FrameComposition::mixParameters() const {
    return TransitionProgram::parameters(transition, secondaryWeight, secondaryIncoming, transitionStep);
}

QImage FrameComposition::mixReference(const QImage& first, const QImage& second, const std::vector<float>& parameters) {
    const QImage a = toFloat(first);
    const QImage b = toFloat(second);
    if (a.isNull() || b.size() != a.size() || parameters.size() < static_cast<std::size_t>(TransitionProgram::Floats)) {
        return a;
    }
    if (TransitionProgram::isMorph(parameters)) {
        return TransitionProgram::morph(parameters, a.size()).applyReference(a, {b});
    }
    const EffectKernels::Frame one(a);
    const EffectKernels::Frame other(b);
    EffectKernels::Frame result(a.width(), a.height());
    parallelFor(a.height(), [&](int begin, int end) {
        for (int y = begin; y < end; ++y) {
            for (int x = 0; x < a.width(); ++x) {
                result.at(x, y) = TransitionProgram::mix(parameters, one, other, x, y);
            }
        }
    });
    QImage output(a.size(), QImage::Format_RGBA32FPx4);
    result.store(&output);
    return output;
}

QImage FrameComposition::composeReference(const QImage& primaryImage,
                                          const QImage& secondaryImage,
                                          const std::vector<QImage>& primaryMedia,
                                          const std::vector<QImage>& secondaryMedia) const {
    if (!usesCanvas()) {
        return flattened().applyReference(primaryImage, primaryMedia);
    }
    // As CompositionProgram: Builder::fit() and Builder::layer().
    const auto fitted = [](const QImage& image, const QSize& size, const QRectF& content) {
        return image.size() == size && content == QRectF(QPointF(0.0, 0.0), QSizeF(size))
            ? image : EffectChain::fitReference(image, size, content);
    };
    const auto layer = [&](const CompositionLayer& stages, const QImage& image, const std::vector<QImage>& media) {
        const LayerWindow window = stages.look.window(image.size(), canvas, effectsOnCanvas);
        const QImage done = stages.chain()
                                .placedIn(window.raster, window.format, window.picture)
                                .applyReference(fitted(toFloat(image), window.raster, window.picture), media);
        return stages.look.isPlaced()
            ? EffectChain::sampleReference(done, stages.look.samplingOf(window, canvas), canvas)
            : fitted(done, canvas, window.onCanvas);
    };
    const auto mediaFrom = [&primaryMedia](std::size_t first, std::size_t count) {
        const std::size_t from = std::min(first, primaryMedia.size());
        const std::size_t to = std::min(first + count, primaryMedia.size());
        return std::vector<QImage>(primaryMedia.begin() + static_cast<std::ptrdiff_t>(from),
                                   primaryMedia.begin() + static_cast<std::ptrdiff_t>(to));
    };
    const auto clear = [](const QSize& size) {
        QImage image(size, QImage::Format_RGBA32FPx4);
        image.fill(Qt::transparent);
        return image;
    };
    // The slots of `below` come after those of the primary.
    std::size_t slot = primary.chain().media().size();
    QImage result = layer(primary, primaryImage, mediaFrom(0, slot));
    if (hasSecondary && !secondaryImage.isNull()) {
        result = mixReference(result, layer(secondary, secondaryImage, secondaryMedia), mixParameters());
    }
    if (isLayered()) {
        QImage background;
        for (const Below& entry : below) {
            const std::vector<QImage> picture = entry.isMade() ? std::vector<QImage>{clear(entry.madeSize)} : mediaFrom(slot++, 1);
            const std::size_t own = entry.layer.chain().media().size();
            const std::vector<QImage> media = mediaFrom(slot, own);
            slot += own;
            if (picture.empty() || picture.front().isNull()) {
                continue; // its picture is not there (yet)
            }
            const QImage placed = layer(entry.layer, picture.front(), media);
            background = background.isNull() && entry.layer.look.blend == MergeMode::Over
                ? placed : mergeReference(placed, background.isNull() ? clear(canvas) : background, entry.layer.look.blend);
        }
        result = mergeReference(toFloat(result), background.isNull() ? clear(canvas) : background, primary.look.blend);
    }
    return timeline.applyReference(toFloat(result), mediaFrom(slot, timeline.media().size()));
}
