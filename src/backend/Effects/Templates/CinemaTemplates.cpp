// Looks and graphics of documentaries, thrillers and big pictures, and the credits.

#include "TemplateParts.h"

#include "backend/Effects/Stack/EffectChain.h"

namespace {

using namespace TemplateParts;

float modeOf(MergeMode mode) { return static_cast<float>(static_cast<int>(mode)); }

// --- Documentary ------------------------------------------------------------

int investigative(GraphWriter& w) {
    const int film = w.after(Picture, "color.film", {{"contrast", 0.35F}, {"shadowsBlue", 0.01F}, {"highlightsBlue", -0.006F}});
    const int calm = w.after(film, "color.correction", {{"saturation", 0.72F}, {"exposure", -0.08F}, {"softClip", 0.4F}});
    const int crisp = w.after(calm, "blur.sharpen", {{"amount", 0.35F}});
    return w.after(crisp, "stylize.vignette", {{"amount", 0.28F}, {"start", 0.75F}, {"softness", 0.8F}});
}

// The document lies on a table; the marker is drawn on it before the camera moves in.
int document(GraphWriter& w) {
    const Box line{0.12F * w.width(), -70.0F, 0.34F * w.width(), 62.0F};
    const int marker = w.rectangle(line, {{"feather", w.pixels(5.0F)}});
    openRight(w, marker, line, 1.8, 2.8);
    const int marked = w.over(Picture, w.solid({1.0F, 0.83F, 0.12F}), marker, {{"mode", modeOf(MergeMode::Multiply)}, {"mix", 0.9F}});
    const int aged = w.after(marked, "color.film", {{"contrast", 0.15F}, {"fade", 0.25F}, {"highlightsBlue", -0.03F}, {"shadowsRed", 0.012F}});
    const int card = w.after(aged, "scene3d.card");

    const float aspect = w.width() / 1080.0F;
    const float whole = aspect * 35.0F / 36.0F; // from here the card fills the width
    const int camera = w.node("scene3d.camera", {{"focalLength", 35.0F}});
    const auto place = [&](double at, float x, float y, float z, float tilt, float turn) {
        w.key(camera, "translateX", at, x);
        w.key(camera, "translateY", at, y);
        w.key(camera, "translateZ", at, z);
        w.key(camera, "rotateX", at, tilt);
        w.key(camera, "rotateY", at, turn);
    };
    const float x = line.x / 1080.0F;
    const float y = -line.y / 1080.0F;
    place(0.0, 0.0F, 0.0F, 1.12F * whole, 0.0F, 0.0F);
    place(2.2, x * 0.9F, y - 0.30F, 0.52F * whole, 26.0F, 6.0F);
    w.key(camera, "translateX", 6.0, x * 1.1F, KeyframeInterpolation::Linear);
    const int render = shoot(w, card, camera, {}, w.solid({0.018F, 0.014F, 0.011F}));
    const int blur = w.after(render, "blur.zdefocus", {{"size", 0.6F}, {"maximumBlur", w.pixels(16.0F)}, {"depthOfField", 0.05F}});
    w.key(blur, "focalPlane", 0.0, 1.12F * whole);
    w.key(blur, "focalPlane", 2.2, 0.60F * whole);
    return w.after(blur, "stylize.vignette", {{"amount", 0.45F}, {"start", 0.5F}, {"softness", 0.9F}});
}

// Two halves slide apart from the line between them: name above, role below.
int splitBar(GraphWriter& w) {
    const float left = -0.45F * w.width();
    const Box above{left + 330.0F, 322.0F, 660.0F, 84.0F};
    const Box below{left + 330.0F, 396.0F, 660.0F, 56.0F};
    const int upper = w.rectangle(above);
    openRight(w, upper, above, 0.0, 0.55);
    const int lower = w.rectangle(below); // from the other side
    w.key(lower, "width", 0.15, 0.0F);
    w.key(lower, "width", 0.7, below.width / w.width());
    w.key(lower, "centerX", 0.15, w.shareX(below.x + below.width / 2.0F));
    w.key(lower, "centerX", 0.7, w.shareX(below.x));
    int out = w.over(Picture, w.solid({0.92F, 0.92F, 0.9F}, 0.96F), upper);
    out = w.over(out, w.solid({0.02F, 0.024F, 0.032F}, 0.88F), lower);
    out = written(w, out, tr("First Last"), 54.0F, left + 26.0F, 322.0F, 0.35, {{"bold", 1.0F}});
    w.colour(out, "fill", {0.02F, 0.024F, 0.032F});
    return written(w, out, tr("Role or place"), 32.0F, left + 26.0F, 396.0F, 0.55, {{"tracking", 0.04F}});
}

// A second picture in a frame that stands beside who speaks, drifting a little.
int pictureInPicture(GraphWriter& w) {
    const float scale = 0.42F;
    const Box inside{0.23F * w.width(), -120.0F, scale * w.width(), scale * 1080.0F};
    const Box outside{inside.x, inside.y, inside.width + 14.0F, inside.height + 14.0F};
    const int shadow = w.rectangle({outside.x + 10.0F, outside.y + 16.0F, outside.width, outside.height}, {{"feather", w.pixels(40.0F)}});
    const int border = w.shapes({w.roundedBox(outside, 5.0F)});
    const int hole = w.shapes({w.roundedBox(inside, 2.0F)});
    for (const int mask : {shadow, border, hole}) {
        w.key(mask, "opacity", 0.0, 0.0F);
        w.key(mask, "opacity", 0.5, 1.0F);
    }
    int out = w.over(Picture, w.solid({0.0F, 0.0F, 0.0F}, 0.55F), shadow);
    out = w.over(out, w.solid({0.94F, 0.93F, 0.9F}), border);
    out = w.over(out, w.solid({0.05F, 0.05F, 0.06F}), hole); // seen as long as the frame is empty
    const float x = inside.x / 1080.0F;
    const float y = inside.y / 1080.0F;
    out = w.over(out, w.node("composite.media", {{"fit", 1.0F}}), hole, {{"translateX", x}, {"translateY", y}, {"scaleX", scale}, {"scaleY", scale}});
    for (const char* zoom : {"scaleX", "scaleY"}) {
        w.key(out, zoom, 0.0, scale, KeyframeInterpolation::Linear);
        w.key(out, zoom, 8.0, 1.08F * scale, KeyframeInterpolation::Linear);
    }
    return written(w, out, tr("Archive, 1998"), 32.0F, inside.x - inside.width / 2.0F, inside.y + inside.height / 2.0F + 48.0F, 0.5, {{"tracking", 0.03F}, {"shadowOpacity", 0.6F}});
}

// A number counts up while a bar fills between two years.
int counter(GraphWriter& w) {
    const float length = 0.72F * w.width();
    const Box track{0.0F, 260.0F, length, 10.0F};
    const Box dot{0.0F, 260.0F, 30.0F, 30.0F};
    constexpr double End = 3.0;
    int out = w.over(Picture, w.solid({0.0F, 0.0F, 0.0F}, 0.45F));
    out = w.over(out, w.solid({1.0F, 1.0F, 1.0F}, 0.28F), w.rectangle(track));
    const int filled = w.rectangle(track);
    openRight(w, filled, track, 0.3, End);
    out = w.over(out, w.solid(Accent), filled);
    const int head = w.ellipse(dot);
    w.key(head, "centerX", 0.3, w.shareX(-length / 2.0F));
    w.key(head, "centerX", End, w.shareX(length / 2.0F));
    out = w.over(out, w.solid({1.0F, 1.0F, 1.0F}), head);
    const auto label = [&](const QString& text, float size, float x, float y, GraphWriter::Values values) {
        const int node = w.words(text, size, x, y, values);
        w.wire(out, node);
        out = node;
        return node;
    };
    const int number = label(QStringLiteral("{number:,}"), 210.0F, 0.0F, -40.0F, {{"bold", 1.0F}});
    w.key(number, "number", 0.3, 0.0F);
    w.key(number, "number", End, 1250000.0F);
    label(tr("documents examined"), 48.0F, 0.0F, 110.0F, {{"tracking", 0.06F}});
    label(tr("1998"), 40.0F, -length / 2.0F, 320.0F, {});
    label(tr("2026"), 40.0F, length / 2.0F, 320.0F, {});
    return out;
}

// --- Thriller ---------------------------------------------------------------

int tealTungsten(GraphWriter& w) {
    const int film = w.after(Picture, "color.film", {{"contrast", 0.45F}, {"shadowsRed", -0.022F}, {"shadowsGreen", 0.004F}, {"shadowsBlue", 0.028F}, {"middleRed", -0.004F},
                                                     {"middleBlue", 0.004F}, {"highlightsRed", 0.022F}, {"highlightsGreen", 0.004F}, {"highlightsBlue", -0.028F}});
    const int dark = w.after(film, "color.correction", {{"exposure", -0.25F}, {"saturation", 0.92F}, {"softClip", 0.5F}});
    const int frame = w.after(dark, "stylize.vignette", {{"amount", 0.4F}, {"start", 0.6F}, {"softness", 0.8F}});
    return w.after(frame, "stylize.filmGrain", {{"amount", 0.09F}, {"size", grain(w, 1.6F)}});
}

int nightFlare(GraphWriter& w) {
    const int halation = w.after(Picture, "stylize.glow", {{"threshold", 0.65F}, {"radius", w.pixels(18.0F)}, {"intensity", 0.9F}});
    w.colour(halation, "tint", {1.0F, 0.22F, 0.06F}); // the red layer of the film, lit from behind
    const int flare = w.after(halation, "stylize.lensflare", {{"threshold", 0.8F}, {"hotspots", 6.0F}, {"intensity", 0.7F}, {"lens", 2.0F}, {"ghosts", 0.5F}, {"streak", 1.6F}, {"streakLength", 1.6F}, {"star", 0.2F}, {"halo", 0.1F}});
    return w.after(flare, "color.film", {{"contrast", 0.25F}, {"shadowsBlue", 0.014F}});
}

int handHeld(GraphWriter& w) {
    const int shake = w.after(Picture, "transform.transform", {{"translateX", 0.0035F}, {"translateY", 0.003F}, {"rotation", 0.18F}, {"scaleX", 1.025F}, {"scaleY", 1.025F}, {"edge", 2.0F}});
    // Breath, step and tremor, which never meet again: the value is how far it goes.
    w.drive(shake, "translateX", QStringLiteral("value*(sin(time*2.3)+0.6*sin(time*5.9+1.3)+0.3*sin(time*13.7+0.4))"));
    w.drive(shake, "translateY", QStringLiteral("value*(sin(time*1.9+0.7)+0.6*sin(time*6.7+2.1)+0.3*sin(time*15.1))"));
    w.drive(shake, "rotation", QStringLiteral("value*(sin(time*1.3+2)+0.4*sin(time*4.9))"));
    return w.after(shake, "stylize.aberration", {{"amount", 0.0025F}});
}

int surveillance(GraphWriter& w) {
    const int mono = w.after(Picture, "color.blackWhite", {{"amount", 0.92F}});
    w.colour(mono, "tint", {0.62F, 1.0F, 0.72F});
    const int film = w.after(mono, "color.film", {{"contrast", 0.5F}, {"fade", 0.15F}});
    int out = w.after(film, "stylize.filmGrain", {{"amount", 0.16F}, {"size", grain(w, 2.0F)}});
    out = w.after(out, "stylize.vignette", {{"amount", 0.5F}, {"start", 0.55F}, {"softness", 0.7F}});
    constexpr GraphWriter::Rgb Lines{0.55F, 1.0F, 0.68F};
    const float across = 0.44F * w.width();
    const auto stroke = [&](std::initializer_list<std::pair<float, float>> points) {
        BezierShape way;
        way.closed = false;
        for (const auto& [x, y] : points) {
            BezierPoint point;
            point.x = w.shareX(x);
            point.y = w.shareY(y);
            way.points.push_back(point);
        }
        return way;
    };
    std::vector<BezierShape> corners;
    for (const float side : {-1.0F, 1.0F}) {
        for (const float end : {-1.0F, 1.0F}) {
            corners.push_back(stroke({{side * across, end * 380.0F}, {side * across, end * 470.0F}, {side * (across - 90.0F), end * 470.0F}}));
        }
    }
    corners.push_back(stroke({{-34.0F, 0.0F}, {-10.0F, 0.0F}}));
    corners.push_back(stroke({{10.0F, 0.0F}, {34.0F, 0.0F}}));
    corners.push_back(stroke({{0.0F, -34.0F}, {0.0F, -10.0F}}));
    corners.push_back(stroke({{0.0F, 10.0F}, {0.0F, 34.0F}}));
    const int colour = w.solid(Lines, 0.85F);
    out = w.over(out, colour, w.shapes(std::move(corners), {{"strokeWidth", w.pixels(3.0F)}}));
    // A frame that finds its target.
    const Box box{0.0F, 0.0F, 250.0F, 250.0F};
    const int target = w.after(w.shapes({w.roundedBox(box, 0.0F), w.roundedBox({0.0F, 0.0F, 242.0F, 242.0F}, 0.0F, ShapeCombine::Subtract)}), "mask.transform");
    for (const auto& [at, x, y, scale] : {std::tuple(0.0, -380.0F, -120.0F, 1.7F), std::tuple(0.9, 210.0F, 90.0F, 1.2F), std::tuple(1.5, 170.0F, 40.0F, 0.9F)}) {
        w.key(target, "offsetX", at, w.pixels(x));
        w.key(target, "offsetY", at, w.pixels(y));
        w.key(target, "scaleX", at, scale);
        w.key(target, "scaleY", at, scale);
    }
    out = w.over(out, w.solid({1.0F, 0.25F, 0.15F}), target);
    const int sweep = w.rectangle({0.0F, 0.0F, w.width(), 90.0F}, {{"feather", w.pixels(60.0F)}, {"opacity", 0.12F}, {"centerY", 1.0F}});
    w.drive(sweep, "centerY", QStringLiteral("value*(time*0.22-floor(time*0.22))"));
    out = w.over(out, colour, sweep);
    const int lamp = w.ellipse({across - 128.0F, -425.0F, 24.0F, 24.0F});
    w.drive(lamp, "opacity", QStringLiteral("value*(floor(time*2)-2*floor(time))"));
    out = w.over(out, w.solid({1.0F, 0.08F, 0.05F}), lamp);
    const auto label = [&](const QString& text, float x, float y, float alignment) {
        const int node = w.words(text, 34.0F, x, y, {{"alignment", alignment}, {"tracking", 0.05F}});
        w.font(node, QStringLiteral("Consolas"));
        w.colour(node, "fill", Lines);
        w.wire(out, node);
        out = node;
    };
    label(tr("CAM 04  SECTOR 7"), -across + 28.0F, -425.0F, 0.0F);
    label(tr("REC"), across - 28.0F, -425.0F, 2.0F);
    label(QStringLiteral("{timecode}"), -across + 28.0F, 425.0F, 0.0F);
    label(tr("TRACKING"), across - 28.0F, 425.0F, 2.0F);
    return out;
}

// --- Blockbuster --------------------------------------------------------------

int scopeBreathing(GraphWriter& w) {
    // The picture grows a little when the focus moves, as through real scope lenses.
    const int breath = w.after(Picture, "transform.transform", {{"scaleX", 1.022F}, {"scaleY", 1.022F}, {"edge", 1.0F}});
    for (const char* scale : {"scaleX", "scaleY"}) {
        w.drive(breath, scale, QStringLiteral("value+0.009*sin(time*0.8)+0.004*sin(time*1.9+1)"));
    }
    const int lens = w.after(breath, "transform.lensdistort", {{"mode", 1.0F}, {"k1", 0.018F}, {"overscan", 0.0F}});
    const int fringe = w.after(lens, "stylize.aberration", {{"amount", 0.0012F}});
    const float picture = w.width() / 1080.0F;
    const bool wide = picture < 2.39F;
    const Box kept = wide ? Box{0.0F, 0.0F, w.width(), w.width() / 2.39F} : Box{0.0F, 0.0F, 1080.0F * 2.39F, 1080.0F};
    const int bars = w.rectangle(kept, {{"invert", 1.0F}});
    w.key(bars, wide ? "height" : "width", 0.0, 1.0F);
    w.key(bars, wide ? "height" : "width", 1.0, wide ? kept.height / 1080.0F : kept.width / w.width());
    return w.over(fringe, w.solid({0.0F, 0.0F, 0.0F}), bars);
}

// Lamps draw a line across the lens, and light comes in at the side of the film.
int flareAndLeak(GraphWriter& w) {
    int out = w.after(Picture, "stylize.lensflare", {{"threshold", 0.75F}, {"intensity", 0.8F}, {"lens", 2.0F}, {"streak", 1.4F}, {"streakLength", 1.8F}, {"ghosts", 0.9F}, {"dirt", 0.3F}});
    const struct {
        Box box;
        GraphWriter::Rgb colour;
        const char* way;
        const char* strength;
    } leaks[] = {{{-0.5F * w.width(), -120.0F, 0.1F * w.width(), 620.0F}, {1.0F, 0.28F, 0.05F}, "value+0.05*sin(time*0.7)", "value*(0.75+0.25*sin(time*1.7))"},
                 {{0.5F * w.width(), 220.0F, 0.06F * w.width(), 420.0F}, {0.8F, 0.1F, 0.16F}, "value+0.04*sin(time*0.9+2)", "value*(0.7+0.3*sin(time*1.1+1))"}};
    for (const auto& leak : leaks) {
        const int mask = w.ellipse(leak.box, {{"feather", std::min(w.pixels(760.0F), 500.0F)}, {"opacity", 0.6F}});
        w.drive(mask, "centerX", QString::fromLatin1(leak.way));
        w.drive(mask, "opacity", QString::fromLatin1(leak.strength));
        out = w.over(out, w.solid(leak.colour), mask, {{"mode", modeOf(MergeMode::Add)}});
    }
    return w.after(out, "color.film", {{"contrast", 0.1F}, {"fade", 0.2F}, {"shadowsRed", 0.006F}});
}

// The silver stays in the print: the picture under its own black and white.
int bleachBypass(GraphWriter& w) {
    const int silver = w.after(Picture, "color.blackWhite");
    const int both = w.over(Picture, silver, EffectStack::Unconnected, {{"mode", modeOf(MergeMode::Overlay)}, {"mix", 0.6F}});
    const int pale = w.after(both, "color.correction", {{"saturation", 0.62F}, {"contrast", 1.12F}, {"softClip", 0.5F}});
    const int cold = w.after(pale, "color.film", {{"shadowsBlue", 0.012F}, {"highlightsRed", 0.006F}});
    return w.after(cold, "stylize.filmGrain", {{"amount", 0.12F}, {"size", grain(w, 1.8F)}});
}

int proMist(GraphWriter& w) {
    const int halo = w.after(Picture, "stylize.glow", {{"threshold", 0.35F}, {"softness", 1.0F}, {"radius", w.pixels(120.0F)}, {"intensity", 0.32F}, {"falloff", 1.4F}});
    w.colour(halo, "tint", {1.0F, 0.94F, 0.86F});
    // Fine droplets on the glass: a soft copy over the sharp picture.
    const int soft = w.over(halo, w.after(halo, "blur.gaussian", {{"radius", w.pixels(9.0F)}}), EffectStack::Unconnected, {{"mix", 0.28F}});
    return w.after(soft, "color.film", {{"contrast", -0.15F}, {"fade", 0.35F}, {"highlightsRed", 0.006F}});
}

// Runs at the hit, jumps into it, and hangs there in slow motion.
int impact(GraphWriter& w) {
    const auto fps = static_cast<float>(w.framesPerSecond());
    const int time = w.after(Picture, "motion.retime", {{"timing", 1.0F}});
    for (const auto& [at, shown] : {std::pair(0.0, 0.0F), std::pair(0.6, 0.6F), std::pair(1.0, 2.2F), std::pair(3.0, 2.6F), std::pair(3.4, 3.0F)}) {
        w.key(time, "source", at, w.start() + shown * fps, KeyframeInterpolation::Linear);
    }
    const int punch = w.after(time, "transform.transform", {{"edge", 2.0F}});
    for (const char* scale : {"scaleX", "scaleY"}) {
        w.key(punch, scale, 0.9, 1.0F);
        w.key(punch, scale, 1.02, 1.16F);
        w.key(punch, scale, 1.6, 1.04F);
        w.key(punch, scale, 3.0, 1.07F);
        w.key(punch, scale, 3.5, 1.0F);
    }
    const int streaks = w.after(w.after(punch, "motion.flow", {{"resolution", 2.0F}}), "motion.vectorblur", {{"angle", 0.0F}});
    w.key(streaks, "angle", 0.55, 0.0F);
    w.key(streaks, "angle", 0.75, 300.0F);
    w.key(streaks, "angle", 1.1, 60.0F);
    const int fringe = w.after(streaks, "stylize.aberration", {{"amount", 0.0F}});
    w.key(fringe, "amount", 0.92, 0.0F);
    w.key(fringe, "amount", 1.0, 0.018F);
    w.key(fringe, "amount", 1.5, 0.0F);
    const int flash = w.after(fringe, "overlay.color", {{"opacity", 0.0F}, {"mode", 3.0F}});
    w.colour(flash, "color", {1.0F, 0.95F, 0.88F});
    w.key(flash, "opacity", 0.94, 0.0F);
    w.key(flash, "opacity", 1.0, 0.75F);
    w.key(flash, "opacity", 1.3, 0.0F);
    return flash;
}

// --- Credits --------------------------------------------------------------------

int rolling(GraphWriter& w) {
    const int credits = w.node("text.credits", {{"size", w.pixels(46.0F)}, {"fadeTop", w.pixels(110.0F)}, {"fadeBottom", w.pixels(110.0F)}, {"logoHeight", w.pixels(220.0F)},
                                                {"speed", w.pixels(120.0F)}, {"start", w.start()}});
    w.wire(w.over(Picture, w.solid({0.0F, 0.0F, 0.0F})), credits);
    w.wire(w.node("composite.media"), credits, EffectPorts::Second);
    return credits;
}

int crawl(GraphWriter& w) {
    const int credits = w.node("text.credits", {{"size", w.pixels(110.0F)}, {"bold", 1.0F}, {"lean", 56.0F}, {"fadeTop", w.pixels(330.0F)}, {"fadeBottom", 0.0F}, {"logoHeight", 0.0F},
                                                {"speed", w.pixels(190.0F)}, {"start", w.start()}, {"lineSpacing", 1.15F}});
    w.say(credits, tr("# PART ONE\n\nIt is a time of change.\nFrom a small room full\nof light and machines\na story sets out across\nthe dark, and nobody\nknows where it will land.\n\nThose who remember the\nbeginning have fallen\nsilent. Those who are\nleft have only this\none picture to tell it ..."));
    w.colour(credits, "fill", {1.0F, 0.78F, 0.12F});
    w.wire(w.over(Picture, w.solid({0.0F, 0.0F, 0.0F})), credits);
    return credits;
}

} // namespace

const std::vector<TemplateGraphs::Template>& TemplateGraphs::documentary() {
    static const std::vector<Template> list{
        {"documentary.clean", QT_TRANSLATE_NOOP("Templates", "Investigative Clean Look"), QT_TRANSLATE_NOOP("Templates", "Calm colors, clear contrast, a light vignette"), investigative, true},
        {"documentary.document", QT_TRANSLATE_NOOP("Templates", "Archival Map / Document Callout"),
         QT_TRANSLATE_NOOP("Templates", "The camera moves in over the page, the rest falls out of focus, a marker draws across the line"), document, true},
        {"documentary.split", QT_TRANSLATE_NOOP("Templates", "Lower Third, Split Bar"), QT_TRANSLATE_NOOP("Templates", "Name and role on two bars that open from either side"), splitBar},
        {"documentary.pip", QT_TRANSLATE_NOOP("Templates", "Picture-in-Picture Frame"),
         QT_TRANSLATE_NOOP("Templates", "A second picture in a paper frame with its caption: put it on the media node"), pictureInPicture},
        {"documentary.counter", QT_TRANSLATE_NOOP("Templates", "Data Counter & Timeline Bar"), QT_TRANSLATE_NOOP("Templates", "A number counts up while a bar fills between two years"), counter},
        {"documentary.map", QT_TRANSLATE_NOOP("Templates", "3D Map Zoom & Data Pins"),
         QT_TRANSLATE_NOOP("Templates", "From above down to three places whose columns grow; put your own map or satellite picture on the media node. Sound: Airy Transition Sweep"), mapZoom},
        {"documentary.wall", QT_TRANSLATE_NOOP("Templates", "Investigation Wall"),
         QT_TRANSLATE_NOOP("Templates", "The camera flies past files, photographs and threads; two media nodes take your pictures, the clip hangs there too"), evidenceWall, true},
        {"documentary.chapter", QT_TRANSLATE_NOOP("Templates", "Chapter Card"), QT_TRANSLATE_NOOP("Templates", "The picture falls out of focus behind number, line and name of the chapter"), chapterCard, false, true}};
    return list;
}

const std::vector<TemplateGraphs::Template>& TemplateGraphs::thriller() {
    static const std::vector<Template> list{
        {"thriller.teal", QT_TRANSLATE_NOOP("Templates", "Cold Teal & Tungsten Grade"), QT_TRANSLATE_NOOP("Templates", "Cold shadows, warm lamps, curves in ACEScct, film grain"), tealTungsten, true},
        {"thriller.flare", QT_TRANSLATE_NOOP("Templates", "Anamorphic Night Flare & Halation"), QT_TRANSLATE_NOOP("Templates", "Lights draw blue lines and bleed red"), nightFlare, true},
        {"thriller.handheld", QT_TRANSLATE_NOOP("Templates", "Hand-Held Micro-Shake"), QT_TRANSLATE_NOOP("Templates", "A nervous camera; colors part at the edges"), handHeld, true},
        {"thriller.surveillance", QT_TRANSLATE_NOOP("Templates", "Tactical Surveillance / HUD"), QT_TRANSLATE_NOOP("Templates", "A night camera with target frame and running timecode"), surveillance}};
    return list;
}

const std::vector<TemplateGraphs::Template>& TemplateGraphs::blockbuster() {
    static const std::vector<Template> list{
        {"blockbuster.scope", QT_TRANSLATE_NOOP("Templates", "Anamorphic 2.39:1 & Lens Breathing"), QT_TRANSLATE_NOOP("Templates", "Bars close in; the lens breathes behind them"), scopeBreathing, true},
        {"blockbuster.leak", QT_TRANSLATE_NOOP("Templates", "Anamorphic Lens Flare / Light Leak"), QT_TRANSLATE_NOOP("Templates", "Lamps draw a blue line; warm light wanders in at the sides"), flareAndLeak, true},
        {"blockbuster.bleach", QT_TRANSLATE_NOOP("Templates", "Bleach Bypass Action"), QT_TRANSLATE_NOOP("Templates", "Hard and pale, as a print that kept its silver"), bleachBypass, true},
        {"blockbuster.mist", QT_TRANSLATE_NOOP("Templates", "Dreamy Highlight Glow (Pro-Mist)"), QT_TRANSLATE_NOOP("Templates", "Lights bloom softly, blacks are lifted"), proMist, true},
        {"blockbuster.impact", QT_TRANSLATE_NOOP("Templates", "Speed Ramp & Impact"), QT_TRANSLATE_NOOP("Templates", "Rushes into the hit, then slow motion made by optical flow: move the keys of Retime onto it"), impact, true}};
    return list;
}

const std::vector<TemplateGraphs::Template>& TemplateGraphs::credits() {
    static const std::vector<Template> list{
        {"credits.roll", QT_TRANSLATE_NOOP("Templates", "Scrolling Credits"), QT_TRANSLATE_NOOP("Templates", "Role and name in two columns, a logo from the media node, steady to the pixel"), rolling},
        {"credits.crawl", QT_TRANSLATE_NOOP("Templates", "3D Crawl"), QT_TRANSLATE_NOOP("Templates", "The text leans back and runs away into the distance"), crawl}};
    return list;
}
