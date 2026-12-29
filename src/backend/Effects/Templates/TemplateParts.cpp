#include "TemplateParts.h"

void TemplateParts::openRight(GraphWriter& w, int mask, const Box& box, double from, double to) {
    w.key(mask, "width", from, 0.0F);
    w.key(mask, "width", to, box.width / w.width());
    w.key(mask, "centerX", from, w.shareX(box.x - box.width / 2.0F));
    w.key(mask, "centerX", to, w.shareX(box.x));
}

int TemplateParts::written(GraphWriter& w, int below, const QString& text, float size, float x, float y, double from, GraphWriter::Values values) {
    const int node = w.words(text, size, x, y, values);
    w.set(node, "alignment", 0.0F);
    w.set(node, "revealStyle", static_cast<float>(static_cast<int>(TextProgram::RevealStyle::Rise)));
    w.set(node, "revealOverlap", 6.0F);
    w.key(node, "reveal", from, 0.0F);
    w.key(node, "reveal", from + 0.7, 1.0F);
    w.wire(below, node);
    return node;
}

int TemplateParts::alone(GraphWriter& w, int text) {
    w.wire(w.solid({0.0F, 0.0F, 0.0F}, 0.0F), text);
    return text;
}

int TemplateParts::shoot(GraphWriter& w, int scene, int camera, std::initializer_list<int> lights, int background, GraphWriter::Values values) {
    const int render = w.node("scene3d.render", values);
    w.wire(scene, render);
    w.wire(background, render, EffectPorts::Second);
    if (lights.size() > 0) {
        w.set(render, "headlight", 0.0F);
        const int manager = w.node("scene3d.lightManager");
        int slot = 0;
        for (const int light : lights) {
            w.wire(light, manager, slot++);
        }
        w.wire(manager, render, EffectPorts::LightDock);
    }
    const int cameras = w.node("scene3d.cameraManager");
    w.wire(camera, cameras);
    w.wire(cameras, render, EffectPorts::CameraDock);
    return render;
}

int TemplateParts::both(GraphWriter& w, int first, int second) {
    const int merge = w.node("scene3d.merge");
    w.wire(first, merge);
    w.wire(second, merge, EffectPorts::Second);
    return merge;
}

int TemplateParts::sky(GraphWriter& w, const GraphWriter::Rgb& above, const GraphWriter::Rgb& below, float intensity) {
    const int upwards = w.node("mask.gradient", {{"rotation", 180.0F}, {"centerY", 0.36F}, {"length", w.pixels(420.0F)}});
    return w.after(w.over(w.solid(above), w.solid(below), upwards), "scene3d.light", {{"type", 3.0F}, {"intensity", intensity}});
}
