#include "TemplateParts.h"

namespace {

using namespace TemplateParts;

constexpr auto Linear = KeyframeInterpolation::Linear;
constexpr auto Hold = KeyframeInterpolation::Hold;

constexpr float styleOf(TextProgram::RevealStyle style) { return static_cast<float>(static_cast<int>(style)); }

// A text over the picture.
int onPicture(GraphWriter& w, int text) {
    w.wire(Picture, text);
    return text;
}

int clean(GraphWriter& w) {
    const int text = w.words(tr("Title"), 140.0F, 0.0F, 0.0F, {{"tracking", 0.02F}});
    w.fadeIn(text, 0.0, 0.6);
    return onPicture(w, text);
}

int headline(GraphWriter& w) {
    const int text = w.words(tr("HEADLINE"), 220.0F, 0.0F, 0.0F,
                             {{"bold", 1.0F}, {"tracking", 0.04F}, {"outlineWidth", 5.0F}, {"shadowOpacity", 0.7F}, {"shadowX", 0.0F}, {"shadowY", 10.0F}, {"shadowBlur", 24.0F}});
    w.key(text, "scale", 0.0, 1.25F);
    w.key(text, "scale", 0.7, 1.0F);
    w.fadeIn(text, 0.0, 0.4);
    return onPicture(w, text);
}

// Out of the blur, the letters drift apart as long as it stands.
int cinematic(GraphWriter& w) {
    const int text = w.words(tr("A NEW BEGINNING"), 110.0F, 0.0F, 0.0F,
                             {{"tracking", 0.18F}, {"revealStyle", styleOf(TextProgram::RevealStyle::Fade)}, {"revealOverlap", 12.0F}});
    w.key(text, "tracking", 0.0, 0.18F, Linear);
    w.key(text, "tracking", 5.0, 0.42F, Linear);
    w.key(text, "reveal", 0.0, 0.0F);
    w.key(text, "reveal", 1.6, 1.0F);
    const int soft = w.node("blur.gaussian", {{"radius", 0.0F}});
    w.wire(alone(w, text), soft);
    w.key(soft, "radius", 0.0, w.pixels(26.0F));
    w.key(soft, "radius", 1.4, 0.0F);
    return w.over(Picture, soft);
}

int typewriter(GraphWriter& w) {
    const int text = w.words(tr("Every story starts\nwith a first word."), 84.0F, 0.0F, 0.0F);
    w.key(text, "reveal", 0.0, 0.0F, Linear);
    w.key(text, "reveal", 2.5, 1.0F, Linear);
    return onPicture(w, text);
}

// Red leaves the letters to one side, blue and green to the other, in jumps
// that calm down.
int glitch(GraphWriter& w) {
    const int clear = alone(w, w.words(tr("SIGNAL LOST"), 190.0F, 0.0F, 0.0F, {{"bold", 1.0F}, {"tracking", 0.03F}}));
    // The lines of the tape, and the band where the head loses its track.
    std::vector<BezierShape> tape;
    for (int line = 0; line < 45; ++line) {
        tape.push_back(w.roundedBox({0.0F, -270.0F + 12.0F * static_cast<float>(line), w.width(), 4.0F}, 0.0F));
    }
    const int lined = w.over(clear, w.solid({0.0F, 0.0F, 0.0F}), w.shapes(std::move(tape), {{"opacity", 0.35F}}), {{"mode", static_cast<float>(static_cast<int>(MergeMode::Atop))}});
    const int band = w.rectangle({0.0F, 0.0F, w.width(), 70.0F});
    w.drive(band, "centerY", QStringLiteral("0.3+0.4*(time*0.6-floor(time*0.6))"));
    const int torn = w.node("composite.merge", {{"translateX", 0.035F}, {"mode", static_cast<float>(static_cast<int>(MergeMode::Over))}});
    w.wire(lined, torn);
    w.wire(lined, torn, EffectPorts::Second);
    w.wire(band, torn, EffectPorts::Mask);
    const int text = torn;
    constexpr float Jumps[] = {0.09F, -0.05F, 0.03F, -0.075F, 0.0F, 0.045F, -0.02F, 0.0F, 0.012F, 0.0F};
    constexpr float Shown[] = {0.0F, 1.0F, 0.25F, 1.0F, 0.6F, 1.0F, 0.15F, 1.0F, 1.0F, 1.0F};
    const auto moved = [&](float side, const char* first, const char* second) {
        const int place = w.node("transform.transform");
        w.wire(text, place);
        for (int step = 0; step < 10; ++step) {
            const double at = 0.08 * step;
            w.key(place, "translateX", at, side * Jumps[step], Hold);
            const float calm = step < 8 ? 1.0F : 0.0F;
            w.key(place, "translateY", at, calm * side * 0.25F * Jumps[(step + 3) % 10], Hold);
            w.key(place, "scaleY", at, 1.0F + calm * 1.5F * Jumps[(step + 5) % 10], Hold);
        }
        // Takes the other colours away: a x k1 + k2 with both 0.
        const int without = w.node("composite.math", {{"operation", 7.0F}, {"k1", 0.0F}, {"channelR", 0.0F}, {"channelG", 0.0F}, {"channelB", 0.0F}, {"channelA", 0.0F}});
        w.set(without, first, 1.0F);
        if (second) {
            w.set(without, second, 1.0F);
        }
        w.wire(place, without);
        return without;
    };
    for (int step = 0; step < 10; ++step) {
        w.key(clear, "fillOpacity", 0.08 * step, Shown[step], Hold);
    }
    const int red = moved(1.0F, "channelG", "channelB");
    const int cyan = moved(-1.0F, "channelR", nullptr);
    constexpr float Lighten = 7.0F; // of the merge modes: the colours together again
    return w.over(Picture, w.over(red, cyan, EffectStack::Unconnected, {{"mode", Lighten}}));
}

// Brushed metal under soft boxes: they are a picture of nodes around the scene.
int metal(GraphWriter& w) {
    int studio = w.solid({0.13F, 0.135F, 0.15F});
    const auto lamp = [&](float x, float y, float width, float height, const GraphWriter::Rgb& colour) {
        studio = w.over(studio, w.solid(colour), w.rectangle({x, y, width, height}, {{"feather", w.pixels(60.0F)}}));
    };
    lamp(0.0F, -330.0F, w.width() * 0.9F, 150.0F, {1.0F, 1.0F, 1.0F});
    lamp(-0.3F * w.width(), 0.0F, 0.09F * w.width(), 620.0F, {1.0F, 0.72F, 0.42F});
    lamp(0.28F * w.width(), 40.0F, 0.09F * w.width(), 560.0F, {0.4F, 0.62F, 1.0F});
    const int around = w.node("scene3d.light", {{"type", 3.0F}, {"intensity", 2.6F}});
    w.wire(studio, around);
    const int key = w.node("scene3d.light", {{"intensity", 2.5F}, {"rotateX", -35.0F}, {"rotateY", 30.0F}, {"shadows", 0.0F}});
    const int rim = w.node("scene3d.light", {{"intensity", 6.0F}, {"rotateX", -30.0F}, {"rotateY", 165.0F}, {"shadows", 0.0F}}); // from behind
    w.colour(rim, "color", {1.0F, 0.82F, 0.6F});

    const int text = w.node("scene3d.text", {{"size", 1.0F}, {"depth", 0.35F}, {"bevelWidth", 0.03F}, {"bold", 1.0F}, {"metallic", 1.0F}, {"roughness", 0.28F},
                                             {"bevelOwn", 1.0F}, {"bevelMetallic", 1.0F}, {"bevelRoughness", 0.1F}, {"sidesOwn", 1.0F}, {"sidesMetallic", 1.0F}, {"sidesRoughness", 0.4F}});
    w.say(text, tr("METAL"));
    w.colour(text, "color", {1.0F, 0.71F, 0.29F}); // gold
    w.colour(text, "bevelColor", {1.0F, 0.86F, 0.57F});
    w.colour(text, "sidesColor", {0.42F, 0.24F, 0.07F});
    w.key(text, "rotateY", 0.0, -65.0F);
    w.key(text, "rotateY", 1.6, -12.0F);
    w.key(text, "rotateY", 5.0, 8.0F, Linear);
    w.key(text, "depth", 0.0, 0.0F);
    w.key(text, "depth", 1.2, 0.35F);

    const int camera = w.node("scene3d.camera", {{"translateZ", 5.2F}, {"focalLength", 40.0F}});
    return shoot(w, text, camera, {around, key, rim}, Picture, {{"ambient", 0.0F}});
}

int kinetic(GraphWriter& w) {
    const int text = w.words(tr("Every word lands\nright on the beat"), 104.0F, 0.0F, 330.0F,
                             {{"bold", 1.0F}, {"outlineWidth", 7.0F}, {"shadowOpacity", 0.5F}, {"shadowX", 0.0F}, {"shadowY", 8.0F},
                              {"revealStyle", styleOf(TextProgram::RevealStyle::Pop)}, {"revealOverlap", 1.5F}});
    w.colour(text, "fill", {1.0F, 0.86F, 0.12F});
    w.key(text, "reveal", 0.0, 0.0F, Linear);
    w.key(text, "reveal", 1.8, 1.0F, Linear);
    return onPicture(w, text);
}

// The words of a subtitle pop up in a box that keeps up with them.
int box(GraphWriter& w) {
    const Box panel{0.0F, 360.0F, 980.0F, 120.0F};
    const int shape = w.after(w.shapes({w.roundedBox({0.0F, 0.0F, panel.width, panel.height}, 26.0F)}), "mask.transform", {{"offsetY", w.pixels(panel.y)}});
    w.key(shape, "scaleX", 0.0, 0.3F);
    w.key(shape, "scaleX", 0.35, 1.03F);
    w.key(shape, "scaleX", 0.5, 1.0F);
    w.key(shape, "scaleY", 0.0, 0.6F);
    w.key(shape, "scaleY", 0.25, 1.0F);
    const int text = w.words(tr("This changes everything"), 68.0F, panel.x, panel.y, {{"bold", 1.0F}, {"revealStyle", styleOf(TextProgram::RevealStyle::Pop)}, {"revealOverlap", 1.2F}});
    w.key(text, "reveal", 0.2, 0.0F, Linear);
    w.key(text, "reveal", 1.3, 1.0F, Linear);
    w.wire(w.over(Picture, w.solid({0.02F, 0.02F, 0.03F}, 0.86F), shape), text);
    return text;
}

// An empty media node fills the letters.
int textured(GraphWriter& w) {
    const int text = w.words(tr("TEXTURE"), 300.0F, 0.0F, 0.0F, {{"bold", 1.0F}, {"outlineWidth", 3.0F}});
    w.key(text, "uvScale", 0.0, 1.0F);
    w.key(text, "uvScale", 5.0, 1.2F);
    w.fadeIn(text, 0.0, 0.4);
    w.wire(w.node("composite.media", {{"fit", 1.0F}}), text, EffectPorts::Second);
    return onPicture(w, text);
}

} // namespace

const std::vector<TemplateGraphs::Template>& TemplateGraphs::titles() {
    static const std::vector<Template> list{
        {"title.clean", QT_TRANSLATE_NOOP("Templates", "Clean Title"), QT_TRANSLATE_NOOP("Templates", "White, centered, fades in"), clean},
        {"title.headline", QT_TRANSLATE_NOOP("Templates", "Centered Headline"), QT_TRANSLATE_NOOP("Templates", "Large and bold with outline and shadow, settles into place"), headline},
        {"title.cinematic", QT_TRANSLATE_NOOP("Templates", "Cinematic Fade & Tracking"), QT_TRANSLATE_NOOP("Templates", "Comes out of a blur, the letters drift apart"), cinematic},
        {"title.typewriter", QT_TRANSLATE_NOOP("Templates", "Typewriter Reveal"), QT_TRANSLATE_NOOP("Templates", "Letter by letter"), typewriter},
        {"title.glitch", QT_TRANSLATE_NOOP("Templates", "Glitch / VHS Signal Break"), QT_TRANSLATE_NOOP("Templates", "The colors jump apart, then hold still; a torn band runs over tape lines"), glitch},
        {"title.metal", QT_TRANSLATE_NOOP("Templates", "3D Metallic Extrude & Rim-Light"), QT_TRANSLATE_NOOP("Templates", "Real 3D letters of metal turn into view, lit from behind"), metal},
        {"title.shatter", QT_TRANSLATE_NOOP("Templates", "RBD Shatter Title"), QT_TRANSLATE_NOOP("Templates", "Stone letters burst into pieces: rigid bodies of the Simulation Subnet"), shatterTitle},
        {"title.kinetic", QT_TRANSLATE_NOOP("Templates", "Kinetic Subtitles"), QT_TRANSLATE_NOOP("Templates", "Word by word, each one pops up"), kinetic},
        {"title.box", QT_TRANSLATE_NOOP("Templates", "Kinetic Subtitle Box"), QT_TRANSLATE_NOOP("Templates", "A rounded box springs open, the words land in it"), box},
        {"title.textured", QT_TRANSLATE_NOOP("Templates", "Textured / Video-Fill Title"),
         QT_TRANSLATE_NOOP("Templates", "Drop a picture or video into the node graph: it fills the letters"), textured}};
    return list;
}
