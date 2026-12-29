// Music videos: everything moves on the beat, by expressions with 2 beats a second (120 BPM).

#include "TemplateParts.h"

#include "backend/Effects/Stack/EffectChain.h"

namespace {

using namespace TemplateParts;
using Rgb = GraphWriter::Rgb;

float modeOf(MergeMode mode) { return static_cast<float>(static_cast<int>(mode)); }

// 1 on every beat, gone before the next one; for other tempos change the 2.
const QString Beat = QStringLiteral("exp(0-7*(time*2-floor(time*2)))");
const QString Bar = QStringLiteral("exp(0-5*(time*0.5-floor(time*0.5)))"); // every fourth

// The camera jumps on the beat and swings out. Bilinear: a sharper filter puts a black
// ring round a lamp in chrome.
int beatShake(GraphWriter& w, int picture, float reach) {
    const int shake = w.after(picture, "transform.transform", {{"translateX", reach}, {"translateY", 0.8F * reach}, {"rotation", 60.0F * reach}, {"scaleX", 1.02F + 1.5F * reach}, {"scaleY", 1.02F + 1.5F * reach}, {"edge", 2.0F}, {"filter", 0.0F}});
    w.drive(shake, "translateX", QStringLiteral("value*%1*sin(time*53)").arg(Beat));
    w.drive(shake, "translateY", QStringLiteral("value*%1*sin(time*47+1)").arg(Beat));
    w.drive(shake, "rotation", QStringLiteral("value*%1*sin(time*31+2)").arg(Bar));
    for (const char* scale : {"scaleX", "scaleY"}) {
        w.drive(shake, scale, QStringLiteral("value+0.035*%1").arg(Beat));
    }
    return shake;
}

// Letters of liquid chrome; the lamps they mirror run round them.
int chrome(GraphWriter& w) {
    int around = w.over(w.solid({0.05F, 0.04F, 0.07F}), w.solid({0.36F, 0.36F, 0.42F}), w.rectangle({0.0F, -80.0F, 1.1F * w.width(), 200.0F}, {{"feather", std::min(w.pixels(260.0F), 500.0F)}}));
    const struct {
        float x, y, width, height;
        Rgb colour;
        const char* way;
    } lamps[] = {{0.0F, -330.0F, 0.9F, 70.0F, {0.94F, 0.94F, 1.0F}, ""},
                 {0.0F, 0.0F, 0.05F, 900.0F, {0.94F, 0.12F, 0.53F}, "value+0.42*sin(time*0.9)"},
                 {0.0F, 60.0F, 0.05F, 900.0F, {0.06F, 0.47F, 1.0F}, "value+0.42*sin(time*0.7+2.4)"},
                 {0.0F, 120.0F, 0.8F, 24.0F, {0.88F, 0.65F, 0.35F}, ""}};
    for (const auto& lamp : lamps) {
        const int mask = w.rectangle({lamp.x, lamp.y, lamp.width * w.width(), lamp.height}, {{"feather", w.pixels(40.0F)}});
        if (*lamp.way) {
            w.drive(mask, "centerX", QString::fromLatin1(lamp.way));
        }
        around = w.over(around, w.solid(lamp.colour), mask);
    }
    // The liquid: waves bend what is mirrored.
    const int wave = w.over(w.solid({0.2F, 0.2F, 0.2F}), w.solid({0.8F, 0.8F, 0.8F}), w.ellipse({0.0F, 0.0F, 0.5F * w.width(), 700.0F}, {{"feather", std::min(w.pixels(400.0F), 500.0F)}}));
    const int bent = w.after(around, "transform.displace", {{"scaleX", w.pixels(160.0F)}, {"scaleY", w.pixels(90.0F)}, {"limit", w.pixels(400.0F)}, {"edge", 2.0F}, {"smooth", w.pixels(20.0F)}});
    w.wire(wave, bent, EffectPorts::Second);
    w.drive(bent, "scaleX", QStringLiteral("value*sin(time*1.6)"));
    // Without shadows: their noise is a pattern on a mirror.
    const int mirrored = w.after(bent, "scene3d.light", {{"type", 3.0F}, {"intensity", 3.6F}, {"environmentShadows", 0.0F}});

    const int text = w.node("scene3d.text", {{"size", 1.25F}, {"depth", 0.34F}, {"bevelWidth", 0.075F}, {"bevelSubdivisions", 8.0F}, {"bold", 1.0F}, {"italic", 1.0F}, {"metallic", 1.0F}, {"roughness", 0.05F}});
    w.say(text, tr("NO SLEEP"));
    w.colour(text, "color", {0.95F, 0.95F, 1.0F});
    w.set(text, "rotateY", 14.0F);
    w.drive(text, "rotateY", QStringLiteral("value*sin(time*0.8)"));
    w.set(text, "uniformScale", 1.0F);
    w.drive(text, "uniformScale", QStringLiteral("value*(1+0.09*%1)").arg(Beat));
    const int lamp = w.node("scene3d.light", {{"type", 1.0F}, {"intensity", 14.0F}, {"translateX", 2.7F}, {"translateY", 0.75F}, {"translateZ", -0.9F}, {"shadows", 0.0F}});
    w.colour(lamp, "color", {1.0F, 0.35F, 0.75F});
    w.drive(lamp, "translateX", QStringLiteral("value*sin(time*0.6)"));
    w.drive(lamp, "intensity", QStringLiteral("value*(0.35+1.3*%1)").arg(Beat));
    const int camera = w.node("scene3d.camera", {{"translateZ", 6.6F}, {"focalLength", 32.0F}});
    const int dim = w.after(Picture, "color.correction", {{"exposure", -1.4F}, {"saturation", 0.7F}});
    const int render = shoot(w, text, camera, {mirrored, lamp}, dim, {{"ambient", 0.0F}});
    const int lens = w.after(render, "stylize.lensflare", {{"source", 2.0F}, {"intensity", 0.6F}, {"lens", 1.0F}, {"streak", 1.4F}, {"streakLook", 2.0F}, {"star", 0.7F}, {"ghosts", 0.7F}});
    w.colour(lens, "streakTint", {1.0F, 0.2F, 0.75F});
    w.wire(both(w, camera, lamp), lens, EffectPorts::CameraDock);
    return beatShake(w, lens, 0.012F);
}

// The colours part and come back, echoes of the frames before follow the movement, a
// flash of halation, a punch of the zoom with its blur.
int prism(GraphWriter& w) {
    // The echo: what was seen some frames ago, between frames by optical flow.
    int out = Picture;
    const auto echo = [&](float frames, const Rgb& colour, float strength) {
        const int before = w.after(Picture, "motion.retime", {{"timing", 1.0F}, {"source", w.start()}});
        w.key(before, "source", 0.0, w.start(), KeyframeInterpolation::Linear);
        w.key(before, "source", 600.0, w.start() + static_cast<float>(600.0 * w.framesPerSecond()) - frames, KeyframeInterpolation::Linear);
        const int tinted = w.after(before, "color.blackWhite", {{"amount", 1.0F}});
        w.colour(tinted, "tint", colour);
        const int layer = w.over(out, tinted, EffectStack::Unconnected, {{"mode", modeOf(MergeMode::Screen)}, {"mix", strength}});
        w.drive(layer, "mix", QStringLiteral("value*(0.25+0.75*%1)").arg(Bar));
        out = layer;
    };
    echo(4.0F, {1.0F, 0.1F, 0.35F}, 0.5F);
    echo(8.0F, {0.1F, 0.35F, 1.0F}, 0.4F);
    // The punch: the camera runs in on the bar, its own movement blurs it.
    const int punch = w.after(out, "transform.transform", {{"scaleX", 1.0F}, {"scaleY", 1.0F}, {"edge", 2.0F}});
    for (const char* scale : {"scaleX", "scaleY"}) {
        w.drive(punch, scale, QStringLiteral("value+0.22*%1").arg(Bar));
    }
    const int prismatic = w.after(punch, "stylize.aberration", {{"amount", 0.022F}});
    w.drive(prismatic, "amount", QStringLiteral("value*%1").arg(Beat));
    const int ripple = w.after(prismatic, "transform.displace", {{"scaleX", w.pixels(70.0F)}, {"scaleY", w.pixels(26.0F)}, {"limit", w.pixels(300.0F)}, {"edge", 2.0F}, {"smooth", w.pixels(6.0F)}});
    w.wire(out, ripple, EffectPorts::Second);
    w.drive(ripple, "scaleX", QStringLiteral("value*%1").arg(Bar));
    w.drive(ripple, "scaleY", QStringLiteral("value*%1").arg(Bar));
    const int halation = w.after(ripple, "stylize.glow", {{"threshold", 0.45F}, {"radius", w.pixels(60.0F)}, {"intensity", 1.6F}});
    w.colour(halation, "tint", {1.0F, 0.32F, 0.14F});
    w.drive(halation, "intensity", QStringLiteral("value*(0.15+%1)").arg(Bar));
    const int flash = w.after(halation, "overlay.color", {{"opacity", 0.35F}, {"mode", 3.0F}});
    w.colour(flash, "color", {1.0F, 0.88F, 0.78F});
    w.drive(flash, "opacity", QStringLiteral("value*%1*%1").arg(Bar));
    return flash;
}

// Tape on a tube: the glass bulges, lines, colours that run, tracking that slips.
int tape(GraphWriter& w) {
    const int soft = w.after(Picture, "blur.gaussian", {{"radius", w.pixels(2.2F)}});
    // Colour has far less detail on tape than brightness, and comes late.
    const int run = w.after(w.after(Picture, "blur.gaussian", {{"radius", w.pixels(14.0F)}}), "transform.transform", {{"translateX", 0.007F}, {"edge", 1.0F}});
    int out = w.over(soft, run, EffectStack::Unconnected, {{"mix", 0.42F}});
    const int slip = w.rectangle({0.0F, 0.0F, 1.2F * w.width(), 56.0F}, {{"feather", w.pixels(10.0F)}, {"centerY", 1.15F}});
    w.drive(slip, "centerY", QStringLiteral("value-1.3*(time*0.31-floor(time*0.31))"));
    const int torn = w.after(out, "transform.transform", {{"translateX", 0.05F}, {"edge", 3.0F}});
    w.drive(torn, "translateX", QStringLiteral("value*(sin(time*61)+0.5*sin(time*97))"));
    out = w.over(out, w.after(torn, "color.correction", {{"exposure", 0.7F}, {"saturation", 0.2F}}), slip);
    const int weave = w.after(out, "transform.transform", {{"translateX", 0.0012F}, {"translateY", 0.0016F}, {"scaleX", 1.012F}, {"scaleY", 1.012F}, {"edge", 1.0F}});
    w.drive(weave, "translateX", QStringLiteral("value*(sin(time*7.1)+sin(time*17.3+1))"));
    w.drive(weave, "translateY", QStringLiteral("value*(sin(time*5.3+2)+sin(time*23.1))"));
    const int fringe = w.after(weave, "stylize.aberration", {{"amount", 0.0045F}});
    const int noise = w.after(fringe, "stylize.filmGrain", {{"amount", 0.2F}, {"size", grain(w, 2.4F)}});
    const int faded = w.after(noise, "color.film", {{"contrast", 0.2F}, {"fade", 0.35F}, {"shadowsBlue", 0.03F}, {"highlightsRed", 0.02F}});
    std::vector<BezierShape> rows;
    for (int row = 0; row < 120; ++row) {
        rows.push_back(w.roundedBox({0.0F, -535.5F + 9.0F * static_cast<float>(row), 1.3F * w.width(), 3.4F}, 0.0F));
    }
    const int lined = w.over(faded, w.solid({0.0F, 0.0F, 0.0F}, 0.34F), w.shapes(std::move(rows), {{"feather", w.pixels(1.2F)}}));
    const int bloom = w.after(lined, "stylize.glow", {{"threshold", 0.5F}, {"radius", w.pixels(26.0F)}, {"intensity", 0.55F}});
    const int tube = w.after(bloom, "transform.lensdistort", {{"mode", 1.0F}, {"k1", -0.16F}, {"overscan", 0.0F}});
    const int glass = w.shapes({w.roundedBox({0.0F, 0.0F, 0.975F * w.width(), 1050.0F}, 90.0F)}, {{"feather", w.pixels(10.0F)}});
    out = w.over(w.solid({0.004F, 0.004F, 0.006F}), tube, glass);
    out = w.after(out, "stylize.vignette", {{"amount", 0.45F}, {"start", 0.55F}, {"softness", 0.8F}});
    const int play = w.words(QStringLiteral("PLAY  {timecode}"), 44.0F, -0.42F * w.width(), -430.0F, {{"alignment", 0.0F}, {"tracking", 0.04F}, {"shadowOpacity", 0.6F}, {"shadowX", 3.0F}, {"shadowY", 3.0F}});
    w.font(play, QStringLiteral("Consolas"));
    w.wire(out, play);
    return play;
}

// Reversal film out of a small camera: gate, weave, breathing light, dust, a burnt edge.
int super8(GraphWriter& w) {
    const int weave = w.after(Picture, "transform.transform", {{"translateX", 0.0032F}, {"translateY", 0.0044F}, {"rotation", 0.12F}, {"scaleX", 1.03F}, {"scaleY", 1.03F}, {"edge", 1.0F}});
    w.drive(weave, "translateX", QStringLiteral("value*(sin(time*9.7)+0.7*sin(time*29.3+1))"));
    w.drive(weave, "translateY", QStringLiteral("value*(sin(time*7.9+2)+0.7*sin(time*37.7))"));
    w.drive(weave, "rotation", QStringLiteral("value*sin(time*6.1)"));
    const int soft = w.after(weave, "blur.gaussian", {{"radius", w.pixels(1.8F)}});
    const int film = w.after(soft, "color.film", {{"contrast", 0.5F}, {"fade", 0.22F}, {"shadowsRed", 0.022F}, {"shadowsBlue", -0.012F}, {"highlightsRed", 0.035F}, {"highlightsGreen", 0.012F}, {"highlightsBlue", -0.05F}});
    const int light = w.after(film, "color.correction", {{"exposure", 0.0F}, {"saturation", 1.2F}});
    w.drive(light, "exposure", QStringLiteral("value+0.09*sin(time*43)+0.07*sin(time*71+1)+0.05*sin(time*3.1)"));
    const int halation = w.after(light, "stylize.glow", {{"threshold", 0.6F}, {"radius", w.pixels(24.0F)}, {"intensity", 0.8F}});
    w.colour(halation, "tint", {1.0F, 0.26F, 0.08F});
    int out = w.after(halation, "stylize.filmGrain", {{"amount", 0.24F}, {"size", grain(w, 3.0F)}});
    // The edge of the reel lets light in.
    const int leak = w.ellipse({-0.52F * w.width(), 80.0F, 0.12F * w.width(), 900.0F}, {{"feather", std::min(w.pixels(420.0F), 500.0F)}, {"opacity", 0.7F}});
    w.drive(leak, "opacity", QStringLiteral("value*(0.4+0.3*sin(time*2.3)+0.3*sin(time*7.7+1))"));
    out = w.over(out, w.solid({1.0F, 0.34F, 0.06F}), leak, {{"mode", modeOf(MergeMode::Add)}});
    // Dust and a hair: another place every eighteenth of a second.
    const int specks = w.after(w.shapes({w.round({-300.0F, -160.0F, 11.0F, 9.0F}), w.round({410.0F, 210.0F, 8.0F, 14.0F}), w.round({90.0F, -330.0F, 6.0F, 6.0F}), w.roundedBox({-90.0F, 260.0F, 3.0F, 120.0F}, 1.5F)}), "mask.transform",
                               {{"offsetX", w.pixels(420.0F)}, {"offsetY", w.pixels(260.0F)}});
    w.drive(specks, "offsetX", QStringLiteral("value*sin(floor(time*18)*12.9)"));
    w.drive(specks, "offsetY", QStringLiteral("value*sin(floor(time*18)*7.7+2)"));
    out = w.over(out, w.solid({0.02F, 0.012F, 0.008F}, 0.85F), specks);
    const float picture = w.width() / 1080.0F;
    const Box gate = picture > 1.36F ? Box{0.0F, 0.0F, 1080.0F * 1.36F, 1056.0F} : Box{0.0F, 0.0F, 0.98F * w.width(), 0.98F * w.width() / 1.36F};
    out = w.over(w.solid({0.006F, 0.004F, 0.003F}), out, w.shapes({w.roundedBox(gate, 46.0F)}, {{"feather", w.pixels(9.0F)}}));
    return w.after(out, "stylize.vignette", {{"amount", 0.4F}, {"start", 0.5F}, {"softness", 0.9F}});
}

} // namespace

const std::vector<TemplateGraphs::Template>& TemplateGraphs::music() {
    static const std::vector<Template> list{
        {"music.chrome", QT_TRANSLATE_NOOP("Templates", "Liquid Chrome Type"),
         QT_TRANSLATE_NOOP("Templates", "3D letters mirror lamps that run round them; flare, size and camera jump on the beat (120 BPM in the expressions)"), chrome, false, true},
        {"music.prism", QT_TRANSLATE_NOOP("Templates", "RGB Prism Echo & Halation Flash"), QT_TRANSLATE_NOOP("Templates", "Colored echoes by optical flow, parting colors and a zoom punch on the bar"), prism, true, true},
        {"music.tape", QT_TRANSLATE_NOOP("Templates", "VHS on a CRT"), QT_TRANSLATE_NOOP("Templates", "Curved glass, lines, colors that run, tracking that slips, tape noise"), tape, true, true},
        {"music.super8", QT_TRANSLATE_NOOP("Templates", "Super 8 Reversal Film"), QT_TRANSLATE_NOOP("Templates", "Gate weave, breathing light, halation, dust, grain and light from the edge of the reel"), super8, true, true}};
    return list;
}
