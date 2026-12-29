// Text 3D: the meshes of extruded letters and the node that makes them.
#include "Support/GraphBuild.h"
#include "Support/SceneStage.h"
#include "Support/TestCheck.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/Scene3D/Graph/SceneEvaluator.h"
#include "backend/Scene3D/Model/ExtrudedText.h"
#include "backend/Text/TextOutlines.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QPainter>

#include <cmath>
#include <cstdio>
#include <map>
#include <tuple>

using namespace fxtest;

namespace {

QString text(const char* value) { return QString::fromUtf8(value); }

Vec3 at(const std::vector<float>& stream, std::uint32_t i) { return {stream[i * 3], stream[i * 3 + 1], stream[i * 3 + 2]}; }

// What the triangles of all zones together enclose.
struct Body {
    double volume = 0.0;
    int openEdges = 0;      // not met by exactly one triangle from the other side
    double wrongNormals = 0.0; // share of the area whose normals look away from its face
};

Body bodyOf(const TextSolid& solid) {
    using Point = std::tuple<float, float, float>;
    std::vector<std::tuple<Point, Point, int>> edges;
    Body body;
    double area = 0.0;
    for (const MeshHandle& mesh : solid.zones) {
        if (!mesh) {
            continue;
        }
        std::string error;
        require(mesh->validate(&error) && mesh->hasNormals() && mesh->hasUvs(), QString::fromStdString(error));
        for (std::size_t t = 0; t + 2 < mesh->indices.size(); t += 3) {
            Vec3 p[3];
            for (std::size_t k = 0; k < 3; ++k) {
                p[k] = at(mesh->positions, mesh->indices[t + k]);
            }
            for (std::size_t k = 0; k < 3; ++k) {
                const auto key = [](const Vec3& v) { return Point(v.x, v.y, v.z); };
                const Point a = key(p[k]);
                const Point b = key(p[(k + 1) % 3]);
                edges.emplace_back(std::min(a, b), std::max(a, b), a < b ? 1 : -1);
            }
            body.volume += static_cast<double>(dot(p[0], cross(p[1], p[2]))) / 6.0;
            const Vec3 face = cross(p[1] - p[0], p[2] - p[0]);
            const auto size = static_cast<double>(length(face));
            area += size;
            for (std::size_t k = 0; k < 3; ++k) {
                const Vec3 n = at(mesh->normals, mesh->indices[t + k]);
                if (std::abs(length(n) - 1.0F) > 1e-3F || static_cast<double>(dot(n, face)) < -0.01 * size) {
                    body.wrongNormals += size / 3.0;
                }
            }
        }
    }
    std::sort(edges.begin(), edges.end());
    for (std::size_t first = 0, i = 0; first < edges.size(); first = i) {
        int balance = 0;
        for (; i < edges.size() && std::get<0>(edges[i]) == std::get<0>(edges[first]) && std::get<1>(edges[i]) == std::get<1>(edges[first]); ++i) {
            balance += std::get<2>(edges[i]);
        }
        body.openEdges += balance != 0 ? 1 : 0;
    }
    body.wrongNormals /= std::max(area, 1e-12);
    return body;
}

double areaOf(const TextShape& shape) {
    double sum = 0.0;
    for (const TextShape::Glyph& glyph : shape.glyphs) {
        for (std::uint32_t c = glyph.firstContour; c < glyph.firstContour + glyph.contours; ++c) {
            const std::size_t first = shape.contourStart(c);
            const std::size_t count = shape.contourEnds[c] - first;
            for (std::size_t i = 0; i < count; ++i) {
                const float* a = &shape.points[(first + i) * 2];
                const float* b = &shape.points[(first + (i + 1) % count) * 2];
                sum += 0.5 * (static_cast<double>(a[0]) * static_cast<double>(b[1]) - static_cast<double>(b[0]) * static_cast<double>(a[1]));
            }
        }
    }
    return std::abs(sum);
}

void testClosed() {
    const QString alphabet = text("ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz 0123456789 ÄÖÜß&@§%€#*!?;ﬁ");
    int solidsSeen = 0;
    double building = 0.0;
    const QStringList families{text("Arial"), text("Times New Roman"), text("Segoe Script"), text("Consolas")};
    for (const QString& family : families) {
        TextStyle style;
        style.text = alphabet;
        style.family = family;
        const std::shared_ptr<const TextShape> shape = TextOutlines::of(style);
        require(shape->glyphs.size() > 70, text("the letters"));
        for (int profile = 0; profile < BevelProfileCount; ++profile) {
            for (const float bevel : {0.0F, 0.01F, 0.04F, 0.3F}) {
                for (const int subdivisions : {1, 5}) {
                    TextExtrusion e;
                    e.bevel = bevel;
                    e.profile = static_cast<BevelProfile>(profile);
                    e.subdivisions = subdivisions;
                    QElapsedTimer timer;
                    timer.start();
                    const ExtrudedText::Solids solids = ExtrudedText::of(*shape, e, false);
                    building += static_cast<double>(timer.nsecsElapsed()) / 1e6;
                    require(solids->size() == shape->glyphs.size(), text("one solid per letter"));
                    const QString name = QStringLiteral("%1, profile %2, bevel %3, %4 steps").arg(family).arg(profile).arg(bevel).arg(subdivisions);
                    int open = 0;
                    int empty = 0;
                    int plain = 0;
                    double wrong = 0.0;
                    std::vector<Body> bodies(solids->size());
                    parallelFor(static_cast<int>(solids->size()), [&](int begin, int end) {
                        for (int i = begin; i < end; ++i) {
                            bodies[static_cast<std::size_t>(i)] = bodyOf((*solids)[static_cast<std::size_t>(i)]);
                        }
                    }, 1);
                    for (std::size_t i = 0; i < solids->size(); ++i) {
                        const Body& body = bodies[i];
                        const TextSolid& solid = (*solids)[i];
                        open += body.openEdges;
                        empty += body.volume <= 0.0 ? 1 : 0;
                        wrong = std::max(wrong, body.wrongNormals);
                        plain += bevel > 0.0F && !solid.zones[1] ? 1 : 0;
                        ++solidsSeen;
                    }
                    check(open == 0 && empty == 0 && plain == 0,
                          QStringLiteral("%1: %2 open edges, %3 empty, %4 without a bevel").arg(name).arg(open).arg(empty).arg(plain));
                    check(wrong < 0.02, QStringLiteral("%1: normals of %2 of a letter look the wrong way").arg(name).arg(wrong));
                }
            }
        }
    }
    std::printf("closed: %d letters of %s in %.0f ms\n", solidsSeen, qPrintable(families.join(text(", "))), building);
}

void testShape() {
    TextStyle style;
    style.text = text("HOB8");
    style.family = text("Arial");
    const std::shared_ptr<const TextShape> shape = TextOutlines::of(style);
    const double area = areaOf(*shape);
    TextExtrusion e;
    e.bevel = 0.0F;
    e.depth = 0.5F;
    e.size = 2.0F;
    const Body plain = bodyOf(ExtrudedText::of(*shape, e, true)->front());
    check(std::abs(plain.volume - area * 4.0 * 0.5) < 1e-3 * plain.volume, text("The volume is the area of the letters times their depth."));
    e.bevel = 0.02F;
    const ExtrudedText::Solids bevelled = ExtrudedText::of(*shape, e, true);
    const TextSolid& solid = bevelled->front();
    check(bevelled->size() == 1 && bodyOf(solid).volume < plain.volume && bodyOf(solid).volume > 0.9 * plain.volume, text("The bevel takes a little away."));
    check(std::abs(solid.zones[0]->boundsMax.z - 0.25F) < 1e-6F && std::abs(solid.zones[0]->boundsMin.z + 0.25F) < 1e-6F &&
              std::abs(solid.zones[2]->boundsMax.z - 0.23F) < 1e-6F,
          text("Centred on z = 0, the sides end where the bevel starts."));
    check(std::abs(solid.zones[2]->boundsMax.x - shape->right * 2.0F) < 1e-4F && std::abs(solid.zones[0]->boundsMax.x - (shape->right * 2.0F - 0.02F)) < 1e-3F,
          text("The face is set back by the bevel."));
    for (std::size_t v = 0; v < solid.zones[0]->vertexCount(); ++v) {
        const float u = solid.zones[0]->uvs[v * 2];
        const float w = solid.zones[0]->uvs[v * 2 + 1];
        require(u >= 0.0F && u <= 1.0F && w >= 0.0F && w <= 1.0F, text("The face has the uvs of the whole text."));
    }
    check(ExtrudedText::of(*shape, e, true) == bevelled, text("The same text is built once."));
    check(withTangents(solid.zones[1])->hasTangents(), text("The bevel can wear a normal map."));
    // Nothing to show, and no thickness.
    style.text = text(" \n ");
    check(ExtrudedText::of(*TextOutlines::of(style), e, true)->empty(), text("Spaces have no mesh."));
    e.depth = 0.0F;
    const ExtrudedText::Solids flat = ExtrudedText::of(*shape, e, true);
    check(flat->front().zones[0] && !flat->front().zones[1] && !flat->front().zones[2], text("Without a depth only the face is there."));

    // Spacing, in em.
    const auto widthOf = [](TextStyle s) {
        const auto made = TextOutlines::of(s);
        return made->right - made->left;
    };
    style.text = text("ab cd");
    const float before = widthOf(style);
    style.wordSpacing = 0.5F;
    check(std::abs(widthOf(style) - before - 0.5F) < 2e-3F, text("Word spacing moves words apart."));
    style.wordSpacing = 0.0F;
    style.tracking = 0.1F;
    check(std::abs(widthOf(style) - before - 0.4F) < 2e-3F, text("Character spacing moves letters apart."));
}

void setValue(EffectStack& stack, int node, const char* id, float value) {
    const int index = stack.indexOfNode(node);
    const EffectInstance& instance = stack.instances()[static_cast<std::size_t>(index)];
    std::size_t at = 0;
    for (const EffectParameter& parameter : EffectCatalog::instance().find(instance.effectId)->parameters()) {
        if (parameter.id == QLatin1String(id)) {
            std::vector<float> values = instance.values;
            values[at] = value;
            require(stack.setValues(index, std::move(values)), text(id));
            return;
        }
        at += static_cast<std::size_t>(parameter.floatCount());
    }
    require(false, text(id));
}

SceneEvaluation evaluated(const EffectStack& stack, int frame = 0) {
    EffectContext context = contextOf(QSize(480, 270));
    context.sourceFrame = frame;
    bool complete = false;
    const EffectChain chain = stack.chain(context, &complete);
    require(complete, text("the graph is complete"));
    for (const EffectMediaRequest& request : chain.media()) {
        if (request.scene) {
            static SceneAssetCache assets;
            return evaluateRecipe(*request.scene, assets, {});
        }
    }
    require(false, text("a scene"));
    return {};
}

void testNode() {
    EffectStack stack;
    const int letters = add(stack, "scene3d.text", {{"depth", 0.3F}, {"bevelOwn", 1.0F}, {"bevelMetallic", 1.0F}, {"sidesOwn", 1.0F}, {"sidesRoughness", 0.9F}});
    const int index = stack.indexOfNode(letters);
    stack.setText(index, text("Titel\n3D"));
    const int render = add(stack, "scene3d.render");
    wire(stack, letters, render);
    wire(stack, render, EffectStack::MediaOut);
    const SceneEvaluation still = evaluated(stack);
    require(still.scene->meshes.size() == 3, text("Three draws, however long the text."));
    check(still.scene->materials[1].metallic == 1.0F && still.scene->materials[2].roughness == 0.9F && still.scene->materials[0].metallic == 0.0F,
          text("Front, bevel and sides have materials of their own."));

    // Letters by themselves.
    const auto set = [&](const char* id, float value) { setValue(stack, letters, id, value); };
    set("letterMoveY", 1.0F);
    set("letterMode", 1.0F);
    const auto heights = [&](float phase) {
        set("letterPhase", phase);
        const SceneEvaluation moved = evaluated(stack);
        std::vector<float> result;
        for (std::size_t n = 0; n < moved.scene->nodeCount(); ++n) {
            if (moved.scene->kind[n] == SceneNodeKind::Solid) {
                result.push_back(moved.scene->local[n].at(1, 3));
            }
        }
        require(result.size() == 7, text("One solid per letter."));
        return result;
    };
    const std::vector<float> start = heights(0.0F);
    const std::vector<float> middle = heights(0.5F);
    const std::vector<float> end = heights(1.0F);
    bool ordered = true;
    for (std::size_t i = 0; i < start.size(); ++i) {
        ordered = ordered && start[i] == 1.0F && end[i] == 0.0F && (i == 0 || middle[i] >= middle[i - 1]);
    }
    check(ordered && middle.front() < middle.back(), text("Stagger brings one letter after the other to its place."));
    set("letterMode", 3.0F);
    const std::vector<float> random = heights(0.0F);
    check(random == heights(0.0F) && random != heights(1.0F) && random[0] != random[1], text("Random is the same every time, and moves with its progress."));
    set("letterSeed", 5.0F);
    check(random != heights(0.0F), text("Another seed, other places."));

    // What time costs: a new text of two lines, then an animated one.
    TextStyle style;
    style.text = text("THE QUICK BROWN FOX\nJUMPS OVER A LAZY DOG");
    QElapsedTimer timer;
    timer.start();
    const std::shared_ptr<const TextShape> shape = TextOutlines::of(style);
    const double outlines = static_cast<double>(timer.nsecsElapsed()) / 1e6;
    TextExtrusion e;
    double build = 0.0;
    std::size_t triangles = 0;
    for (int i = 0; i < 10; ++i) {
        e.bevel = 0.02F + 0.001F * static_cast<float>(i);
        timer.start();
        const ExtrudedText::Solids solids = ExtrudedText::of(*shape, e, true);
        build += static_cast<double>(timer.nsecsElapsed()) / 1e7;
        triangles = 0;
        for (const MeshHandle& mesh : solids->front().zones) {
            triangles += mesh->triangleCount();
        }
    }
    set("letterPhase", 0.3F);
    evaluated(stack);
    timer.start();
    for (int i = 0; i < 50; ++i) {
        set("letterPhase", 0.3F + 0.01F * static_cast<float>(i));
        evaluated(stack);
    }
    std::printf("36 letters: outlines %.1f ms, meshes %.2f ms (%zu triangles); a frame of moving letters %.3f ms\n", outlines, build, triangles,
                static_cast<double>(timer.nsecsElapsed()) / 5e7);
}

// The node on the GPU: it covers what its outlines cover, and looks like letters.
void testPicture(std::shared_ptr<VulkanContext> context, const QString& shots) {
    constexpr int Size = 768;
    Stage stage(std::move(context), Size);
    EffectStack stack;
    const int letters = add(stack, "scene3d.text", {{"size", 1.6F}, {"bevelWidth", 0.0F}, {"depth", 0.0F}, {"shading", 1.0F}});
    stack.setText(stack.indexOfNode(letters), text("Rg&"));
    stack.setFont(stack.indexOfNode(letters), text("Times New Roman"));
    const int render = add(stack, "scene3d.render");
    wire(stack, letters, render);
    wire(stack, render, EffectStack::MediaOut);
    const SceneEvaluation flat = evaluated(stack);
    const Shot shot = stage.shoot(*flat.scene);
    double covered = 0.0;
    for (int y = 0; y < Size; ++y) {
        for (int x = 0; x < Size; ++x) {
            covered += static_cast<double>(shot.at(x, y)[3]);
        }
    }
    const double metre = shot.pixelOf({1, 0, 0}).x() - shot.pixelOf({0, 0, 0}).x();
    TextStyle style;
    style.text = text("Rg&");
    style.family = text("Times New Roman");
    const double expected = areaOf(*TextOutlines::of(style)) * 1.6 * 1.6 * metre * metre;
    check(std::abs(covered - expected) < 0.005 * expected, QStringLiteral("%1 pixels of letters, expected %2").arg(covered).arg(expected));

    if (shots.isEmpty()) {
        return;
    }
    for (const auto& [id, value] : {std::pair{"depth", 0.5F}, std::pair{"bevelWidth", 0.04F}, std::pair{"rotateY", 25.0F}, std::pair{"rotateX", 12.0F},
                                    std::pair{"shading", 0.0F}, std::pair{"bevelOwn", 1.0F}, std::pair{"sidesOwn", 1.0F}, std::pair{"color", 0.1F}}) {
        setValue(stack, letters, id, value);
    }
    QImage page(2 * Size, 2 * Size, QImage::Format_RGB32);
    page.fill(QColor(40, 60, 90));
    for (int profile = 0; profile < BevelProfileCount; ++profile) {
        setValue(stack, letters, "bevelProfile", static_cast<float>(profile));
        Scene3D scene = *evaluated(stack).scene;
        SceneLight key;
        key.intensity = 1.5F;
        scene.addLight("key", key, eulerRotation({-35.0F, 30.0F, 0.0F}, RotationOrder::XYZ));
        Render3DOptions options;
        options.ambient = 0.3F;
        QPainter(&page).drawImage(profile % 2 * Size, profile / 2 * Size, stage.shoot(scene, options).layers[0].convertToFormat(QImage::Format_ARGB32));
    }
    page.save(shots + text("/text3d_bevels.png"));
}

} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    testClosed();
    testShape();
    testNode();
    if (std::shared_ptr<VulkanContext> context = VulkanContext::shared(nullptr)) {
        testPicture(std::move(context), qEnvironmentVariable("FX_UI_GRAB"));
    }
    return finish("text3d_tests");
}
