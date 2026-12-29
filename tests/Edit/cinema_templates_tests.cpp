// The cinema library: every look, graphic, credit roll and hero shot is there, the
// roll of the credits is exact to the frame and steady to the pixel, templates lie on
// top of what a clip already has and begin where it does, and what they cost in HD.

#include "Support/CodedClip.h"
#include "Support/GraphBuild.h"
#include "Support/TemplateExport.h"
#include "backend/Effects/Catalog/TextValues.h"
#include "backend/Effects/Stack/SubnetGraph.h"
#include "backend/Effects/Templates/StackTemplates.h"
#include "backend/ImageRendering/CpuVideoFrameRenderer.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/Text/CreditRoll.h"
#include "backend/Text/TextFields.h"
#include "backend/Text/TextLayout.h"
#include "backend/Viewer/Decode/VideoStreamDecoder.h"

#include <QDir>
#include <QGuiApplication>
#include <QLinearGradient>
#include <QPainter>
#include <QTemporaryDir>

#include <cmath>
#include <cstring>

using namespace fxtest;

namespace {

const float* at(const QImage& image, int x, int y) { return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4; }

QImage empty(const QSize& size) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    image.fill(Qt::transparent);
    return image;
}

// One frame of a graph by the CPU reference.
QImage shown(const EffectStack& stack, const QImage& below, qint64 frame, const FrameRate& rate, qint64 total = 0, const QImage& media = {}) {
    EffectContext context = contextOf(below.size());
    context.frame = context.sourceFrame = frame;
    context.totalFrames = total;
    context.rate = rate;
    bool complete = false;
    const EffectChain chain = stack.chain(context, &complete);
    require(complete, "the graph is complete");
    std::vector<QImage> pictures;
    for (const EffectMediaRequest& request : chain.media()) {
        pictures.push_back(request.isTable() ? QImage() : media.isNull() ? empty(below.size()) : media);
    }
    return chain.applyReference(below, pictures);
}

void testLibrary() {
    std::printf("== the library\n");
    using Group = StackTemplates::Group;
    const std::pair<const char*, Group> wanted[] = {
        {"documentary.clean", Group::Documentary}, {"documentary.document", Group::Documentary}, {"documentary.split", Group::Documentary}, {"documentary.counter", Group::Documentary}, {"documentary.pip", Group::Documentary}, {"documentary.map", Group::Documentary}, {"documentary.wall", Group::Documentary}, {"documentary.chapter", Group::Documentary}, {"template.lowerThird.glass", Group::LowerThird},
        {"scifi.reveal", Group::SciFi}, {"scifi.hologram", Group::SciFi}, {"scifi.studio", Group::SciFi},
        {"music.chrome", Group::MusicVideo}, {"music.prism", Group::MusicVideo}, {"music.tape", Group::MusicVideo}, {"music.super8", Group::MusicVideo}, {"blockbuster.leak", Group::Blockbuster},
        {"thriller.teal", Group::Thriller}, {"thriller.flare", Group::Thriller}, {"thriller.handheld", Group::Thriller}, {"thriller.surveillance", Group::Thriller},
        {"blockbuster.scope", Group::Blockbuster}, {"blockbuster.bleach", Group::Blockbuster}, {"blockbuster.mist", Group::Blockbuster}, {"blockbuster.impact", Group::Blockbuster},
        {"credits.roll", Group::Credits}, {"credits.crawl", Group::Credits}, {"title.shatter", Group::Title}, {"title.box", Group::Title},
        {"hero.godrays", Group::HeroShot}, {"hero.screen", Group::HeroShot}, {"hero.explosion", Group::HeroShot}, {"hero.fog", Group::HeroShot},
        {"water.collision", Group::Water}, {"water.waves", Group::Water}, {"water.shallow", Group::Water},
        {"showcase.wrecking", Group::Showcase}, {"showcase.blast", Group::Showcase}, {"showcase.storm", Group::Showcase}, {"showcase.sand", Group::Showcase},
        {"showcase.field", Group::Showcase}, {"showcase.soft", Group::Showcase}};
    const std::vector<StackTemplates::Entry>& all = StackTemplates::all();
    for (const auto& [id, group] : wanted) {
        const char* name = id;
        const auto entry = std::find_if(all.begin(), all.end(), [name](const StackTemplates::Entry& each) { return each.id == QLatin1String(name); });
        require(entry != all.end() && entry->group == group, QStringLiteral("%1 is in its group").arg(QLatin1String(name)));
    }
    const auto uses = [](const char* id, std::initializer_list<const char*> effects) {
        const EffectStack stack = StackTemplates::stack(QLatin1String(id), QSize(1920, 1080), {24, 1});
        for (const char* effect : effects) {
            const bool found = std::any_of(stack.instances().begin(), stack.instances().end(), [effect](const EffectInstance& node) { return node.effectId == QLatin1String(effect); });
            check(found, QStringLiteral("%1 is built with %2").arg(QLatin1String(id), QLatin1String(effect)));
        }
    };
    uses("hero.godrays", {"simulation.volumeSolver", "simulation.particleEmitter", "scene3d.render"});
    uses("hero.screen", {"transform.planartracker", "transform.cornerpin", "blur.zdefocus"});
    uses("hero.explosion", {"simulation.voronoiFracture", "simulation.particleVolumeSource", "simulation.volumeSolver", "simulation.rigidSolver"});
    uses("hero.fog", {"scene3d.card", "deep.merge", "blur.zdefocus"});
    for (const char* id : {"water.collision", "water.waves"}) {
        uses(id, {"simulation.liquidSource", "simulation.liquidCollision", "simulation.liquidSolver", "simulation.liquidSurface", "simulation.whitewater", "scene3d.light", "scene3d.render"});
    }
    uses("water.shallow", {"simulation.liquidSource", "simulation.liquidForce", "simulation.liquidSolver", "simulation.liquidSurface", "scene3d.light", "scene3d.render"});
    // Each couples systems of different kinds.
    uses("showcase.wrecking", {"simulation.deformable", "simulation.deformerSolver", "simulation.rigidSolver", "simulation.rigidDebris", "simulation.volumeSolver"});
    uses("showcase.blast", {"simulation.volumeSolver", "simulation.shockwave", "simulation.rigidSolver", "simulation.deformerSolver"});
    uses("showcase.storm", {"simulation.oceanSpectrum", "simulation.liquidSolver", "simulation.whitewater", "simulation.rigidSolver"});
    uses("showcase.sand", {"simulation.granularSolver", "simulation.rigidSolver", "simulation.fieldExpression", "simulation.volumeSolver"});
    uses("showcase.field", {"simulation.fieldExpression", "simulation.particleForce", "simulation.volumeForce", "simulation.deformerSolver", "simulation.rigidForce"});
    uses("showcase.soft", {"simulation.deformable", "simulation.deformerSolver", "simulation.rigidSolver", "scene3d.render"});
    uses("documentary.map", {"scene3d.card", "scene3d.text", "simulation.volumeSolver", "blur.zdefocus", "composite.media"});
    uses("documentary.wall", {"scene3d.card", "blur.zdefocus", "stylize.filmGrain", "stylize.glow", "composite.media"});
    uses("scifi.reveal", {"scene3d.text", "simulation.volumeSolver", "stylize.lensflare", "blur.zdefocus"});
    uses("scifi.hologram", {"scene3d.text", "scene3d.cameraTracker", "stylize.aberration", "stylize.glow"});
    uses("scifi.studio", {"scene3d.text", "simulation.volumeSolver", "simulation.particleEmitter", "stylize.lensflare", "blur.zdefocus"});
    uses("music.chrome", {"scene3d.text", "scene3d.light", "stylize.lensflare", "transform.transform"});
    uses("music.prism", {"motion.retime", "transform.displace", "stylize.aberration", "stylize.glow"});
    uses("music.tape", {"transform.lensdistort", "stylize.filmGrain", "stylize.glow"});
    uses("music.super8", {"transform.transform", "stylize.filmGrain", "stylize.glow"});
    uses("title.shatter", {"simulation.voronoiFracture", "simulation.volumeSolver", "stylize.lensflare", "blur.zdefocus"});
    // Those come as one container, which dissolves into the same nodes.
    for (const char* id : {"template.lowerThird.glass", "documentary.chapter", "scifi.reveal", "scifi.studio", "music.chrome", "music.prism", "music.tape", "music.super8"}) {
        EffectStack stack = StackTemplates::stack(QLatin1String(id), QSize(1920, 1080), {24, 1});
        const std::vector<int> outside = stack.nodesIn(0);
        require(outside.size() == 1 && SubnetGraph::isContainer(stack.instances()[static_cast<std::size_t>(outside.front())]), QStringLiteral("%1 is one VFX Subnet").arg(QLatin1String(id)));
        check(stack.ungroup(outside.front()) && stack.nodesIn(0).size() > 5, QStringLiteral("%1 dissolves").arg(QLatin1String(id)));
    }
}

void testRoll() {
    std::printf("== where the credits are\n");
    for (const FrameRate& rate : {FrameRate(24000, 1001), FrameRate(25, 1), FrameRate(30000, 1001), FrameRate(60000, 1001)}) {
        CreditRoll roll;
        roll.blockHeight = 4000.0;
        roll.speed = 100.0;
        roll.rate = rate;
        // An hour in: the same as the fraction, not a sum of rounded steps.
        const std::int64_t hour = rate.num * 3600 / rate.den;
        const double exact = 100.0 * static_cast<double>(hour) * static_cast<double>(rate.den) / static_cast<double>(rate.num);
        check(std::abs(roll.moved(hour) - exact) < 1e-6, "exact after an hour");
        roll.wholePixels = true;
        const double step = roll.moved(1);
        check(step == std::floor(step) && step >= 1.0, "a whole number of pixels");
        for (std::int64_t frame = 0; frame < 5000; frame += 7) {
            check(roll.moved(frame + 1) - roll.moved(frame) == step, "the same step every frame");
        }
        roll.speed = 0.0;
        roll.frames = 300;
        check(roll.moved(299) >= roll.way() && roll.moved(298) < roll.way() + step * 60.0, "through when the clip ends");
        roll.wholePixels = false;
        check(std::abs(roll.moved(299) - roll.way()) < 1e-9, "to the pixel without steps");
    }
    CreditRoll leaning;
    leaning.lean = 55.0;
    const MotionMatrix plane = leaning.plane();
    const auto low = plane.map(0.3, 0.5);
    require(low.has_value(), "the lower edge is seen");
    check(std::abs(low->first - 0.3) < 1e-9 && std::abs(low->second - 0.5) < 1e-9, "the lower edge stays where it is");
    const auto high = plane.map(0.3, leaning.upperEdge() / leaning.pictureHeight);
    require(high.has_value(), "the upper edge is seen");
    check(std::abs(high->second + 0.5) < 1e-6 && high->first < 0.15, "it runs away up to the upper edge");
}

EffectStack credits(const QString& text, std::initializer_list<std::pair<const char*, float>> values) {
    EffectStack stack;
    const int node = add(stack, "text.credits", values);
    stack.setText(stack.indexOfNode(node), text);
    wire(stack, node, EffectStack::MediaOut);
    return stack;
}

void testCredits() {
    std::printf("== the credits as a picture\n");
    const QSize size(400, 240);
    const QImage below = empty(size);
    const FrameRate rate(24000, 1001);
    const QString text = QStringLiteral("Role | Name\nCamera | Someone Else\nEditor | Another");
    const EffectStack locked = credits(text, {{"size", 24.0F}, {"speed", 72.0F}, {"fadeTop", 0.0F}, {"fadeBottom", 0.0F}, {"wholePixels", 1.0F}});
    const QImage first = shown(locked, below, 50, rate);
    const QImage second = shown(locked, below, 51, rate);
    int step = 0;
    float worst = 1.0F;
    for (int distance = 1; distance <= 6; ++distance) {
        float apart = 0.0F;
        for (int y = 0; y + distance < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                apart = std::max(apart, std::abs(at(second, x, y)[3] - at(first, x, y + distance)[3]));
            }
        }
        if (apart < worst) {
            worst = apart;
            step = distance;
        }
    }
    std::printf("   locked: %d px a frame, largest difference of the shifted picture %.1e\n", step, static_cast<double>(worst));
    check(step == 3 && worst < 2e-3F, "locked to the pixel a frame is the one before, moved up");

    // Two columns with a gap between them.
    double left = 0.0;
    double middle = 0.0;
    double right = 0.0;
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            const double ink = static_cast<double>(at(first, x, y)[3]);
            (x < 190 ? left : x < 210 ? middle : right) += ink;
        }
    }
    check(left > 50.0 && right > 50.0 && middle < 0.01, QStringLiteral("two columns: %1, %2, %3").arg(left).arg(middle).arg(right));

    // The edges fade out, from nothing to everything.
    const QString wall = QStringList(60, QStringLiteral("MMMMMMMMMMMM")).join(QLatin1Char('\n'));
    const EffectStack fading = credits(wall, {{"size", 24.0F}, {"speed", 100.0F}, {"fadeTop", 60.0F}, {"fadeBottom", 90.0F}, {"lineSpacing", 0.8F}});
    const QImage faded = shown(fading, below, 120, rate);
    const auto strongest = [&](int from, int to) {
        float most = 0.0F;
        for (int y = from; y < to; ++y) {
            for (int x = 0; x < size.width(); ++x) {
                most = std::max(most, at(faded, x, y)[3]);
            }
        }
        return most;
    };
    check(strongest(0, 3) < 0.02F && strongest(237, 240) < 0.02F, "nothing at the edges");
    check(strongest(0, 20) < 0.4F && strongest(215, 240) < 0.3F && strongest(65, 145) > 0.99F, "everything in the middle");

    // The logo stands in its line and rolls with it.
    EffectStack branded = credits(QStringLiteral("[logo]\nBelow"), {{"size", 20.0F}, {"speed", 100.0F}, {"logoHeight", 80.0F}, {"fadeTop", 0.0F}, {"fadeBottom", 0.0F}});
    const int media = add(branded, "composite.media", {});
    require(branded.setMedia(branded.indexOfNode(media), QStringLiteral("logo.png")), "the picture of the logo");
    require(branded.connect(media, branded.instances().front().nodeId, EffectPorts::Second), "a logo");
    QImage logo(size, QImage::Format_RGBA32FPx4);
    logo.fill(Qt::red);
    const QImage early = shown(branded, below, 36, rate, 0, logo);
    double area = 0.0;
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            area += at(early, x, y)[0] > 0.5F && at(early, x, y)[1] < 0.1F ? 1.0 : 0.0;
        }
    }
    check(std::abs(area - 80.0 * 80.0 * 400.0 / 240.0) < 600.0, QStringLiteral("a logo 80 px high: %1 px").arg(area));

    // A long roll costs what is seen of it.
    QStringList names;
    for (int i = 0; i < 2000; ++i) {
        names << QStringLiteral("Department %1 | Person %1").arg(i);
    }
    const EffectStack film = credits(names.join(QLatin1Char('\n')), {{"size", 24.0F}, {"speed", 100.0F}});
    EffectContext context = contextOf(size);
    context.rate = rate;
    context.frame = context.sourceFrame = 6000;
    QElapsedTimer timer;
    timer.start();
    film.chain(context);
    const double set = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    timer.restart();
    std::size_t floats = 0;
    for (int frame = 0; frame < 100; ++frame) {
        context.frame = context.sourceFrame = 6000 + frame;
        const EffectChain chain = film.chain(context);
        for (const EffectPass& pass : chain.passes()) {
            floats = std::max(floats, pass.parameters.size());
        }
    }
    const double each = static_cast<double>(timer.nsecsElapsed()) / 1e8;
    std::printf("   2000 lines: set once in %.0f ms, then %.3f ms and %zu numbers a frame\n", set, each, floats);
    check(floats > 100 && floats < 12000 && each < 10.0, "only the lines in the picture are drawn");
}

void testFields() {
    std::printf("== fields in a text\n");
    const FrameRate rate(25, 1);
    const auto filled = [&](const char* text, double number) { return TextFields::filled(QString::fromLatin1(text), number, 75, rate); };
    check(filled("{number}", 41.6) == QLatin1String("42") && filled("{number:2} %", 41.6) == QLatin1String("41.60 %"), "decimals");
    check(filled("{number:,}", 1234567.0) == QLatin1String("1,234,567") && filled("{number:.}", -1000.0) == QLatin1String("-1.000") && filled("{number:,}", 999.0) == QLatin1String("999"), "thousands");
    check(filled("a {numbers} {number:xx} {number", 5.0) == QLatin1String("a {numbers} {number:xx} {number"), "what is no field stays");
    check(filled("{timecode}", 0.0) == QLatin1String("00:00:03:00") && TextFields::usesTime(QStringLiteral("x {timecode}")) && !TextFields::usesTime(QStringLiteral("{number}")), "timecode");
    EffectStack stack;
    const int node = add(stack, "text.2d", {});
    wire(stack, node, EffectStack::MediaOut);
    stack.setText(stack.indexOfNode(node), QStringLiteral("{number}"));
    check(!stack.isTimeDependent(), "a number without keys stands still");
    stack.setText(stack.indexOfNode(node), QStringLiteral("{timecode}"));
    check(stack.isTimeDependent(), "a clock runs");
}

void testFilm() {
    std::printf("== film curves\n");
    const QSize size(64, 4);
    QImage ramp(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            auto* p = reinterpret_cast<float*>(ramp.scanLine(y)) + x * 4;
            p[0] = p[1] = p[2] = 0.002F * std::exp2(static_cast<float>(x) * 10.0F / 63.0F);
            p[3] = 1.0F;
        }
    }
    const auto graded = [&](std::initializer_list<std::pair<const char*, float>> values) {
        EffectStack stack;
        wire(stack, EffectStack::MediaIn, add(stack, "color.film", values));
        wire(stack, stack.instances().front().nodeId, EffectStack::MediaOut);
        return shown(stack, ramp, 0, {24, 1});
    };
    check(std::memcmp(graded({}).constBits(), ramp.constBits(), static_cast<std::size_t>(ramp.sizeInBytes())) == 0, "neutral it changes nothing");
    const QImage hard = graded({{"contrast", 1.0F}});
    check(at(hard, 12, 0)[0] < at(ramp, 12, 0)[0] && at(hard, 58, 0)[0] > at(ramp, 58, 0)[0], "contrast darkens shadows and lightens highlights");
    for (int x = 1; x < size.width(); ++x) {
        check(at(hard, x, 0)[0] >= at(hard, x - 1, 0)[0], "and never turns a step round");
    }
    const QImage cold = graded({{"shadowsBlue", 0.05F}, {"highlightsRed", 0.05F}});
    check(at(cold, 14, 0)[2] > 1.1F * at(cold, 14, 0)[0] && at(cold, 56, 0)[0] > 1.05F * at(cold, 56, 0)[2], "a colour each for shadows and highlights");
}

void testOnClip() {
    std::printf("== on top of what a clip has\n");
    const FrameRate rate(24, 1);
    const QSize size(320, 180);
    EffectStack clip;
    wire(clip, EffectStack::MediaIn, add(clip, "color.correction", {{"exposure", 1.0F}}));
    wire(clip, clip.instances().front().nodeId, EffectStack::MediaOut);
    QImage below(size, QImage::Format_RGBA32FPx4);
    below.fill(QColor(40, 60, 90));
    for (const char* id : {"thriller.teal", "blockbuster.bleach", "documentary.split"}) {
        const EffectStack both = StackTemplates::applied(clip, QLatin1String(id), size, rate);
        check(both.instances().front() == clip.instances().front(), "the clip's own nodes stay");
        const QImage one = shown(StackTemplates::stack(QLatin1String(id), size, rate), shown(clip, below, 40, rate), 40, rate);
        const QImage all = shown(both, below, 40, rate);
        float apart = 0.0F;
        for (int y = 0; y < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                apart = std::max(apart, std::abs(at(one, x, y)[1] - at(all, x, y)[1]));
            }
        }
        check(apart < 1e-5F, QStringLiteral("%1 gets the picture of the graph: %2").arg(QLatin1String(id)).arg(static_cast<double>(apart)));
        check(EffectStack::fromJson(both.toJson()) == both, "it survives the project file");
    }
    check(StackTemplates::applied(clip, QStringLiteral("none"), size, rate) == clip, "an unknown one changes nothing");
    // A title onto a title: the second alone, on what was below the first, and what
    // came after the first stays behind.
    std::vector<QString> writing;
    for (const StackTemplates::Entry& entry : StackTemplates::all()) {
        const EffectStack graph = StackTemplates::stack(entry.id, size, rate);
        if (std::any_of(graph.instances().begin(), graph.instances().end(), [](const EffectInstance& node) { return TextValues::isTitle(node.effectId); })) {
            writing.push_back(entry.id);
        }
    }
    check(writing.size() > 10, "many templates write something");
    for (std::size_t index = 0; index < writing.size(); ++index) {
        const QString& second = writing[(index + 1) % writing.size()];
        const EffectStack first = StackTemplates::applied(clip, writing[index], size, rate);
        const EffectStack replaced = StackTemplates::applied(first, second, size, rate);
        const EffectStack alone = StackTemplates::applied(clip, second, size, rate);
        check(replaced.size() == alone.size() && replaced.isConnected() && replaced.instances().front() == clip.instances().front() &&
                  shown(replaced, below, 40, rate) == shown(alone, below, 40, rate),
              QStringLiteral("%1 takes the place of %2: %3 nodes, %4 alone").arg(second, writing[index]).arg(replaced.size()).arg(alone.size()));
    }
    EffectStack graded = StackTemplates::applied(EffectStack(), writing.front(), size, rate);
    const int titled = graded.sourceOf(EffectStack::MediaOut);
    const int last = add(graded, "color.correction", {{"exposure", 1.0F}});
    wire(graded, titled, last);
    wire(graded, last, EffectStack::MediaOut);
    const EffectStack changed = StackTemplates::applied(graded, writing.back(), size, rate);
    check(changed.indexOfNode(last) >= 0 && changed.isRendered(changed.indexOfNode(last)) && changed.indexOfNode(titled) < 0,
          "the correction behind the title stays, the title goes");
    // A clip cut out of the middle of its source: the same pictures, that much later.
    for (const StackTemplates::Entry& entry : StackTemplates::all()) {
        const EffectStack plain = StackTemplates::stack(entry.id, size, rate);
        const EffectStack later = StackTemplates::stack(entry.id, size, rate, 480);
        for (std::size_t node = 0; node < plain.instances().size(); ++node) {
            for (const qint64 frame : {0, 13, 50}) {
                const std::vector<float> a = plain.instances()[node].valuesAt(frame);
                const std::vector<float> b = later.instances()[node].valuesAt(frame + 480);
                for (std::size_t value = 0; value < a.size(); ++value) {
                    const bool counted = std::abs(b[value] - a[value] - 480.0F) < 1e-2F; // a number of a frame
                    check(std::abs(a[value] - b[value]) < 1e-3F || counted, entry.id + QStringLiteral(" begins with the clip"));
                }
            }
        }
    }
    const EffectStack shake = StackTemplates::stack(QStringLiteral("thriller.handheld"), size, rate);
    const EffectStack shifted = StackTemplates::stack(QStringLiteral("thriller.handheld"), size, rate, 480);
    const QImage a = shown(shake, below, 17, rate);
    const QImage b = shown(shifted, below, 497, rate);
    check(std::abs(at(a, 5, 5)[0] - at(b, 5, 5)[0]) < 1e-4F, "expressions, too");
}

// The hero shots in HD through the real export.
void testShots(const std::vector<const char*>& wanted, int length = 48) {
    std::printf("== hero shots in 1920 x 1080\n");
    const QSize size(1920, 1080);
    QImage below(size, QImage::Format_RGBA8888);
    {
        QPainter painter(&below);
        QLinearGradient sky(0, 0, 0, size.height());
        sky.setColorAt(0.0, QColor(96, 120, 150));
        sky.setColorAt(1.0, QColor(66, 60, 58));
        painter.fillRect(below.rect(), sky);
        painter.fillRect(QRect(1500, 200, 120, 90), QColor(255, 236, 200));
    }
    const QString shots = qEnvironmentVariable("FX_UI_GRAB");
    QTemporaryDir directory;
    for (const char* id : wanted) {
        const QString path = directory.filePath(QLatin1String(id) + QStringLiteral(".mov"));
        const double seconds = exportGraphs(path, below, {StackTemplates::stack(QLatin1String(id), size, {24, 1})}, length, {24, 1});
        std::printf("   %-16s %5.1f ms a frame, with simulation, rendering and ProRes\n", id, 1000.0 * seconds / length);
        VideoStreamDecoder decoder(VideoStreamDecoder::Options{});
        QString error;
        require(decoder.open(path, &error), error);
        QImage pictures[2];
        for (int moment = 0; moment < 2; ++moment) {
            const int frame = moment == 0 ? 18 : length - 4;
            DecodedFrame decoded;
            require(decoder.frameAt(codedTimeUs(frame), &decoded, &error), error);
            pictures[moment] = CpuVideoFrameRenderer::renderVideoFrame(decoded.picture).convertToFormat(QImage::Format_RGB32);
            if (!shots.isEmpty()) {
                pictures[moment].save(QDir(shots).filePath(QStringLiteral("hd-%1-%2.png").arg(QLatin1String(id)).arg(frame)));
            }
        }
        if (!shots.isEmpty()) { // eight moments of it as one picture
            QImage sheet(2560, 2 * 360, QImage::Format_RGB32);
            QPainter painter(&sheet);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            for (int moment = 0; moment < 8; ++moment) {
                DecodedFrame decoded;
                require(decoder.frameAt(codedTimeUs((moment + 1) * length / 8 - 2), &decoded, &error), error);
                painter.drawImage(QRect(moment % 4 * 640, moment / 4 * 360, 640, 360), CpuVideoFrameRenderer::renderVideoFrame(decoded.picture));
            }
            painter.end();
            sheet.save(QDir(shots).filePath(QStringLiteral("sheet-%1.png").arg(QLatin1String(id))));
        }
        int white = 0;
        int moved = 0;
        for (int y = 0; y < size.height(); y += 4) {
            for (int x = 0; x < size.width(); x += 4) {
                const QColor now = pictures[1].pixelColor(x, y);
                const QColor before = pictures[0].pixelColor(x, y);
                white += now.red() > 250 && now.green() > 250 && now.blue() > 250 ? 1 : 0;
                moved += std::abs(now.red() - before.red()) + std::abs(now.green() - before.green()) + std::abs(now.blue() - before.blue()) > 12 ? 1 : 0;
            }
        }
        const int all = size.width() * size.height() / 16;
        check(white < all / 10, QStringLiteral("%1 is not burnt out: %2 % white").arg(QLatin1String(id)).arg(100.0 * white / all));
        check(moved > all / 200, QStringLiteral("%1 moves").arg(QLatin1String(id)));
    }
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QGuiApplication application(argc, argv);
    if (argc > 1 && std::strcmp(argv[1], "coupled") == 0) { // a test of its own: these take long
        if (VulkanContext::shared(nullptr)) {
            testShots({"showcase.wrecking", "showcase.blast", "showcase.storm", "showcase.sand", "showcase.field", "showcase.soft"});
        } else {
            std::printf("no Vulkan device: the shots are skipped\n");
        }
        return finish("cinema_templates_tests");
    }
    if (argc > 1) { // only these shots, twice as long
        testShots(std::vector<const char*>(argv + 1, argv + argc), 96);
        return finish("cinema_templates_tests");
    }
    testLibrary();
    testRoll();
    testCredits();
    testFields();
    testFilm();
    testOnClip();
    if (VulkanContext::shared(nullptr)) {
        testShots({"hero.godrays", "hero.screen", "hero.explosion", "hero.fog", "title.shatter", "documentary.map", "documentary.wall", "scifi.reveal", "scifi.studio", "music.chrome", "water.collision", "water.waves", "water.shallow"});
    } else {
        std::printf("no Vulkan device: the shots are skipped\n");
    }
    return finish("cinema_templates_tests");
}
