// Jobs 10 to 14: pictures out of pictures. What each should come to is computed as well,
// in linear light like the composite.

#include "Footage.h"

#include "backend/Effects/Roto/RotoDocument.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace production {

namespace {

using namespace TemplateParts;
using CameraGeometry::V3;

constexpr double Pi = 3.14159265358979323846;

// The Media node of a graph shows `file`.
constexpr const char* MediaNode = "composite.media";
EffectStack showing(EffectStack stack, const QString& file) {
    stack.setMedia(stack.indexOfNode(nodeOf(stack, MediaNode)), file);
    return stack;
}

double worstOf(const QImage& a, const QImage& b, const QRect& area) { // of 8 x 8 tiles
    double worst = 0.0;
    for (int y = area.top(); y + 8 <= area.bottom(); y += 8) {
        for (int x = area.left(); x + 8 <= area.right(); x += 8) {
            worst = std::max(worst, apart(a, b, QRect(x, y, 8, 8)));
        }
    }
    return worst;
}

} // namespace

// Fine hair before an uneven green screen, onto another background.
void greenscreen() {
    Film film("10 greenscreen and hair");
    constexpr int Length = 24;
    const QSize size = film.size();
    const auto behind = [&](double x, double y) { return textured({0.01 * x, 0.01 * y, 0.0}, {0.25 + 0.0008 * x, 0.3, 0.75}, 2.0, 40); };
    const auto screen = [&](double x, double y) { return V3{0.03, 0.34, 0.06} * (0.85 + 0.0003 * x + 0.05 * std::sin(0.01 * y)); };
    constexpr double Radius = 105.0;
    // What stands before the screen at a place; nothing there: `other`.
    const auto shot = [&](int frame, const auto& other) {
        const double cx = 470.0 + 26.0 * std::sin(0.2 * frame);
        return sampledLight(size, 4, [&, cx](double x, double y) {
            const double dx = x - cx;
            const double dy = y - 260.0;
            const double r = std::hypot(dx, dy);
            if (r < Radius) {
                return textured({0.02 * dx, 0.02 * dy, 0.0}, {0.62, 0.4, 0.3}, 1.5, 7);
            }
            if (y > 330.0 && std::abs(dx) < 90.0 + 0.6 * (y - 330.0)) {
                return textured({0.02 * dx, 0.02 * dy, 5.0}, {0.32, 0.12, 0.14}, 1.0, 9);
            }
            // Hairs: they stand off the head and bend, thinner than a pixel at their ends.
            constexpr double Step = 2.0 * Pi / 110.0;
            const double out = (r - Radius) / 95.0;
            const double turn = std::atan2(dy, dx) - 0.35 * out * out;
            const double nearest = std::round(turn / Step) * Step;
            if (out < 1.0 && dy < 60.0 && std::abs(turn - nearest) * r < 1.1 * (1.0 - 0.7 * out)) {
                return V3{0.13, 0.075, 0.04};
            }
            return other(x, y);
        });
    };
    const QString footage = film.shoot("screen.mov", Length, [&](int frame) { return shot(frame, screen); });
    const QString plate = film.still("behind.png", sampledLight(size, 2, behind));

    GraphWriter w = film.writer();
    const int clean = w.after(Picture, "key.plate");
    const int keyed = w.after(Picture, "key.ibk");
    w.wire(clean, keyed, EffectPorts::Second);
    const int unmixed = w.after(keyed, "key.unmix");
    w.wire(clean, unmixed, EffectPorts::Second);
    const int edge = w.after(w.after(unmixed, "key.despill"), "key.edge", {{"radius", w.pixels(6.0F)}, {"amount", 0.15F}});
    film.add(footage, 0, Length, showing(w.take(w.over(w.node(MediaNode), edge)), plate));
    film.finish({}, true);

    const QRect hair(270, 60, 400, 110);
    const QRect face(430, 200, 90, 110);
    const QRect empty(20, 40, 200, 300);
    double worst[3] = {};
    double green = 0.0;
    for (const int frame : {0, 8, 16, Length - 1}) {
        const QImage made = film.frame(frame);
        const QImage truth = shot(frame, behind);
        const QRect areas[3] = {hair, face, empty};
        for (int i = 0; i < 3; ++i) {
            worst[i] = std::max(worst[i], apart(made, truth, areas[i]));
        }
        const Rgb is = mean(made, hair);
        const Rgb should = mean(truth, hair);
        green = std::max(green, (is[1] - 0.5 * (is[0] + is[2])) - (should[1] - 0.5 * (should[0] + should[2])));
    }
    const double raw = apart(shot(0, screen), shot(0, behind), hair);
    std::printf("   hair off by %.2f of 255 (unkeyed %.1f), face %.2f, background %.2f, green left %.2f\n", worst[0], raw, worst[1], worst[2], green);
    check(worst[0] < 5.0 && worst[1] < 2.0 && worst[2] < 1.5, "10: the composite is what the camera would have seen before that background");
    check(green < 1.5, "10: no green is left in the hair");
}

// A wall that moves through the picture: a spot on it covered by a clone, a wire before it
// painted out frame by frame with the frame before.
void beautyRetouch() {
    Film film("11 retouch on a moving shot");
    constexpr int Length = 30;
    const QSize size = film.size();
    const double aspect = static_cast<double>(size.width()) / size.height();
    const auto motionAt = [](int frame) {
        MotionParameters p;
        p.tx = 0.22 * std::sin(0.09 * frame);
        p.ty = 0.004 * frame;
        p.rotation = 0.35 * frame;
        p.scaleX = p.scaleY = 1.0 + 0.006 * frame;
        p.perspectiveX = 0.003 * frame;
        return p.matrix();
    };
    const auto wall = [](double u, double v) { return textured({u, v, 0.0}, {0.75, 0.56, 0.47}, 0.09, 60); };
    constexpr double SpotU = -0.10;
    constexpr double SpotV = 0.06;
    constexpr double FromU = 0.14; // of the clone, in heights
    const auto wireAt = [](int frame) { return 20.0 + 30.0 * frame; }; // x in the picture
    // `retouched`: as it should come out.
    const auto shot = [&](int frame, bool retouched) {
        const MotionMatrix back = *motionAt(frame).inverse();
        return sampledLight(size, 3, [&, back](double x, double y) {
            if (!retouched && std::abs(x + 0.12 * y - wireAt(frame)) < 1.5) {
                return V3{0.01, 0.01, 0.012};
            }
            const auto [u, v] = pixelToMotion(x, y, size.width(), size.height());
            const auto at = *back.map(u, v);
            const double r = std::hypot(at.first - SpotU, at.second - SpotV);
            if (r < 0.02) {
                return retouched ? wall(at.first + FromU, at.second) : V3{0.25, 0.05, 0.05};
            }
            return wall(at.first, at.second);
        });
    };
    const QString footage = film.shoot("wall.mov", Length, [&](int frame) { return shot(frame, false); });

    GraphWriter w = film.writer();
    const int tracker = planarTracker(w, {0.25F, 0.2F, 0.75F, 0.2F, 0.75F, 0.8F, 0.25F, 0.8F});
    const int paint = w.after(Picture, "composite.rotopaint");
    w.wire(tracker, paint, EffectPorts::Motion);
    EffectStack stack = w.take(paint);
    trackPlane(film, &stack, footage, Length);

    RotoDocument document;
    // From places of a frame to where the surface was at the first one, as the viewer does it.
    const auto held = [&](int frame, double x, double y) {
        const auto [u, v] = pixelToMotion(x, y, size.width(), size.height());
        const auto at = *motionAt(frame).inverse()->map(u, v);
        return RotoStroke::Point{static_cast<float>(0.5 + at.first / aspect), static_cast<float>(0.5 + at.second), 1.0F};
    };
    // The wire first: the clone takes from the painting.
    for (int frame = 1; frame < Length; ++frame) {
        RotoStroke reveal;
        reveal.tool = RotoStroke::Tool::Reveal;
        reveal.source = RotoStroke::Source::Input;
        reveal.frameOffset = -1;
        reveal.follow = true;
        reveal.range = RotoStroke::Range::Single;
        reveal.first = reveal.last = frame;
        reveal.size = 0.018F;
        reveal.hardness = 0.9F;
        reveal.points = {held(frame, wireAt(frame), 0.0), held(frame, wireAt(frame) - 0.12 * 540.0, 540.0)};
        document.strokes.push_back(reveal);
    }
    RotoStroke clone;
    clone.tool = RotoStroke::Tool::Clone;
    clone.follow = true;
    clone.size = 0.05F;
    clone.hardness = 0.95F;
    clone.points = {{static_cast<float>(0.5 + SpotU / aspect), static_cast<float>(0.5 + SpotV), 1.0F}};
    clone.offsetX = static_cast<float>(FromU / aspect);
    document.strokes.push_back(clone);
    stack.setRoto(stack.indexOfNode(nodeOf(stack, "composite.rotopaint")), std::make_shared<const RotoDocument>(std::move(document)));
    film.add(footage, 0, Length, stack);
    film.finish({}, true);

    double wire = 0.0;
    double spot = 0.0;
    double raw = 0.0;
    double rest = 0.0;
    for (int frame = 1; frame < Length; frame += 4) {
        const QImage made = film.frame(frame);
        const QImage truth = shot(frame, true);
        const QImage before = shot(frame, false);
        for (int y = 20; y < 520; y += 20) {
            const QRect at(static_cast<int>(wireAt(frame) - 0.12 * y) - 3, y - 3, 7, 7);
            wire = std::max(wire, apart(made, truth, at));
            raw = std::max(raw, apart(before, truth, at));
        }
        const auto on = *motionAt(frame).map(SpotU, SpotV);
        const auto [x, y] = motionToPixel(on.first, on.second, size.width(), size.height());
        spot = std::max(spot, apart(made, truth, QRect(static_cast<int>(x) - 7, static_cast<int>(y) - 7, 15, 15)));
        rest = std::max(rest, apart(made, before, QRect(905, 0, 50, 540)));
    }
    std::printf("   the wire leaves %.2f of 255 (was %.1f), the spot %.2f, the rest %.2f\n", wire, raw, spot, rest);
    check(wire < 9.0 && raw > 40.0, "11: the frame before stands where the wire was, moved with the wall");
    check(spot < 5.0, "11: the clone stays on the spot");
    check(rest < 1.0, "11: where nothing was painted, nothing changes");
}

// A picture onto the glass of a device swung past the camera, under what the glass mirrors.
void screenReplacement() {
    Film film("12 screen replacement");
    constexpr int Length = 30;
    const QSize size = film.size();
    const double aspect = static_cast<double>(size.width()) / size.height();
    constexpr Corners Device{0.30F, 0.22F, 0.66F, 0.26F, 0.65F, 0.76F, 0.29F, 0.70F};
    constexpr Corners Glass{0.335F, 0.285F, 0.628F, 0.317F, 0.619F, 0.697F, 0.327F, 0.646F};
    const auto motionAt = [](double frame) {
        MotionParameters p;
        p.tx = 0.3 * std::sin(0.16 * frame);
        p.ty = 0.05 * std::sin(0.23 * frame);
        p.rotation = 5.0 * std::sin(0.13 * frame);
        p.scaleX = p.scaleY = 1.0 + 0.1 * std::sin(0.1 * frame);
        p.perspectiveX = 0.1 * std::sin(0.11 * frame);
        return p.matrix();
    };
    const MotionMatrix toGlass = *CornerGeometry::homography(Glass, CornerGeometry::WholePicture, aspect);
    const MotionMatrix toDevice = *CornerGeometry::homography(Device, CornerGeometry::WholePicture, aspect);
    const auto inside = [aspect](const MotionMatrix& square, double u, double v) {
        const auto at = square.map(u, v);
        return at && std::abs(at->first) < 0.5 * aspect && std::abs(at->second) < 0.5 ? at : std::nullopt;
    };
    const auto content = [](double u, double v) { // bars and a disc: edges in both directions
        const bool disc = std::hypot(u, v) < 0.25;
        return disc ? V3{0.9, 0.5, 0.05} : std::fmod(u + 5.0, 0.2) < 0.1 ? V3{0.05, 0.3, 0.7} : V3{0.02, 0.1, 0.25};
    };
    const auto mirrored = [](double u, double v) { return V3{0.2, 0.22, 0.25} * std::exp(-14.0 * ((u + 0.2) * (u + 0.2) + v * v)); };
    // The mean of the open shutter, half a frame long.
    constexpr int Moments = 8;
    const auto shot = [&](int frame, bool on) {
        std::array<MotionMatrix, Moments> back;
        for (int i = 0; i < Moments; ++i) {
            back[static_cast<std::size_t>(i)] = *motionAt(frame + ((i + 0.5) / Moments - 0.5) * 0.5).inverse();
        }
        return sampledLight(size, 2, [&, back](double x, double y) {
            const auto [u, v] = pixelToMotion(x, y, size.width(), size.height());
            V3 sum;
            for (const MotionMatrix& m : back) {
                const auto at = *m.map(u, v);
                V3 colour = textured({u, v, 0.0}, {0.3, 0.34, 0.3}, 0.3, 80);
                if (const auto glass = inside(toGlass, at.first, at.second)) {
                    const V3 light = mirrored(u, v);
                    const V3 shown = on ? content(glass->first, glass->second) : V3{};
                    colour = {shown.x + light.x - shown.x * light.x, shown.y + light.y - shown.y * light.y, shown.z + light.z - shown.z * light.z};
                } else if (inside(toDevice, at.first, at.second)) {
                    colour = textured({at.first, at.second, 0.0}, {0.8, 0.8, 0.85}, 0.04, 90);
                }
                sum = sum + colour * (1.0 / Moments);
            }
            return sum;
        });
    };
    const QString footage = film.shoot("device.mov", Length, [&](int frame) { return shot(frame, false); });
    const QString picture = film.still("content.png", sampledLight(size, 3, [&](double x, double y) {
        const auto [u, v] = pixelToMotion(x, y, size.width(), size.height());
        return content(u, v);
    }));
    const auto graph = [&](bool blur) {
        GraphWriter w = film.writer();
        const int tracker = planarTracker(w, Device);
        const int pin = w.after(w.node(MediaNode), "transform.cornerpin", {{"follow", 1.0F}, {"motionBlur", blur ? 1.0F : 0.0F}, {"samples", 16.0F}, {"shutter", 180.0F}});
        static constexpr const char* Names[8] = {"to0X", "to0Y", "to1X", "to1Y", "to2X", "to2Y", "to3X", "to3Y"};
        for (std::size_t i = 0; i < 8; ++i) {
            w.set(pin, Names[i], Glass[i]);
        }
        w.wire(tracker, pin, EffectPorts::Motion);
        // The glass is black but for what it mirrors: screened back over the picture.
        EffectStack stack = showing(w.take(w.over(Picture, pin, EffectStack::Unconnected, {{"mode", static_cast<float>(MergeMode::Screen)}})), picture);
        trackPlane(film, &stack, footage, Length);
        return stack;
    };
    film.add(footage, 0, Length, graph(true));
    film.add(footage, Length, Length, graph(false));
    film.finish({}, true);

    const QRect all = QRect(QPoint(), size).adjusted(10, 10, -10, -10);
    double blurred = 0.0;
    double sharp = 0.0;
    double raw = 0.0;
    for (const int frame : {2, 9, 16, 23, 27}) {
        const QImage truth = shot(frame, true);
        blurred = std::max(blurred, worstOf(film.frame(frame), truth, all));
        sharp = std::max(sharp, worstOf(film.frame(Length + frame), truth, all));
        raw = std::max(raw, worstOf(shot(frame, false), truth, all));
    }
    std::printf("   worst tile off by %.1f of 255 with the shutter, %.1f without, %.1f before\n", blurred, sharp, raw);
    check(blurred < 14.0 && blurred < 0.5 * sharp && raw > 80.0, "12: the picture moves, blurs and mirrors with the glass");
}

// An answer cut short: the head jumps, the morph cut carries it over.
void jumpCut() {
    Film film("13 morph cut over a jump");
    constexpr int Take = 40;
    constexpr int Cut = 24;
    constexpr int Frames = 12;
    const QSize size = film.size();
    const auto speaker = [&](double shift, double tilt) {
        return sampledLight(size, 2, [&, shift, tilt](double x, double y) {
            const double dx = x - 480.0 - shift - tilt * (y - 420.0) / 300.0;
            const double dy = y - 230.0;
            const bool body = y > 330.0 && std::abs(dx) < 110.0 + 0.7 * (y - 330.0);
            if (dx * dx * 1.6 + dy * dy < 110.0 * 110.0) {
                const bool eye = std::hypot(std::abs(dx) - 34.0, dy + 20.0) < 9.0;
                const bool mouth = std::abs(dx) < 26.0 && std::abs(dy - 48.0) < 5.0;
                return eye || mouth ? V3{0.05, 0.02, 0.02} : textured({0.01 * dx, 0.01 * dy, 0.0}, {0.6, 0.38, 0.28}, 0.6, 21);
            }
            return body ? textured({0.01 * dx, 0.01 * dy, 3.0}, {0.12, 0.17, 0.32}, 0.5, 22) : textured({0.01 * x, 0.01 * y, 6.0}, {0.2, 0.19, 0.17}, 1.6, 23);
        });
    };
    const auto first = [](int frame) { return 3.0 * std::sin(0.2 * frame); };
    const auto second = [](int frame) { return 34.0 + 3.0 * std::sin(0.17 * frame); };
    const QString a = film.shoot("answer-a.mov", Take, [&](int frame) { return speaker(first(frame), 0.0); });
    const QString b = film.shoot("answer-b.mov", Take, [&](int frame) { return speaker(second(frame), 6.0); });
    const auto cut = [&](int start, TransitionKind kind) {
        film.add(a, start, Cut);
        TimelineClip& next = film.add(b, start + Cut, Cut);
        next.sourceStartFrame = 10; // there is more before the cut
        next.transition = kind;
        next.transitionFrames = Frames;
    };
    cut(0, TransitionKind::MorphCut);
    cut(2 * Cut + 12, TransitionKind::CrossDissolve); // apart: no transition between the two
    film.finish({}, true);

    const QRect head(330, 90, 330, 300);
    double morph = 0.0;
    double fade = 0.0;
    double jump = 0.0;
    double steepest = 0.0;
    for (int frame = Cut - Frames / 2; frame <= Cut + Frames / 2; ++frame) {
        const double part = (frame - (Cut - Frames / 2) + 0.5) / Frames;
        const QImage truth = speaker((1.0 - part) * first(frame) + part * second(frame - Cut + 10), 6.0 * part);
        if (part < 1.0) {
            morph = std::max(morph, apart(film.frame(frame), truth, head));
            fade = std::max(fade, apart(film.frame(2 * Cut + 12 + frame), truth, head));
        }
        steepest = std::max(steepest, apart(film.frame(frame - 1), film.frame(frame), head));
    }
    jump = apart(speaker(first(Cut), 0.0), speaker(second(10), 6.0), head);
    std::printf("   on the way %.2f of 255 off one moving head (a dissolve %.2f); steps up to %.2f, the jump was %.2f\n", morph, fade, steepest, jump);
    check(morph < 0.5 * fade, "13: one head on its way, not two");
    check(steepest < 0.45 * jump, "13: no step like the cut");
}

// The look of an old lens on lights in the night, a node a clip and then all of them.
void anamorphicLook() {
    Film film("14 anamorphic look");
    constexpr int Length = 12;
    const QSize size = film.size();
    const std::vector<QPointF> lamps{{480, 270}, {860, 90}, {120, 440}, {250, 130}};
    const QString night = film.still("night.png", sampledLight(size, 3, [&](double x, double y) {
        for (const QPointF& lamp : lamps) {
            if (std::hypot(x - lamp.x(), y - lamp.y()) < 7.0) {
                return V3{1.0, 1.0, 1.0};
            }
        }
        return V3{0.012, 0.016, 0.03};
    }));
    const auto glow = [](GraphWriter& w, int source) {
        const int halation = w.after(source, "stylize.glow", {{"threshold", 0.5F}, {"radius", w.pixels(26.0F)}, {"intensity", 6.0F}});
        w.colour(halation, "tint", {1.0F, 0.22F, 0.05F});
        const int streak = w.after(halation, "stylize.glow", {{"threshold", 0.5F}, {"radius", w.pixels(60.0F)}, {"intensity", 10.0F}, {"aspect", 8.0F}, {"type", 0.0F}});
        w.colour(streak, "tint", {0.25F, 0.5F, 1.0F});
        return streak;
    };
    const auto bent = [](GraphWriter& w, int source, float mode) {
        return w.after(source, "transform.lensdistort", {{"mode", mode}, {"k1", -0.12F}, {"k2", 0.02F}, {"overscan", 0.0F}});
    };
    int clips = 0;
    const auto show = [&](const std::function<int(GraphWriter&)>& build) {
        GraphWriter w = film.writer();
        film.add(night, Length * clips++, Length, w.take(build(w)));
    };
    const auto disc = [&](GraphWriter& w, float offset) {
        return w.over(w.solid({0.0F, 0.0F, 0.0F}), w.solid({1.0F, 1.0F, 1.0F}), w.node("mask.ellipse", {{"width", 0.2F}, {"height", 0.2F * 16.0F / 9.0F}, {"feather", 0.0F}, {"offset", offset}}));
    };
    show([&](GraphWriter& w) { return disc(w, 0.0F); });
    show([&](GraphWriter& w) { return disc(w, 40.0F); });
    show([&](GraphWriter& w) { return glow(w, Picture); });
    show([&](GraphWriter& w) { return bent(w, Picture, 1.0F); });
    show([&](GraphWriter& w) { return bent(w, bent(w, Picture, 1.0F), 0.0F); });
    show([&](GraphWriter& w) { return w.after(Picture, "stylize.aberration", {{"amount", 0.02F}}); });
    // All of it, only outside a grown mask in the middle.
    show([&](GraphWriter& w) {
        const int whole = w.after(bent(w, glow(w, Picture), 1.0F), "stylize.aberration", {{"amount", 0.004F}});
        return w.over(Picture, whole, w.node("mask.ellipse", {{"width", 0.1F}, {"height", 0.18F}, {"feather", w.pixels(30.0F)}, {"offset", w.pixels(60.0F)}, {"invert", 1.0F}}));
    });
    film.finish({}, true);
    const auto shown = [&](int clip) { return film.frame(Length * clip + Length / 2); };

    // The SDF grows a disc by the same length in every direction.
    const auto radius = [&](const QImage& picture) {
        int count = 0;
        for (int y = 0; y < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                count += qGray(picture.pixel(x, y)) > 187 ? 1 : 0;
            }
        }
        return std::sqrt(count / Pi);
    };
    const double grown = radius(shown(1)) - radius(shown(0));
    check(std::abs(grown - 40.0) < 0.7, QStringLiteral("14: a mask offset of 40 px grows it by %1").arg(grown));

    const QImage lit = shown(2);
    const auto lightAt = [&](const QImage& picture, double x, double y) { return mean(picture, QRect(static_cast<int>(x) - 2, static_cast<int>(y) - 2, 5, 5)); };
    const Rgb ring = lightAt(lit, 480, 270 - 14);
    const Rgb beside = lightAt(lit, 480 + 90, 270);
    const Rgb above = lightAt(lit, 480, 270 - 90);
    std::printf("   mask +%.2f px; halo %.0f %.0f %.0f, streak %.0f %.0f %.0f, above it %.0f %.0f %.0f\n", grown, ring[0], ring[1], ring[2], beside[0], beside[1], beside[2], above[0], above[1], above[2]);
    check(ring[0] > ring[1] + 15.0 && ring[0] / ring[2] > beside[0] / beside[2] + 0.1, "14: the halation is red");
    check(beside[2] > above[2] + 20.0 && beside[2] > beside[0] + 10.0, "14: the streak is blue and lies across");

    // Where a lamp is, by channel.
    const auto lampAt = [&](const QImage& picture, const QPointF& near, int channel) {
        double x = 0.0;
        double y = 0.0;
        double sum = 0.0;
        for (int row = std::max(0, static_cast<int>(near.y()) - 45); row < std::min(size.height(), static_cast<int>(near.y()) + 45); ++row) {
            for (int column = std::max(0, static_cast<int>(near.x()) - 45); column < std::min(size.width(), static_cast<int>(near.x()) + 45); ++column) {
                const QRgb p = picture.pixel(column, row);
                const double weight = std::max(0, (channel == 0 ? qRed(p) : channel == 1 ? qGreen(p) : qBlue(p)) - 90);
                x += weight * (column + 0.5);
                y += weight * (row + 0.5);
                sum += weight;
            }
        }
        require(sum > 0.0, "14: the lamp is there");
        return QPointF(x / sum, y / sum);
    };
    const auto outwards = [&](const QPointF& p) { return std::hypot(p.x() - 480.0, p.y() - 270.0); };
    const QImage lens = shown(3);
    const double middle = outwards(lampAt(lens, lamps[0], 1));
    const double corner = outwards(lampAt(lens, lamps[1], 1)) - outwards(lamps[1]);
    const double back = apart(shown(4), film.frame(Length * 4), QRect(QPoint(), size)) + apart(shown(4), QImage(night).convertToFormat(QImage::Format_RGB32), QRect(100, 60, 760, 420));
    const QImage split = shown(5);
    const double fringe = outwards(lampAt(split, lamps[1], 0)) - outwards(lampAt(split, lamps[1], 2));
    const double none = outwards(lampAt(split, lamps[0], 0)) - outwards(lampAt(split, lamps[0], 2));
    std::printf("   the lens moves a corner lamp by %.2f px, the middle by %.2f, there and back %.3f of 255; fringe %.2f px, in the middle %.2f\n", corner, middle, back, fringe, none);
    check(std::abs(corner) > 4.0 && middle < 0.5 && back < 1.0, "14: the lens bends the edges and undoes it again");
    check(std::abs(fringe) > 3.0 && std::abs(none) < 0.3, "14: red and blue part towards the edge");
    const QImage whole = shown(6);
    check(apart(whole, QImage(night).convertToFormat(QImage::Format_RGB32), QRect(455, 245, 50, 50)) < 1.0 && changed(whole, QImage(night).convertToFormat(QImage::Format_RGB32)).share > 0.01,
          "14: the mask keeps the middle as it was");
}

} // namespace production
