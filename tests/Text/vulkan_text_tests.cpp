// Text (backend/Text, kernel Text): glyphs against the font filled by QPainter,
// the GPU against the CPU reference in every style and title, one distance field
// for every size, what setting and drawing cost.
//
//   FX_UI_GRAB=<directory>   saves the titles

#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"
#include "Support/ScreenShot.h"

#include "backend/Effects/Catalog/TextValues.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/Text/GlyphField.h"
#include "backend/Text/TextLayout.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QPainter>
#include <QPainterPath>

using namespace fxtest;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

// One text over nothing, as the node draws it.
EffectChain textChain(const QString& words, float size, const std::vector<std::pair<int, float>>& values = {}, const QString& font = {}) {
    EffectStack stack;
    EffectInstance node = EffectStack::instanceOf(QLatin1String(TextValues::EffectId));
    require(!node.effectId.isEmpty() && node.values.size() == TextValues::Count, text("The Text node and TextValues belong together."));
    node.text = words;
    node.font = font;
    node.values[TextValues::Size] = size;
    for (const auto& [index, value] : values) {
        node.values[static_cast<std::size_t>(index)] = value;
    }
    stack.append(std::move(node));
    return stack.chain(contextOf(QSize(480, 270)));
}

QImage clear(const QSize& size) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    image.fill(Qt::transparent);
    return image;
}

// Coverage against the outlines of the font filled by QPainter.
void testGlyphs() {
    const QSize size(900, 300);
    for (const float em : {24.0F, 90.0F, 260.0F}) {
        const QString words = em > 200.0F ? text("AgWk") : text("Sphinx & Quartz, 0189");
        const QImage drawn = textChain(words, em).applyReference(clear(size));
        QFont font(QFontDatabase::systemFont(QFontDatabase::GeneralFont).family());
        font.setPixelSize(1000);
        font.setHintingPreference(QFont::PreferNoHinting);
        const QFontMetricsF metrics(font);
        QPainterPath path;
        path.addText(-metrics.horizontalAdvance(words) / 2.0, (metrics.ascent() - metrics.descent()) / 2.0, font, words);
        constexpr int Fine = 8;
        QImage large(size * Fine, QImage::Format_Grayscale8);
        large.fill(Qt::black);
        {
            QPainter painter(&large);
            painter.translate(large.width() / 2.0, large.height() / 2.0);
            painter.scale(em / 1000.0 * Fine, em / 1000.0 * Fine);
            painter.fillPath(path.simplified(), Qt::white);
        }
        const QString shots = qEnvironmentVariable("FX_UI_GRAB");
        if (!shots.isEmpty()) {
            QImage pair(size.width(), 2 * size.height(), QImage::Format_Grayscale8);
            for (int y = 0; y < size.height(); ++y) {
                for (int x = 0; x < size.width(); ++x) {
                    pair.scanLine(y)[x] = static_cast<uchar>(255.0F * pixelOf(drawn, x, y)[3]);
                    pair.scanLine(y + size.height())[x] = large.constScanLine(y * Fine + Fine / 2)[x * Fine + Fine / 2];
                }
            }
            pair.save(QDir(shots).filePath(QStringLiteral("glyphs_%1.png").arg(static_cast<int>(em))));
        }
        double sum = 0.0;
        double ink = 0.0;
        double worst = 0.0;
        int wrong = 0;
        for (int y = 0; y < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                int covered = 0;
                for (int j = 0; j < Fine; ++j) {
                    const uchar* row = large.constScanLine(y * Fine + j) + x * Fine;
                    for (int i = 0; i < Fine; ++i) {
                        covered += row[i] > 127 ? 1 : 0;
                    }
                }
                const double exact = covered / static_cast<double>(Fine * Fine);
                const double difference = std::abs(exact - static_cast<double>(pixelOf(drawn, x, y)[3]));
                sum += difference;
                ink += exact;
                worst = std::max(worst, difference);
                wrong += difference > 0.5 ? 1 : 0;
            }
        }
        std::printf("glyphs %3.0f px: %.2f %% of the ink differs, worst pixel %.2f, %d by more than half\n", static_cast<double>(em), 100.0 * sum / ink, worst, wrong);
        check(sum / ink < (em < 50.0F ? 0.05 : 0.015), QStringLiteral("Glyphs of %1 px differ from the font").arg(em));
        // Sharp notches (W, k) lose a pixel: the field has 48 texels per em.
        check(wrong < ink * 0.001, QStringLiteral("%1 pixels of %2 px glyphs are wrong").arg(wrong).arg(em));
    }
}

void testFields() {
    const int before = TextLayout::fieldsMade();
    QElapsedTimer timer;
    timer.start();
    const auto layout = TextLayout::of({text("The five boxing wizards jump quickly"), {}, true, false});
    const double first = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    const int made = TextLayout::fieldsMade() - before;
    const EffectChain small = textChain(text("The five boxing wizards jump quickly"), 20.0F, {{TextValues::Bold, 1.0F}});
    const EffectChain large = textChain(text("The five boxing wizards jump quickly"), 2000.0F, {{TextValues::Bold, 1.0F}});
    require(small.media().size() == 1 && small.media() == large.media() && small.media().front().isTable(),
            text("Every size draws from the same atlas."));
    check(TextLayout::fieldsMade() - before == made && layout->atlas == TextLayout::of({text("The five boxing wizards jump quickly"), {}, true, false})->atlas,
          text("Another size sets no text and makes no field."));
    timer.start();
    constexpr int Rounds = 2000;
    for (int i = 0; i < Rounds; ++i) {
        textChain(text("The five boxing wizards jump quickly"), 20.0F + static_cast<float>(i) * 0.1F, {{TextValues::Bold, 1.0F}});
    }
    const double again = static_cast<double>(timer.nsecsElapsed()) / 1e3 / Rounds;
    std::printf("set once: %.1f ms for %d fields, atlas %d x %d; per frame %.1f us\n", first, made, layout->atlas->width(), layout->atlas->height(), again);
    check(again < 200.0, text("A frame of an animated title must cost no setting."));
    // Nothing to show is nothing, not an error.
    for (const EffectChain& chain : {textChain({}, 80.0F), textChain(text(" \n "), 80.0F), textChain(text("A"), 80.0F, {{TextValues::Reveal, 0.0F}})}) {
        const QImage empty = chain.applyReference(clear(QSize(64, 36)));
        check(pixelOf(empty, 32, 18)[3] == 0.0F, text("An empty text is transparent."));
    }
}

// A broken or missing font gives outlines of any size: they must not take the memory of the computer.
void testBrokenOutlines() {
    const auto box = [](double size) {
        QPainterPath path;
        path.addRect(0.0, 0.0, size, 0.5);
        return path;
    };
    check(!GlyphField::of(box(2.0)).size.isEmpty(), text("A wide letter is drawn."));
    check(GlyphField::of(box(1e6)).size.isEmpty(), text("An outline far beyond a letter is left out."));
}

// A tracker at the Track port: the letters lie on the surface, in the same one pass.
void testTrack() {
    const QSize size(480, 270);
    const MotionMatrix tilt = MotionParameters{0.12, -0.05, 14.0, 1.25, 1.1, 0.08, 0.22, -0.13}.matrix();
    const auto chainWith = [&](const std::vector<std::pair<int, float>>& values, const std::optional<MotionMatrix>& motion) {
        EffectContext context = contextOf(size);
        context.text = text("Track");
        context.motion = motion;
        const EffectDefinition* definition = EffectCatalog::instance().find(QLatin1String(TextValues::EffectId));
        std::vector<float> all = definition->normalizedValues({});
        all[TextValues::Size] = 90.0F;
        all[TextValues::OutlineWidth] = 3.0F;
        for (const auto& [index, value] : values) {
            all[static_cast<std::size_t>(index)] = value;
        }
        EffectChain chain;
        require(chain.append({EffectKernel::Push, {}}) && definition->build(all, context, &chain), text("a tracked text"));
        return chain;
    };
    const auto apart = [&](const EffectChain& a, const EffectChain& b) {
        const QImage first = a.applyReference(clear(size));
        const QImage second = b.applyReference(clear(size));
        double sum = 0.0;
        double ink = 0.0;
        for (int y = 0; y < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                sum += std::abs(static_cast<double>(pixelOf(first, x, y)[3]) - static_cast<double>(pixelOf(second, x, y)[3]));
                ink += static_cast<double>(pixelOf(second, x, y)[3]);
            }
        }
        require(ink > 1000.0, text("the text shows"));
        return sum / ink;
    };
    const EffectChain still = chainWith({}, std::nullopt);
    const EffectChain tracked = chainWith({}, tilt);
    check(tracked.passes().size() == still.passes().size(), text("The track costs no pass."));
    EffectChain moved = still; // the picture of the letters, moved afterwards
    require(moved.appendTransform(tilt, 0, 1), text("a transform"));
    const double same = apart(tracked, moved);
    check(same < 0.05 && apart(still, moved) > 0.5, QStringLiteral("The letters follow the surface as a Transform would move them (%1 apart).").arg(same));
    const EffectChain back = chainWith({{TextValues::TrackMode, 1.0F}}, tilt);
    EffectChain undone = still;
    require(undone.appendTransform(*tilt.inverse(), 0, 1), text("a transform"));
    check(apart(back, undone) < 0.05, text("Stabilize takes the motion out."));
    // Offsets are pixels of the picture, after the motion.
    EffectChain shifted = tracked;
    require(shifted.appendPixelOffset(21.0, -13.0, 0, 0), text("an offset"));
    check(apart(chainWith({{TextValues::TrackX, 21.0F}, {TextValues::TrackY, -13.0F}}, tilt), shifted) < 1e-4, text("The offsets are pixels."));
    check(apart(chainWith({{TextValues::TrackMode, 1.0F}, {TextValues::TrackX, 30.0F}}, std::nullopt), still) == 0.0, text("Without a tracker they do nothing."));

    // In the graph, from a tracker node; no other stream fits.
    EffectStack stack;
    const int tracker = add(stack, "transform.tracker");
    const int words = add(stack, TextValues::EffectId);
    check(stack.connect(tracker, words, EffectPorts::Motion) && !stack.connect(EffectStack::MediaIn, words, EffectPorts::Motion),
          text("The Track port takes trackers only."));
    if (VulkanContext::shared(nullptr)) {
        GpuCheck gpu(clear(size));
        gpu.compare("text on a tilted surface", tracked);
        gpu.compare("text, stabilized", back);
    }
}

void testGpu(const QDir& shots) {
    const QSize size(480, 270);
    const ScreenShot shot = screenShot(size.width(), size.height());
    GpuCheck gpu(shot.picture);
    using namespace TextValues;
    const std::vector<std::pair<int, float>> styled{
        {Rotation, 12.0F}, {Scale, 1.3F}, {Italic, 1.0F}, {Fill, 6.0F}, {OutlineWidth, 3.0F}, {Outline, 0.1F}, {Outline + 2, 3.0F},
        {OutlineSoftness, 2.0F}, {ShadowOpacity, 0.8F}, {ShadowX, 7.0F}, {ShadowBlur, 9.0F}, {PositionX, -20.0F}};
    gpu.compare("text", textChain(text("GPU = CPU"), 70.0F));
    gpu.compare("text, 7 px", textChain(text("small print stays legible"), 7.0F));
    gpu.compare("text, larger than the picture", textChain(text("ß"), 900.0F));
    gpu.compare("text, lines, right, tracking", textChain(text("one\ntwo three\nfour"), 40.0F, {{Alignment, 2.0F}, {Tracking, 0.2F}, {LineSpacing, 0.8F}}));
    gpu.compare("text, half revealed", textChain(text("one\ntwo three"), 50.0F, {{Reveal, 0.5F}}));
    gpu.compare("text, HDR, outline, shadow", textChain(text("Styled"), 90.0F, styled));

    // A picture fills the letters, turned and scaled.
    EffectStack stack;
    const int media = add(stack, "composite.media", {{"fit", 1.0F}});
    stack.setMedia(0, text("fill"));
    const int words = add(stack, TextValues::EffectId, {{"size", 150.0F}, {"uvScale", 1.4F}, {"uvOffsetX", 0.1F}, {"uvRotation", 30.0F},
                                                        {"shadowOpacity", 0.5F}, {"outlineWidth", 2.0F}});
    stack.setText(1, text("FILL"));
    wire(stack, EffectStack::MediaIn, words);
    wire(stack, media, words, EffectPorts::Second);
    wire(stack, words, EffectStack::MediaOut);
    const EffectChain filled = chainOf(stack, size);
    std::vector<QImage> pictures;
    for (const EffectMediaRequest& request : filled.media()) {
        pictures.push_back(request.isTable() ? QImage() : shot.foreground);
    }
    gpu.compare("text, filled by a picture", filled, pictures);
    const QImage white = [&stack, &size, &shot] {
        EffectStack open = stack;
        open.setMedia(0, {});
        return chainOf(open, size).applyReference(shot.picture);
    }();
    check(pixelOf(white, 240, 135)[3] == 1.0F && white != shot.picture, text("Without a picture the fill colour shows."));

    // What the text adds to a frame in 4K.
    const QSize large(3840, 2160);
    ExportComposition frame;
    frame.primary = {nullptr, clear(large)};
    const auto milliseconds = [&](const EffectChain& chain) {
        frame.composition.primary.effects = chain;
        gpu.render(frame, large);
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < 4; ++i) {
            gpu.render(frame, large);
        }
        return static_cast<double>(timer.nsecsElapsed()) / 4e6;
    };
    EffectChain copy;
    copy.append({EffectKernel::ColorOps, {0.0F}});
    const double without = milliseconds(copy);
    const double with = milliseconds(textChain(text("Eight lines of text\nare drawn at once"), 300.0F, {{OutlineWidth, 6.0F}}));
    std::printf("4K frame with upload and read back: %.1f ms, with text %.1f ms\n", without, with);
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    testGlyphs();
    testFields();
    testBrokenOutlines();
    testTrack();
    testGpu(QDir(qEnvironmentVariable("FX_UI_GRAB")));
    return finish("vulkan_text_tests");
}
