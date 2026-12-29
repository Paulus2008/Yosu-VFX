// The 3D renderer on the GPU: coverage, depth order, unclamped float output,
// CPU/GPU projection agreement, half/float parity, the mesh cache, overlay
// lines and the host frame source (cache + ColorState::Working).
// Exits with 0 and a "skipped" note when no Vulkan device is available.

#include "Support/TestCheck.h"

#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Profiling/PerfProbe.h"
#include "backend/Export/Render/VulkanExportRenderer.h"
#include "backend/RenderCore/Frames/DeviceImageVulkan.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/RenderCore/Scene3D/VulkanSceneRenderer.h"
#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Model/MeshData.h"
#include "backend/Scene3D/Model/Scene3D.h"
#include "backend/Scene3D/Render/SceneFrameData.h"

#include <QGuiApplication>
#include <QImage>

#include <algorithm>
#include <cmath>
#include <cstdio>

using fxtest::check;
using fxtest::require;

namespace {

constexpr int Width = 320;
constexpr int Height = 180;

struct Pixel {
    float r = 0, g = 0, b = 0, a = 0;
};

Pixel pixelAt(const QImage& image, int x, int y) {
    const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
    return {row[x * 4], row[x * 4 + 1], row[x * 4 + 2], row[x * 4 + 3]};
}

QString text(const Pixel& p) { return QStringLiteral("(%1, %2, %3, %4)").arg(p.r).arg(p.g).arg(p.b).arg(p.a); }

SurfaceMaterial unlit(float r, float g, float b, float emission = 0.0F) {
    SurfaceMaterial material;
    material.baseColor[0] = r;
    material.baseColor[1] = g;
    material.baseColor[2] = b;
    material.emission[0] = material.emission[1] = material.emission[2] = emission;
    material.shading = SurfaceShading::Unlit;
    return material;
}

QImage render(VulkanSceneRenderer& renderer, const Scene3D& scene, Render3DOptions::Precision precision,
              bool overlays = false) {
    SceneFrameData data;
    buildFrameData(scene, evaluateWorld(scene), Render3DOptions{}, CameraOptics{}, Width, Height, &data);
    SceneRenderJob job{data};
    job.precision = precision;
    job.overlays = overlays;
    QImage image;
    QString error;
    require(renderer.render(job, SceneLayer::Picture, &image, &error),
            QStringLiteral("render: %1").arg(error));
    require(image.width() == Width && image.height() == Height && image.format() == QImage::Format_RGBA32FPx4,
            "RGBA32F image of the requested size");
    return image;
}

// The picture alone, as the 2D chain gets it.
std::shared_ptr<const DeviceImage> toDevice(VulkanSceneRenderer& renderer, const SceneFrameData& data,
                                            Render3DOptions::Precision precision) {
    SceneRenderJob job{data};
    job.precision = precision;
    SceneLayerImages images;
    QString error;
    require(renderer.renderToDevice(job, &images, &error), QStringLiteral("renderToDevice: %1").arg(error));
    return images[static_cast<std::size_t>(SceneLayer::Picture)];
}

QImage cpuPicture(const std::shared_ptr<const VideoFrameDescriptor>& frame) {
    return frame ? frame->deviceImage->readback() : QImage();
}

// Where the CPU projection puts `point` (pixel centre coordinates).
QPointF projected(const Scene3D& scene, const Vec3& point) {
    SceneFrameData data;
    buildFrameData(scene, evaluateWorld(scene), Render3DOptions{}, CameraOptics{}, Width, Height, &data);
    Mat4 viewProjection;
    std::copy(std::begin(data.camera.viewProjection), std::end(data.camera.viewProjection), viewProjection.m.begin());
    const Vec3 ndc = projectPoint(viewProjection, point);
    return {(ndc.x * 0.5 + 0.5) * Width, (ndc.y * 0.5 + 0.5) * Height};
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    QString error;
    std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error);
    if (!context) {
        std::printf("vulkan_scene_tests skipped: %s\n", qPrintable(error));
        return 0;
    }
    std::unique_ptr<VulkanSceneRenderer> renderer = VulkanSceneRenderer::create(context, &error);
    require(renderer != nullptr, QStringLiteral("renderer: %1").arg(error));

    // 1. Coverage: a red unlit cube at the origin, default camera at z = 5.
    Scene3D single;
    single.addMesh("red", MeshPrimitives::cube(), unlit(1, 0, 0), Mat4::identity());
    const QImage first = render(*renderer, single, Render3DOptions::Precision::Float);
    const Pixel centre = pixelAt(first, Width / 2, Height / 2);
    check(std::fabs(centre.r - 1.0F) < 1e-3F && centre.g < 1e-3F && std::fabs(centre.a - 1.0F) < 1e-3F,
          "the cube covers the centre: " + text(centre));
    const Pixel corner = pixelAt(first, 2, 2);
    check(corner.a == 0.0F && corner.r == 0.0F, "the background stays transparent: " + text(corner));

    // 2. Depth order: green in front of red at the same pixel, drawn second and first.
    for (int order = 0; order < 2; ++order) {
        Scene3D depth;
        if (order == 0) {
            depth.addMesh("far", MeshPrimitives::cube(), unlit(1, 0, 0), translation({0, 0, -2}));
            depth.addMesh("near", MeshPrimitives::cube(), unlit(0, 1, 0), translation({0, 0, 1}));
        } else {
            depth.addMesh("near", MeshPrimitives::cube(), unlit(0, 1, 0), translation({0, 0, 1}));
            depth.addMesh("far", MeshPrimitives::cube(), unlit(1, 0, 0), translation({0, 0, -2}));
        }
        const Pixel p = pixelAt(render(*renderer, depth, Render3DOptions::Precision::Float), Width / 2, Height / 2);
        check(p.g > 0.99F && p.r < 0.01F, QStringLiteral("the nearer cube wins (order %1): ").arg(order) + text(p));
    }

    // 3. Unclamped float output: emission 6 stays 6 (HDR into the working space).
    Scene3D hot;
    hot.addMesh("hot", MeshPrimitives::cube(), unlit(0, 0, 0, 6.0F), Mat4::identity());
    const Pixel hdr = pixelAt(render(*renderer, hot, Render3DOptions::Precision::Float), Width / 2, Height / 2);
    check(std::fabs(hdr.r - 6.0F) < 1e-3F && std::fabs(hdr.b - 6.0F) < 1e-3F, "values above 1 survive: " + text(hdr));

    // 4. GPU raster agrees with the CPU projection; world up is image up.
    Scene3D offset;
    const Vec3 where{1.2F, 0.6F, -1.0F};
    offset.addMesh("small", MeshPrimitives::cube(), unlit(0, 0, 1),
                   translation(where) * scaling({0.2F, 0.2F, 0.2F}));
    const QImage offsetImage = render(*renderer, offset, Render3DOptions::Precision::Float);
    const QPointF expected = projected(offset, where);
    const Pixel atExpected = pixelAt(offsetImage, static_cast<int>(expected.x()), static_cast<int>(expected.y()));
    check(atExpected.b > 0.99F, QStringLiteral("cube lands where the CPU projects it (%1, %2): ")
                                    .arg(expected.x()).arg(expected.y()) + text(atExpected));
    check(expected.y() < Height / 2.0 && expected.x() > Width / 2.0, "up and right in the world are up and right");
    check(pixelAt(offsetImage, Width / 2, Height / 2).a == 0.0F, "the centre is empty");

    // 5. Half vs float: the same picture within half precision (lit shading).
    Scene3D lit;
    SurfaceMaterial grey;
    lit.addMesh("sphere", MeshPrimitives::sphere(), grey, Mat4::identity());
    const QImage half = render(*renderer, lit, Render3DOptions::Precision::Half);
    const QImage full = render(*renderer, lit, Render3DOptions::Precision::Float);
    float maxDifference = 0.0F;
    for (int y = 0; y < Height; y += 3) {
        for (int x = 0; x < Width; x += 3) {
            const Pixel a = pixelAt(half, x, y);
            const Pixel b = pixelAt(full, x, y);
            maxDifference = std::max({maxDifference, std::fabs(a.r - b.r), std::fabs(a.a - b.a)});
        }
    }
    check(maxDifference < 4e-3F, QStringLiteral("half and float agree (max difference %1)").arg(maxDifference));
    const Pixel shaded = pixelAt(full, Width / 2, Height / 2);
    check(shaded.r > 0.8F && shaded.r < 1.1F, "headlight (diffuse, highlight, ambient) shading without lights: " + text(shaded));

    // 6. Mesh cache: the same mesh renders again without an upload.
    const auto uploads = renderer->statistics().meshUploads;
    render(*renderer, lit, Render3DOptions::Precision::Float);
    check(renderer->statistics().meshUploads == uploads, "cached meshes are not uploaded again");
    check(renderer->statistics().cachedMeshes >= 2, "meshes stay cached");

    // 7. Overlay lines: an empty scene with grid/axes shows lines, without none.
    Scene3D empty;
    const QImage withOverlay = render(*renderer, empty, Render3DOptions::Precision::Half, true);
    const QImage withoutOverlay = render(*renderer, empty, Render3DOptions::Precision::Half, false);
    int overlayPixels = 0;
    int plainPixels = 0;
    for (int y = 0; y < Height; ++y) {
        for (int x = 0; x < Width; ++x) {
            overlayPixels += pixelAt(withOverlay, x, y).a > 0.0F ? 1 : 0;
            plainPixels += pixelAt(withoutOverlay, x, y).a > 0.0F ? 1 : 0;
        }
    }
    check(overlayPixels > 100 && plainPixels == 0,
          QStringLiteral("overlay lines drawn only when asked (%1 / %2 pixels)").arg(overlayPixels).arg(plainPixels));

    // 8. Host source: a recipe renders once, then comes from the cache, tagged
    //    as working space (the colour pipeline skips its input stage).
    SceneFrameSource source(nullptr, VulkanContext::Queue::Graphics, context);
    SceneFrameSource::Settings settings;
    settings.renderSize = {Width, Height};
    source.setSettings(settings);
    auto recipe = std::make_shared<SceneRecipe>();
    SceneRecipeNode mesh;
    mesh.op = SceneOp::Mesh;
    mesh.values = defaultValues(sceneParameters(SceneOp::Mesh));
    recipe->add(mesh);
    recipe->render.resolutionScale = 0.5F;
    recipe->finalize();
    EffectMediaRequest request;
    request.media = QStringLiteral("scene3d:test");
    request.scene = recipe;
    const auto frame = source.frame(request);
    require(frame != nullptr, QStringLiteral("scene frame: %1").arg(source.lastError()));
    check(frame->colorState == VideoFrameDescriptor::ColorState::Working, "3D frames are in the working space");
    check(frame->outputSize() == QSize(Width / 2, Height / 2), "Resolution Scale applies");
    const auto again = source.frame(request);
    check(again == frame && source.statistics().renders == 1 && source.statistics().cacheHits == 1,
          "an unchanged recipe comes from the render cache");
    check(source.frame(EffectMediaRequest{}) == nullptr, "non-scene requests yield nothing");

    check(frame->deviceImage && !frame->deviceImage->readback().isNull(),
          "scene frames carry a device image; CPU paths read it back");

    // 8b. Distance layer (Convert to 3D depth test): the same render gives
    //     colour and the camera distance of the meshes (default camera at
    //     z = 5 looking down -Z, the cube's front face between 4 and 5 m).
    {
        auto depthRecipe = std::make_shared<SceneRecipe>(*recipe);
        depthRecipe->finalize();
        EffectMediaRequest colour;
        colour.media = QStringLiteral("scene3d:depth");
        colour.scene = depthRecipe;
        EffectMediaRequest depth = colour;
        depth.sceneLayer = SceneLayer::Depth;
        colour.sceneLayers = depth.sceneLayers = sceneLayerBit(SceneLayer::Picture) | sceneLayerBit(SceneLayer::Depth);
        const std::uint64_t rendersBefore = source.statistics().renders;
        const auto colourFrame = source.frame(colour);
        const QImage distance = cpuPicture(source.frame(depth));
        require(colourFrame && !distance.isNull(), QStringLiteral("distance layer: %1").arg(source.lastError()));
        check(source.statistics().renders == rendersBefore + 1, "colour and distance come from one render");
        const Pixel centre = pixelAt(distance, distance.width() / 2, distance.height() / 2);
        const Pixel corner = pixelAt(distance, 0, 0);
        check(centre.a > 0.99F && centre.r > 4.0F && centre.r < 5.0F && corner.a == 0.0F,
              QStringLiteral("mesh distance %1 m in the centre, none in the corner").arg(centre.r));
    }

    // 8c. Overscan (Render 3D with lens distortion): the render grows by the
    //     factor in pixels and in view, so one metre in the scene covers the
    //     same pixels; the LensDistort pass then fits it into the picture.
    {
        const auto cubeWidth = [&](float overscan, QSize* size) {
            auto scene = std::make_shared<SceneRecipe>();
            SceneRecipeNode cube;
            cube.op = SceneOp::Mesh;
            cube.values = defaultValues(sceneParameters(SceneOp::Mesh));
            const std::int32_t meshRow = scene->add(cube);
            SceneRecipeNode camera;
            camera.op = SceneOp::Camera;
            camera.values = defaultValues(sceneParameters(SceneOp::Camera));
            camera.values[SceneValues::TranslateZ] = 6.0F;
            camera.lens = {-0.1F, 0.0F, 0.0F, 0.0F};
            const std::int32_t cameraRow = scene->add(camera);
            SceneRecipeNode merge;
            merge.op = SceneOp::Merge;
            merge.values = defaultValues(sceneParameters(SceneOp::Merge));
            merge.values[SceneValues::MergeCamera] = 1.0F;
            merge.inputs = {meshRow, cameraRow};
            scene->add(merge);
            scene->overscan = overscan;
            scene->finalize();
            EffectMediaRequest wide;
            wide.media = QStringLiteral("scene3d:overscan%1").arg(overscan);
            wide.scene = scene;
            const QImage picture = cpuPicture(source.frame(wide));
            *size = picture.size();
            int covered = 0;
            for (int x = 0; x < picture.width(); ++x) {
                covered += pixelAt(picture, x, picture.height() / 2).a > 0.5F ? 1 : 0;
            }
            return covered;
        };
        QSize plainSize;
        QSize wideSize;
        const int plain = cubeWidth(1.0F, &plainSize);
        const int wide = cubeWidth(1.25F, &wideSize);
        check(plainSize == QSize(Width, Height) &&
                  wideSize == QSize(static_cast<int>(std::lround(Width * 1.25)), static_cast<int>(std::lround(Height * 1.25))) &&
                  plain > 10 && std::abs(wide - plain) <= 2,
              QStringLiteral("overscan 1.25: %1 x %2 render, the cube keeps its %3 px (%4)")
                  .arg(wideSize.width()).arg(wideSize.height()).arg(plain).arg(wide));
    }

    // 9. Direct GPU handoff: the device image is a media slot of the export
    //    chain without any readback; the result equals the CPU reference.
    {
        Scene3D handoff;
        handoff.addMesh("hot", MeshPrimitives::sphere(), unlit(0.25F, 0.5F, 1.0F, 1.5F), Mat4::identity());
        SceneFrameData data;
        buildFrameData(handoff, evaluateWorld(handoff), Render3DOptions{}, CameraOptics{}, Width, Height, &data);
        const std::shared_ptr<const DeviceImage> picture = toDevice(*renderer, data, Render3DOptions::Precision::Half);
        check(picture->size() == QSize(Width, Height) && picture->bitsPerChannel() == 16 &&
                  DeviceImageVulkan::usableOn(*picture, context->device()),
              "device image of the render size on the shared device");
        auto descriptor = std::make_shared<VideoFrameDescriptor>();
        descriptor->size = picture->size();
        descriptor->pixelLayout = VideoFrameDescriptor::PixelLayout::PackedRgba;
        descriptor->colorState = VideoFrameDescriptor::ColorState::Working;
        descriptor->deviceImage = picture;
        check(descriptor->hasGpuData(), "device-image descriptors count as GPU data");

        auto sceneRecipe = std::make_shared<SceneRecipe>(*recipe);
        EffectChain chain;
        require(chain.appendScene(sceneRecipe, SceneLayer::Picture, nullptr, MediaFit::Fit) && chain.media().size() == 1, "scene slot");
        QImage black(Width, Height, QImage::Format_RGBA32FPx4);
        black.fill(Qt::black);
        ExportComposition composition;
        composition.primary = {nullptr, black};
        composition.composition.primary.effects = chain;
        ExportFrameSource slot;
        slot.video = descriptor;
        slot.workingSpace = true;
        composition.primaryMedia = {slot};

        VulkanExportRenderer exporter;
        ExportRenderSettings exportSettings;
        exportSettings.outputSize = {Width, Height};
        exportSettings.outputBits = 32;
        exportSettings.alpha = true;
        require(exporter.configure(exportSettings, &error), QStringLiteral("export configure: %1").arg(error));
        const auto readbacksBefore = renderer->statistics().readbacks;
        QImage gpu;
        require(exporter.render(composition, &gpu, &error), QStringLiteral("export render: %1").arg(error));
        check(renderer->statistics().readbacks == readbacksBefore, "the GPU export reads the 3D picture in place");

        const QImage cpu = composition.composition.composeReference(black, {}, {picture->readback()});
        const QImage gpuFloat = gpu.convertToFormat(QImage::Format_RGBA32FPx4);
        float maxDifference = 0.0F;
        for (int y = 0; y < Height; ++y) {
            for (int x = 0; x < Width; ++x) {
                const Pixel a = pixelAt(gpuFloat, x, y);
                const Pixel b = pixelAt(cpu, x, y);
                maxDifference = std::max({maxDifference, std::fabs(a.r - b.r), std::fabs(a.g - b.g),
                                          std::fabs(a.b - b.b), std::fabs(a.a - b.a)});
            }
        }
        check(maxDifference < 1e-4F,
              QStringLiteral("GPU handoff equals the CPU reference (max difference %1)").arg(maxDifference));
        const Pixel middle = pixelAt(gpuFloat, Width / 2, Height / 2);
        check(middle.b > 2.4F, "HDR value of the 3D picture survives the export chain: " + text(middle));
    }

    // 10. Released device images are retired, recycled after one idle point
    //     and reused for renders of the same size.
    {
        Scene3D small;
        small.addMesh("cube", MeshPrimitives::cube(), unlit(1, 1, 1), Mat4::identity());
        SceneFrameData data;
        buildFrameData(small, evaluateWorld(small), Render3DOptions{}, CameraOptics{}, Width, Height, &data);
        const auto before = renderer->statistics();
        for (int i = 0; i < 20; ++i) {
            toDevice(*renderer, data, Render3DOptions::Precision::Float);
        } // each picture is released right away
        const auto after = renderer->statistics();
        check(after.idleFlushes > before.idleFlushes && after.reusedImages > before.reusedImages,
              QStringLiteral("retired images are reused (%1 reused, %2 created, %3 idle points)")
                  .arg(after.reusedImages - before.reusedImages)
                  .arg(after.deviceImages - before.deviceImages)
                  .arg(after.idleFlushes - before.idleFlushes));
        check(after.deviceImages - before.deviceImages < 20, "not every render allocates a new image");
    }

    // 11. Viewer preview (beginPreview / finishPreview): one submit straight into the readback buffer,
    //     8-bit sRGB through the half table; the same picture as render()
    //     converted on the CPU (within one step), no result image used.
    {
        Scene3D lit;
        lit.addMesh("grey", MeshPrimitives::cube(), unlit(0.18F, 0.5F, 0.9F), Mat4::identity());
        lit.addMesh("hot", MeshPrimitives::sphere(), unlit(0, 0, 0, 3.0F), translation({1.2F, 0, 0}));
        SceneFrameData data;
        buildFrameData(lit, evaluateWorld(lit), Render3DOptions{}, CameraOptics{}, Width, Height, &data);
        const std::array<float, 4> background{0.1F, 0.105F, 0.115F, 1.0F};
        QImage reference;
        SceneRenderJob job{data};
        job.background = background;
        require(renderer->render(job, SceneLayer::Picture, &reference, &error), error);
        const auto before = renderer->statistics();
        QImage preview;
        require(renderer->beginPreview(job, &error), error);
        require(renderer->finishPreview(&preview, &error), error);
        const auto after = renderer->statistics();
        require(preview.size() == QSize(Width, Height) && preview.format() == QImage::Format_RGB32,
                "the preview is RGB32 of the frame size");
        check(after.previews == before.previews + 1 && after.readbacks == before.readbacks &&
                  after.deviceImages == before.deviceImages,
              "the preview borrows its image from the pool and needs no second readback");
        const auto display = [](float linear) {
            const float v = std::clamp(linear, 0.0F, 1.0F);
            const float encoded = v <= 0.0031308F ? 12.92F * v : 1.055F * std::pow(v, 1.0F / 2.4F) - 0.055F;
            return static_cast<int>(std::lround(encoded * 255.0F));
        };
        int worst = 0;
        for (int y = 0; y < Height; ++y) {
            const auto* row = reinterpret_cast<const QRgb*>(preview.constScanLine(y));
            for (int x = 0; x < Width; ++x) {
                const Pixel p = pixelAt(reference, x, y);
                worst = std::max({worst, std::abs(qRed(row[x]) - display(p.r)), std::abs(qGreen(row[x]) - display(p.g)),
                                  std::abs(qBlue(row[x]) - display(p.b))});
            }
        }
        check(worst <= 1, QStringLiteral("preview matches the converted render (worst %1 steps)").arg(worst));
        const uchar* bits = preview.constBits();
        require(renderer->beginPreview(job, &error) && renderer->finishPreview(&preview, &error),
                error);
        check(preview.constBits() == bits, "the preview image is reused when the size fits");
    }


    // 12. Multisampling: a slanted edge gets intermediate coverage on a
    //     transparent background, colour stays straight (the resolve divides
    //     the premultiplied mean again); the distance is of one point.
    {
        Scene3D edge;
        edge.addMesh("tilted", MeshPrimitives::cube(), unlit(0.25F, 0.5F, 1.0F),
                     axisRotation(2, 20.0F) * scaling({1.5F, 1.5F, 1.5F}));
        SceneFrameData data;
        buildFrameData(edge, evaluateWorld(edge), Render3DOptions{}, CameraOptics{}, Width, Height, &data);
        SceneRenderJob job{data};
        job.precision = Render3DOptions::Precision::Float;
        job.layers = sceneLayerBit(SceneLayer::Picture) | sceneLayerBit(SceneLayer::Depth);
        SceneLayerImages images;
        require(renderer->renderToDevice(job, &images, &error), error);
        const std::shared_ptr<const DeviceImage> picture = images[static_cast<std::size_t>(SceneLayer::Picture)];
        const std::shared_ptr<const DeviceImage> distance = images[static_cast<std::size_t>(SceneLayer::Depth)];
        const QImage color = picture->readback(&error);
        require(!color.isNull(), error);
        const int samples = renderer->statistics().samples;
        int partial = 0;
        float worstStraight = 0.0F;
        for (int y = 0; y < Height; ++y) {
            for (int x = 0; x < Width; ++x) {
                const Pixel p = pixelAt(color, x, y);
                if (p.a > 0.02F && p.a < 0.98F) {
                    ++partial;
                    worstStraight = std::max({worstStraight, std::abs(p.r - 0.25F), std::abs(p.g - 0.5F),
                                              std::abs(p.b - 1.0F)});
                }
            }
        }
        if (samples > 1) {
            check(partial > 20, QStringLiteral("%1x MSAA smooths the edge (%2 partial pixels)").arg(samples).arg(partial));
            check(worstStraight < 1e-3F,
                  QStringLiteral("edge pixels stay straight alpha (worst %1)").arg(worstStraight));
        } else {
            check(partial == 0, "without multisampling the coverage is binary");
        }
        if (distance) {
            const QImage depth = distance->readback(&error);
            require(!depth.isNull(), error);
            const Pixel centre = pixelAt(depth, Width / 2, Height / 2);
            check(centre.a > 0.99F && centre.r > 1.0F && centre.r < 5.0F,
                  QStringLiteral("resolved distance in the centre (%1 m, coverage %2)").arg(centre.r).arg(centre.a));
        }
    }

    // 13. Zero copy: a device render writes straight into the image it
    //     hands out (one image per render, no extra one); the second render
    //     of the same size reuses a released picture.
    {
        Scene3D small;
        small.addMesh("cube", MeshPrimitives::cube(), unlit(1, 0, 0), Mat4::identity());
        SceneFrameData data;
        buildFrameData(small, evaluateWorld(small), Render3DOptions{}, CameraOptics{}, 64, 48, &data);
        const auto before = renderer->statistics();
        const std::shared_ptr<const DeviceImage> picture = toDevice(*renderer, data, Render3DOptions::Precision::Half);
        const auto after = renderer->statistics();
        check(after.deviceImages - before.deviceImages + after.reusedImages - before.reusedImages == 1,
              "one output image per render, no intermediate copy target");
        const QImage pixels = picture->readback(&error);
        check(!pixels.isNull() && pixelAt(pixels, 32, 24).r > 0.99F, "the handed-out image holds the render");
    }

    // 14. Ring slots: a preview begun while another is unfinished replaces
    //     it (the newest view wins), finish without a begin fails cleanly;
    //     GPU timestamps reach the PerfProbe table where offered.
    {
        Scene3D a;
        a.addMesh("red", MeshPrimitives::cube(), unlit(1, 0, 0), Mat4::identity());
        Scene3D b;
        b.addMesh("green", MeshPrimitives::cube(), unlit(0, 1, 0), Mat4::identity());
        SceneFrameData first;
        SceneFrameData second;
        buildFrameData(a, evaluateWorld(a), Render3DOptions{}, CameraOptics{}, Width, Height, &first);
        buildFrameData(b, evaluateWorld(b), Render3DOptions{}, CameraOptics{}, Width, Height, &second);
        perf::reset();
        SceneRenderJob firstJob{first};
        SceneRenderJob secondJob{second};
        firstJob.background = secondJob.background = {0, 0, 0, 1};
        QImage preview;
        require(renderer->beginPreview(firstJob, &error), error);
        require(renderer->beginPreview(secondJob, &error), error);
        require(renderer->finishPreview(&preview, &error), error);
        const QRgb centre = preview.pixel(Width / 2, Height / 2);
        check(qGreen(centre) > 250 && qRed(centre) < 5, "the newest preview wins");
        QString finishError;
        check(!renderer->finishPreview(&preview, &finishError) && !finishError.isEmpty(),
              "finish without a begun preview reports it");
        if (renderer->statistics().gpuTimestamps) {
            check(perf::stats(Probe::GpuPreview).count >= 1, "the preview's GPU time is recorded");
        } else {
            std::printf("no GPU timestamps on this queue: timing check skipped\n");
        }
        check(perf::stats(Probe::PreviewRecord).count == 2 && perf::stats(Probe::PreviewConvert).count >= 1,
              "CPU probes count the preview halves");
    }

    // 15. Primitive shading (the Simplified render type): one sample per
    //     pixel (binary edge coverage) and the view light only: a red scene
    //     light changes the Final render but not the Primitive one, which
    //     shows the base colour times 0.25 + 0.75 n.v.
    {
        SurfaceMaterial grey;
        grey.baseColor[0] = grey.baseColor[1] = grey.baseColor[2] = 0.5F;
        Scene3D lit;
        lit.addMesh("tilted", MeshPrimitives::cube(), grey, axisRotation(2, 20.0F) * scaling({1.5F, 1.5F, 1.5F}));
        SceneLight red;
        red.color[1] = red.color[2] = 0.0F;
        red.intensity = 2.0F;
        lit.addLight("red", red, Mat4::identity());
        const auto renderWith = [&](Render3DOptions::Shading shading) {
            Render3DOptions options;
            options.shading = shading;
            SceneFrameData data;
            buildFrameData(lit, evaluateWorld(lit), options, CameraOptics{}, Width, Height, &data);
            return toDevice(*renderer, data, Render3DOptions::Precision::Float)->readback(&error);
        };
        const QImage final = renderWith(Render3DOptions::Shading::Final);
        const QImage primitive = renderWith(Render3DOptions::Shading::Primitive);
        require(!final.isNull() && !primitive.isNull(), error);
        int partial = 0;
        for (int y = 0; y < Height; ++y) {
            for (int x = 0; x < Width; ++x) {
                const float a = pixelAt(primitive, x, y).a;
                partial += a > 0.02F && a < 0.98F ? 1 : 0;
            }
        }
        const Pixel centre = pixelAt(primitive, Width / 2, Height / 2);
        const Pixel centreFinal = pixelAt(final, Width / 2, Height / 2);
        check(partial == 0, QStringLiteral("primitive shading renders one sample per pixel (%1 partial)").arg(partial));
        check(std::abs(centre.r - centre.g) < 1e-3F && std::abs(centre.g - centre.b) < 1e-3F &&
                  centre.r >= 0.125F - 1e-3F && centre.r <= 0.5F + 1e-3F,
              QStringLiteral("primitive shading ignores the scene light (%1, %2, %3)")
                  .arg(centre.r).arg(centre.g).arg(centre.b));
        check(centreFinal.r > centreFinal.g + 0.05F, "the Final render is lit by the red light");
    }
    std::printf("samples: %d, meshes cached: %zu\n", renderer->statistics().samples, renderer->statistics().cachedMeshes);
    return fxtest::finish("vulkan_scene_tests");
}
