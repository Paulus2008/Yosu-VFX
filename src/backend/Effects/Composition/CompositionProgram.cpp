#include "CompositionProgram.h"

#include "TransitionProgram.h"
#include "backend/Effects/Roto/PaintProgram.h"
#include "backend/Effects/Warp/WarpProgram.h"
#include "backend/Text/TextProgram.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace {

constexpr int code(EffectKernel kernel) { return static_cast<int>(kernel); }

// Reads nothing but parameters and the size of the picture.
bool isGenerator(EffectKernel kernel) { return isMaskGenerator(kernel) || kernel == EffectKernel::Fill; }

// The passes from `first` (a mask generator) that depend on nothing but
// their parameters; the end of the run.
std::size_t maskRunEnd(const std::vector<EffectPass>& passes, std::size_t first) {
    std::size_t end = first + 1;
    while (end < passes.size()) {
        const EffectKernel kernel = passes[end].kernel;
        if (heldInputs(kernel) > 0 || holdsInput(kernel) || isStackOperation(kernel) || isGenerator(kernel) ||
            kernel == EffectKernel::MediaSource || changesSize(kernel)) {
            break;
        }
        ++end;
    }
    return end;
}

class Builder final {
public:
    explicit Builder(CompositionProgram& program) : program_(program) {}

    void external(const CompositionInputs::Picture& picture) {
        program_.sizes.push_back(picture.size);
        toWorking_.push_back(picture.toWorking);
        working_.push_back(-1);
        ++program_.externals;
    }

    int write(int kernel, const std::vector<float>& parameters, std::array<int, 3> inputs, const QSize& size) {
        CompositionProgram::Step step;
        step.kernel = kernel;
        step.parameters = static_cast<int>(program_.parameters.size());
        step.parameterCount = static_cast<int>(parameters.size());
        step.inputs = inputs;
        step.output = static_cast<int>(program_.sizes.size());
        step.maskRun = maskRun_;
        program_.parameters.insert(program_.parameters.end(), parameters.begin(), parameters.end());
        program_.sizes.push_back(size);
        program_.steps.push_back(step);
        return step.output;
    }

    // An input picture in the working space, converted once.
    int working(int input) {
        const auto index = static_cast<std::size_t>(input);
        if (index >= working_.size()) {
            return input; // made here
        }
        if (working_[index] < 0) {
            working_[index] = toWorking_[index]
                ? write(CompositionKernel::ToWorking, {}, {input, -1, -1}, program_.sizes[index]) : input;
        }
        return working_[index];
    }

    // `value` resampled into `content` of a picture of `size`.
    int fit(int value, const QSize& size, const QRectF& content) {
        if (sizeOf(value) == size && content == QRectF(QPointF(0.0, 0.0), QSizeF(size))) {
            return value;
        }
        return write(CompositionKernel::Fit, fitParameters(sizeOf(value), content), {value, -1, -1}, size);
    }

    // One layer from its own raster to the canvas: the stages run on the whole
    // picture, the one resampling after them cuts at the canvas.
    int layer(const CompositionLayer& stages, int input, int media, int mediaCount, const QSize& canvas, bool effectsOnCanvas) {
        const LayerWindow window = stages.look.window(sizeOf(input), canvas, effectsOnCanvas);
        const int value = run(stages.chain().placedIn(window.raster, window.format, window.picture),
                              fit(working(input), window.raster, window.picture), media, mediaCount);
        if (!stages.look.isPlaced()) {
            return fit(value, canvas, window.onCanvas);
        }
        return sampled(value, stages.look.samplingOf(window, canvas), canvas);
    }

    int merge(int top, int background, MergeMode mode, const QSize& canvas) {
        return write(code(EffectKernel::Merge), {static_cast<float>(mode), 1.0F, 15.0F, 0.0F, 0.0F}, {top, background, -1}, canvas);
    }
    int clear(const QSize& size) { return write(code(EffectKernel::Fill), {0.0F, 0.0F, 0.0F, 0.0F}, {-1, -1, -1}, size); }

    // `chain` over `current`; its media slots are the inputs from `media` on.
    int run(const EffectChain& chain, int current, int media, int mediaCount) {
        const int source = current;
        const std::vector<EffectPass>& passes = chain.passes();
        std::vector<int> held;
        std::vector<int> stored(static_cast<std::size_t>(chain.slotCount()), -1);
        std::size_t runEnd = 0;
        for (std::size_t index = 0; index < passes.size(); ++index) {
            const EffectPass& pass = passes[index];
            const auto argument = [&pass] { return static_cast<std::size_t>(std::max(0.0F, pass.parameters[0])); };
            if (maskRun_ >= 0 && index >= runEnd) {
                maskRun_ = -1;
            }
            switch (pass.kernel) {
            case EffectKernel::Source: current = source; continue;
            case EffectKernel::Push: held.push_back(current); continue;
            case EffectKernel::Store:
                if (argument() < stored.size() && stored[argument()] < 0) {
                    stored[argument()] = current;
                }
                continue;
            case EffectKernel::Load:
                if (argument() >= stored.size() || stored[argument()] < 0) {
                    return fail();
                }
                current = stored[argument()];
                continue;
            case EffectKernel::Recall:
                if (argument() >= held.size()) {
                    return fail();
                }
                current = held[held.size() - 1 - argument()];
                continue;
            case EffectKernel::MediaSource:
                current = mediaSource(pass, sizeOf(current), media, mediaCount);
                continue;
            case EffectKernel::Lut: {
                const int slot = static_cast<int>(argument());
                if (slot < mediaCount && !sizeOf(media + slot).isEmpty()) {
                    current = write(code(pass.kernel), pass.parameters, {current, media + slot, -1}, sizeOf(current));
                }
                continue;
            }
            case EffectKernel::Text: {
                // Reads the picture so far only where it fills the letters.
                const int slot = static_cast<int>(argument());
                const bool there = slot < mediaCount && !sizeOf(media + slot).isEmpty();
                const bool filled = pass.parameters[TextProgram::Filled] > 0.5F;
                current = there ? write(code(pass.kernel), pass.parameters, {filled ? current : -1, media + slot, -1}, sizeOf(current))
                                : clear(sizeOf(current));
                continue;
            }
            default: break;
            }
            if (isMaskGenerator(pass.kernel)) {
                runEnd = maskRunEnd(passes, index);
                // A single box or ellipse is as cheap to render as to read.
                maskRun_ = runEnd - index > 1 || pass.kernel != EffectKernel::MaskShape ? maskRuns_++ : -1;
            }
            if (holdsInput(pass.kernel)) {
                held.push_back(current);
            }
            const auto count = static_cast<std::size_t>(heldInputs(pass.kernel));
            if (held.size() < count) {
                return fail();
            }
            std::array<int, 3> inputs{isGenerator(pass.kernel) ? -1 : current, -1, -1};
            const QSize from = sizeOf(current);
            const QSize size = passOutputSize(pass.kernel, from, count > 0 ? sizeOf(held.back()) : from);
            for (std::size_t i = 0; i < count; ++i) {
                inputs[i + 1] = held.back();
                held.pop_back();
            }
            const bool levels = pass.kernel == EffectKernel::DefocusLevels;
            if (changesSize(pass.kernel) || levels) {
                // These read a picture of another size than they write.
                const QSize read = levels ? sizeOf(inputs[1]) : from;
                std::vector<float> sized = pass.parameters;
                sized.push_back(static_cast<float>(read.width()));
                sized.push_back(static_cast<float>(read.height()));
                current = write(code(pass.kernel), sized, inputs, size);
            } else {
                current = write(code(pass.kernel), pass.parameters, inputs, size);
            }
        }
        maskRun_ = -1;
        return current;
    }

    QSize sizeOf(int value) const { return program_.sizes[static_cast<std::size_t>(value)]; }

    // Keeps the steps the result depends on.
    void finish(int result) {
        if (!program_.steps.empty() && program_.steps.back().output == result && program_.steps.back().maskRun >= 0) {
            // A mask as the picture: a copy (ColorOps without ops).
            result = write(code(EffectKernel::ColorOps), {0.0F}, {result, -1, -1}, sizeOf(result));
        }
        program_.result = result;
        std::vector<char> needed(program_.sizes.size(), 0);
        needed[static_cast<std::size_t>(result)] = 1;
        for (auto step = program_.steps.rbegin(); step != program_.steps.rend(); ++step) {
            if (!needed[static_cast<std::size_t>(step->output)]) {
                step->output = -1;
                continue;
            }
            for (const int input : step->inputs) {
                if (input >= 0) {
                    needed[static_cast<std::size_t>(input)] = 1;
                }
            }
        }
        program_.steps.erase(std::remove_if(program_.steps.begin(), program_.steps.end(),
                                            [](const auto& step) { return step.output < 0; }),
                             program_.steps.end());
    }

private:
    int fail() {
        program_.valid = false;
        maskRun_ = -1;
        return 0;
    }

    static std::vector<float> fitParameters(const QSize& size, const QRectF& content) {
        const auto width = static_cast<float>(size.width());
        const auto height = static_cast<float>(size.height());
        return {width, height, static_cast<float>(content.x()), static_cast<float>(content.y()),
                static_cast<float>(content.width()), static_cast<float>(content.height()),
                width / static_cast<float>(content.width()), height / static_cast<float>(content.height())};
    }

    // The picture of a slot fitted into `canvas`; transparent without one.
    int mediaSource(const EffectPass& pass, const QSize& canvas, int media, int mediaCount) {
        const int slot = static_cast<int>(std::max(0.0F, pass.parameters[0]));
        if (slot >= mediaCount || sizeOf(media + slot).isEmpty()) {
            return clear(canvas);
        }
        const int input = working(media + slot);
        if (pass.parameters.size() < MediaTransformStart + TransformFloats) {
            const QRect content = EffectChain::contentOf(pass, sizeOf(input), canvas);
            return write(CompositionKernel::Fit, fitParameters(sizeOf(input), content), {input, -1, -1}, canvas);
        }
        // With a folded Transform: sampled once, uncropped.
        return sampled(input, EffectChain::sampling(pass, sizeOf(input), canvas), canvas);
    }

    int sampled(int input, const PictureSampling& sampling, const QSize& canvas) {
        return write(CompositionKernel::MediaTransform, {sampling.begin(), sampling.end()}, {input, -1, -1}, canvas);
    }

    CompositionProgram& program_;
    std::vector<char> toWorking_; // per input
    std::vector<int> working_;    // per input: its working-space value, -1 = not made yet
    int maskRun_ = -1;
    int maskRuns_ = 0;
};

// What bilinear or bicubic sampling through a homography reads: `p` maps the
// distance of a pixel position to the middle of `output`, divided by `unit`,
// to that in the input, times `unit` and moved by (moveX, moveY).
PixelRegion sampledRegion(const float* p, double unit, double moveX, double moveY, bool mirrored, const PixelRegion& target,
                          const QSize& output, const QSize& input) {
    const double w = output.width();
    const double h = output.height();
    double lowX = 1e9;
    double lowY = 1e9;
    double highX = -1e9;
    double highY = -1e9;
    // A line stays a line, so the corners bound the area. Two pixels more
    // cover the footprint of minified pixels.
    for (const double x : {target.x0 - 2.0, target.x1 + 2.0}) {
        for (const double y : {target.y0 - 2.0, target.y1 + 2.0}) {
            const double ox = (x - 0.5 * w) / unit;
            const double oy = (y - 0.5 * h) / unit;
            const double z = p[6] * ox + p[7] * oy + p[8];
            if (!(z > 1e-4)) {
                return PixelRegion::whole(input); // the horizon crosses the area
            }
            const double ix = (p[0] * ox + p[1] * oy + p[2]) / z * unit + moveX;
            const double iy = (p[3] * ox + p[4] * oy + p[5]) / z * unit + moveY;
            lowX = std::min(lowX, ix);
            highX = std::max(highX, ix);
            lowY = std::min(lowY, iy);
            highY = std::max(highY, iy);
        }
    }
    const auto pixel = [](double value) { return static_cast<int>(std::clamp(value, -1e8, 1e8)); };
    const PixelRegion area{pixel(std::floor(lowX)) - 2, pixel(std::floor(lowY)) - 2, pixel(std::ceil(highX)) + 4,
                           pixel(std::ceil(highY)) + 4};
    return mirrored && !PixelRegion::whole(input).contains(area) ? PixelRegion::whole(input) : area;
}

// Kernel Transform (working_effects.comp transformed()).
PixelRegion transformRegion(const float* p, const PixelRegion& target, const QSize& output, const QSize& input) {
    return sampledRegion(p, output.height(), 0.5 * output.width() - 0.5 + p[11], 0.5 * output.height() - 0.5 + p[12],
                         static_cast<int>(p[9] + 0.5F) == 2, target, output, input);
}

// Kernel Paint: where strokes take their pictures from; index 0 = the current
// picture, 1 = the painting, which is read at the target as well.
PixelRegion paintRegion(const float* p, int index, const PixelRegion& target, const QSize& output) {
    using namespace PaintProgram;
    PixelRegion area = target;
    const double h = output.height();
    for (int stroke = 0; stroke < static_cast<int>(p[0]); ++stroke) {
        const float* s = p + Header + stroke * StrokeFloats;
        if (s[Elsewhere] < 0.5F || static_cast<int>(s[Source]) != index + 1) {
            continue;
        }
        for (const double x : {target.x0 / h, target.x1 / h}) {
            for (const double y : {target.y0 / h, target.y1 / h}) {
                const float* m = s + Matrix;
                const int px = static_cast<int>(std::floor(std::clamp((m[0] * x + m[1] * y + m[2]) * h, -1e6, 1e6)));
                const int py = static_cast<int>(std::floor(std::clamp((m[3] * x + m[4] * y + m[5]) * h, -1e6, 1e6)));
                area = area.united({px - 2, py - 2, px + 3, py + 3});
            }
        }
    }
    return area;
}

// Kernel CornerPin: what the full picture or its `level` gives to all moments.
PixelRegion pinRegion(const float* p, bool level, const PixelRegion& target, const QSize& output, const QSize& input) {
    const int moments = static_cast<int>(p[PinProgram::Moments] + 0.5F);
    PixelRegion area;
    for (int moment = 0; moment < moments; ++moment) {
        const PixelRegion read = sampledRegion(p + PinProgram::Matrices + moment * 9, output.height(), 0.5 * output.width() - 0.5,
                                               0.5 * output.height() - 0.5, false, target, output, output);
        area = moment == 0 ? read : area.united(read);
    }
    if (level) {
        const int smaller = 1 << static_cast<int>(p[PinProgram::Level] + 0.5F);
        const auto divided = [smaller](int value) { return static_cast<int>(std::floor(static_cast<double>(value) / smaller)); };
        area = PixelRegion{divided(area.x0), divided(area.y0), divided(area.x1) + 1, divided(area.y1) + 1}.grown(2, 2);
    }
    return area.within(input);
}

// Kernel Mix: moving layers read beside the pixel they write.
PixelRegion mixRegion(const float* p, int index, const PixelRegion& target, const QSize& size) {
    const auto kind = static_cast<TransitionKind>(static_cast<int>(p[1] + 0.5F));
    if (const TransitionProgram::Reach reach = TransitionProgram::reachOf(p, size); reach.anywhere) {
        return PixelRegion::whole(size);
    } else if (reach.across > 0) {
        // Mirrored at the edges: what lies beyond is inside again.
        const PixelRegion area = target.grown(reach.across, reach.down);
        return PixelRegion::whole(size).contains(area) ? area : PixelRegion::whole(size);
    }
    if (kind != TransitionKind::Slide && kind != TransitionKind::Push) {
        return target;
    }
    const bool incoming = (index == 1) == (p[3] > 0.5F);
    if (!incoming && kind == TransitionKind::Slide) {
        return target;
    }
    const double dx = p[4];
    const double dy = p[5];
    const double travel = std::min(dx != 0.0 ? size.width() / std::abs(dx) : 1e9,
                                   dy != 0.0 ? size.height() / std::abs(dy) : 1e9);
    const double half = 0.5 * std::max(p[11], 0.0F) * travel + 1.0;
    PixelRegion area;
    for (const double moved : {p[2] * travel - half, p[2] * travel + half}) {
        const double shift = incoming ? travel - moved : -moved;
        area = area.united(target.moved(static_cast<int>(std::lround(dx * shift)),
                                        static_cast<int>(std::lround(dy * shift))));
    }
    return area.grown(2, 2);
}

PixelRegion fitRegion(const float* p, const PixelRegion& target) {
    const double scaleX = p[6];
    const double scaleY = p[7];
    return PixelRegion{static_cast<int>(std::floor((target.x0 - p[2]) * scaleX)),
                       static_cast<int>(std::floor((target.y0 - p[3]) * scaleY)),
                       static_cast<int>(std::ceil((target.x1 - p[2]) * scaleX)),
                       static_cast<int>(std::ceil((target.y1 - p[3]) * scaleY))}
        .grown(2, 2);
}

int half(int value) { return value >= 0 ? value / 2 : -((1 - value) / 2); }

} // namespace

CompositionProgram CompositionProgram::build(const FrameComposition& composition, const CompositionInputs& inputs) {
    CompositionProgram program;
    Builder builder(program);
    builder.external(inputs.primary);
    builder.external(inputs.secondary);
    for (const auto& picture : inputs.primaryMedia) {
        builder.external(picture);
    }
    for (const auto& picture : inputs.secondaryMedia) {
        builder.external(picture);
    }
    if (inputs.primary.size.isEmpty()) {
        return program;
    }
    const int primaryMedia = 2;
    const auto primaryCount = static_cast<int>(inputs.primaryMedia.size());
    const int secondaryMedia = primaryMedia + primaryCount;
    if (!composition.usesCanvas()) {
        builder.finish(builder.run(composition.flattened(), builder.working(0), primaryMedia, primaryCount));
        return program;
    }
    const QSize& canvas = composition.canvas;
    const bool onCanvas = composition.effectsOnCanvas;
    // The slots of `below` come after those of the primary.
    const int own = std::min(primaryCount, static_cast<int>(composition.primary.chain().media().size()));
    int value = builder.layer(composition.primary, 0, primaryMedia, own, canvas, onCanvas);
    if (composition.hasSecondary && !inputs.secondary.size.isEmpty()) {
        const int other = builder.layer(composition.secondary, 1, secondaryMedia,
                                        static_cast<int>(inputs.secondaryMedia.size()), canvas, onCanvas);
        const std::vector<float> mix = composition.mixParameters();
        value = TransitionProgram::isMorph(mix) ? builder.run(TransitionProgram::morph(mix, canvas), value, other, 1)
                                                : builder.write(CompositionKernel::Mix, mix, {value, other, -1}, canvas);
    }
    int slot = primaryMedia + own;
    if (composition.isLayered()) {
        int background = -1; // nothing yet
        for (const FrameComposition::Below& below : composition.below) {
            const int nodes = static_cast<int>(below.layer.chain().media().size());
            int input = -1;
            if (below.isMade()) {
                input = builder.clear(below.madeSize);
            } else if (slot < secondaryMedia) {
                input = slot++;
            }
            const int first = slot;
            slot += nodes;
            if (input < 0 || builder.sizeOf(input).isEmpty()) {
                continue; // its picture is not there (yet)
            }
            const int count = std::clamp(secondaryMedia - first, 0, nodes);
            const int picture = builder.layer(below.layer, input, first, count, canvas, onCanvas);
            const MergeMode mode = below.layer.look.blend;
            // Over nothing a picture is itself.
            background = background < 0 && mode == MergeMode::Over
                             ? picture
                             : builder.merge(picture, background < 0 ? builder.clear(canvas) : background, mode, canvas);
        }
        value = builder.merge(value, background < 0 ? builder.clear(canvas) : background, composition.primary.look.blend, canvas);
    }
    builder.finish(builder.run(composition.timeline, value, slot, std::max(0, secondaryMedia - slot)));
    return program;
}

PixelRegion CompositionProgram::inputRegion(const Step& step, int index, const PixelRegion& target) const {
    const float* p = parameters.data() + step.parameters;
    const QSize input = sizes[static_cast<std::size_t>(step.inputs[static_cast<std::size_t>(index)])];
    const QSize output = sizes[static_cast<std::size_t>(step.output)];
    PixelRegion area = target;
    if (step.kernel == CompositionKernel::Mix) {
        area = mixRegion(p, index, target, output);
    } else if (step.kernel == CompositionKernel::Fit) {
        area = fitRegion(p, target);
    } else if (step.kernel == CompositionKernel::MediaTransform) {
        area = sampledRegion(p, 1.0, 0.0, 0.0, false, target, output, input);
    } else if (step.kernel == code(EffectKernel::PlateGrain)) {
        // Copies noise from anywhere in the held picture.
        area = index == 1 ? PixelRegion::whole(input) : target;
    } else if (step.kernel == code(EffectKernel::DefocusPack) || step.kernel == code(EffectKernel::DefocusLevels) ||
               (step.kernel == code(EffectKernel::DefocusGather) && index > 0)) {
        area = PixelRegion::whole(input); // levels and tiles of the whole picture
    } else if ((step.kernel == code(EffectKernel::FlowData) && index == 1) || step.kernel == code(EffectKernel::FlowLayer) ||
               step.kernel == code(EffectKernel::FlowBlend)) {
        area = PixelRegion::whole(input); // the motion can lead anywhere
    } else if (step.kernel == code(EffectKernel::VectorBlur)) {
        const int reach = static_cast<int>(p[7]) + 1;
        area = index == 1 ? PixelRegion::whole(input) : target.grown(reach, reach);
    } else if (step.kernel == code(EffectKernel::Displace)) {
        // The map and its slopes around a pixel. The picture as far as it moves and as
        // wide as it is squeezed there; over the edge it may go on at the other side.
        const int reach = index == 0 ? 2 : 2 * static_cast<int>(p[DisplaceProgram::Limit]) + 6;
        area = index == 1 && p[DisplaceProgram::Edge] > 1.5F ? PixelRegion::whole(input) : target.grown(reach, reach);
    } else if (step.kernel == code(EffectKernel::FlareTiles) || step.kernel == code(EffectKernel::FlareGather) ||
               step.kernel == code(EffectKernel::FlareLights) ||
               (step.kernel == code(EffectKernel::FlareDraw) && index == 0 && p[FlareProgram::Detected] > 0.0F)) {
        area = PixelRegion::whole(input); // the lights of the whole picture
    } else if (step.kernel == code(EffectKernel::FlowRelax)) {
        area = target.grown(1, 1);
    } else if (step.kernel == code(EffectKernel::Paint)) {
        area = paintRegion(p, index, target, output);
    } else if (step.kernel == code(EffectKernel::Text)) {
        area = PixelRegion::whole(input); // glyphs lie anywhere in the atlas, the filling can be turned
    } else if (step.kernel == code(EffectKernel::Lut)) {
        area = index == 1 ? PixelRegion::whole(input) : target;
    } else if (step.kernel == code(EffectKernel::CornerPin)) {
        area = pinRegion(p, index == 0, target, output, input);
    } else if (index == 0) {
        switch (static_cast<EffectKernel>(step.kernel)) {
        case EffectKernel::BlurHorizontal:
        case EffectKernel::BlurVertical: {
            const int stride = std::max(1, static_cast<int>(p[2]));
            const int reach = (static_cast<int>(p[1]) + stride - 1) / stride * stride;
            area = step.kernel == code(EffectKernel::BlurHorizontal) ? target.grown(reach, 0)
                                                                     : target.grown(0, reach);
            break;
        }
        case EffectKernel::Sharpen: {
            const int reach = std::max(1, static_cast<int>(p[1] + 0.5F));
            area = target.grown(reach, reach);
            break;
        }
        case EffectKernel::Morphology: {
            const int reach = static_cast<int>(std::abs(p[0])) + 1;
            area = p[1] > 0.5F ? target.grown(0, reach) : target.grown(reach, 0);
            break;
        }
        case EffectKernel::MatteRange: {
            const int reach = static_cast<int>(p[0]);
            area = p[1] > 0.5F ? target.grown(0, reach) : target.grown(reach, 0);
            break;
        }
        case EffectKernel::GuidedSolve:
        case EffectKernel::GuidedMean: {
            const int reach = static_cast<int>(p[0]);
            area = target.grown(reach, reach);
            break;
        }
        case EffectKernel::DefocusGather: {
            // The discs of class 0; wider ones come from the levels.
            constexpr int Reach = 2 * static_cast<int>(DefocusProgram::ClassRadius) + 2;
            area = target.grown(Reach, Reach);
            break;
        }
        case EffectKernel::FlowMedian: area = target.grown(1, 1); break;
        case EffectKernel::FlowFeatures: area = target.grown(2, 2); break;
        case EffectKernel::VelocityTiles: {
            constexpr int Tile = VectorBlur::Tile;
            area = {Tile * target.x0, Tile * target.y0, Tile * target.x1, Tile * target.y1};
            break;
        }
        case EffectKernel::VelocitySpread: {
            const int reach = static_cast<int>(p[0]);
            area = target.grown(reach, reach);
            break;
        }
        case EffectKernel::GlowDown:
        case EffectKernel::FlowDown:
        case EffectKernel::FillDown:
            area = PixelRegion{2 * target.x0, 2 * target.y0, 2 * target.x1, 2 * target.y1}.grown(1, 1);
            break;
        case EffectKernel::DistanceSeed:
            area = PixelRegion{2 * target.x0, 2 * target.y0, 2 * target.x1, 2 * target.y1}.grown(3, 3);
            break;
        case EffectKernel::DistanceFlood: {
            const int reach = static_cast<int>(p[0]);
            area = target.grown(reach, reach);
            break;
        }
        case EffectKernel::DistanceMask:
            area = PixelRegion{target.x0 / 2, target.y0 / 2, target.x1 / 2 + 1, target.y1 / 2 + 1}.grown(1, 1);
            break;
        case EffectKernel::GlowUp:
        case EffectKernel::FlowUp:
        case EffectKernel::FillUp:
            area = PixelRegion{half(target.x0), half(target.y0), half(target.x1) + 1, half(target.y1) + 1}.grown(2, 2);
            break;
        case EffectKernel::GuidedApply: {
            const double scale = p[2] > 0.0F ? p[2] : 1.0;
            area = PixelRegion{static_cast<int>(std::floor(target.x0 / scale)),
                               static_cast<int>(std::floor(target.y0 / scale)),
                               static_cast<int>(std::ceil(target.x1 / scale)),
                               static_cast<int>(std::ceil(target.y1 / scale))}
                       .grown(2, 2);
            break;
        }
        case EffectKernel::GlowAberration: {
            const double reachX = std::abs(p[0]) * 0.5 * output.width();
            const double reachY = std::abs(p[0]) * 0.5 * output.height();
            area = target.grown(static_cast<int>(std::ceil(reachX)) + 2, static_cast<int>(std::ceil(reachY)) + 2);
            break;
        }
        case EffectKernel::Transform: area = transformRegion(p, target, output, input); break;
        case EffectKernel::LensDistort:
        case EffectKernel::GridWarp: area = PixelRegion::whole(input); break;
        default: break;
        }
    }
    return area.within(input);
}
