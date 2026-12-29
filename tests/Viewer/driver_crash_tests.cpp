// A crash of the graphics driver while the program works, as Windows makes it: the device is
// lost for everybody at once. What is counted and told of it; frame memory, uploader and
// renderers on the next device; simulations and traced pictures that go on from RAM and drive;
// an export that ends all the same, or gives up when it was told to; the window: pictures from
// the CPU, the new device, and the warning.

#include "Simulation/SimulationStudio.h"
#include "Support/ExportedClip.h"

#include "App/Export/VideoExport.h"
#include "App/MainWindow.h"
#include "App/Settings/MemorySettings.h"
#include "App/Viewer/ImageViewer.h"
#include "backend/Export/Encode/PartedVideoEncoder.h"
#include "backend/RenderCore/Device/DriverGuard.h"
#include "backend/RenderCore/Device/GpuWatch.h"
#include "backend/RenderCore/Frames/VulkanHostFramePool.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"

#include <QApplication>
#include <QDir>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTest>

#include <atomic>
#include <thread>

using namespace simstudio;

namespace {

// As soon as the driver may be asked again.
std::shared_ptr<VulkanContext> nextDevice() {
    std::shared_ptr<VulkanContext> next;
    QString error;
    require(QTest::qWaitFor([&] { return (next = VulkanContext::shared(&error)) != nullptr; }, 20000), error);
    return next;
}

void testGuard() {
    DriverGuard& guard = DriverGuard::instance();
    check(guard.losses() == 0 && guard.caution() == 0 && guard.careful(50.0, 2.0) == 50.0, "nothing has happened");
    int told = 0;
    const int listener = guard.listen([&told](const DriverGuard::Loss&) { ++told; });
    std::shared_ptr<VulkanContext> context = VulkanContext::shared(nullptr);
    context->noteRefusal();
    context->loseAfter(0);
    context->loseAfter(0);
    check(told == 1 && context->isLost(), "a loss is told once");
    check(guard.last().cause == DriverGuard::Cause::Memory && guard.last().device == context->deviceName(), "memory was refused just before: that is the cause");
    check(DriverGuard::describe(guard.last()).contains(QStringLiteral("memory")), "and it is told so");
    const VkSubmitInfo nothing{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    check(context->submit(VulkanContext::Queue::Graphics, nothing, VK_NULL_HANDLE) == VK_ERROR_DEVICE_LOST, "nothing is given to a lost device");
    QString error;
    check(VulkanContext::shared(&error) == nullptr && !error.isEmpty(), "the driver gets time to come back");
    check(guard.careful(50.0, 2.0) == 25.0 && guard.careful(3.0, 2.0) == 2.0, "work is halved, not below the least");
    const std::shared_ptr<VulkanContext> next = nextDevice();
    check(next != context && !next->isLost(), "there is another device beside the lost one");
    next->loseAfter(2);
    check(next->submit(VulkanContext::Queue::Graphics, nothing, VK_NULL_HANDLE) == VK_SUCCESS && next->submit(VulkanContext::Queue::Graphics, nothing, VK_NULL_HANDLE) == VK_SUCCESS &&
              next->submit(VulkanContext::Queue::Graphics, nothing, VK_NULL_HANDLE) == VK_ERROR_DEVICE_LOST, "it is lost at the submission it was told");
    check(guard.pauseMs() == 2000 && guard.last().cause == DriverGuard::Cause::Unknown, "the second time it waits longer");
    // Somebody waits for work that will never end, and another one sees the loss.
    const std::shared_ptr<VulkanContext> hung = nextDevice();
    VkFence never = VK_NULL_HANDLE;
    const VkFenceCreateInfo unsignalled{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    require(vkCreateFence(hung->device(), &unsignalled, nullptr, &never) == VK_SUCCESS, "a fence");
    std::atomic<int> answer{0};
    std::thread waiting([&] { answer = hung->wait(never); });
    QTest::qWait(2500); // it has asked the device meanwhile, which is well
    check(answer == 0, "a device that works is waited for");
    hung->loseAfter(0);
    check(QTest::qWaitFor([&] { return answer != 0; }, 3000) && answer == VK_ERROR_DEVICE_LOST, "nobody waits for a lost device for ever");
    waiting.join();
    vkDestroyFence(hung->device(), never, nullptr);
    guard.leave(listener);
    guard.forget();
}

void testMemoryAndUploads() {
    QString error;
    std::shared_ptr<VulkanFrameUploader> uploader = VulkanFrameUploader::shared(&error);
    require(uploader != nullptr, error);
    const std::shared_ptr<VulkanHostFramePool> pool = uploader->hostFramePool();
    const std::shared_ptr<FrameBufferBlock> old = pool->allocate(1 << 20);
    old->data[17] = 42;
    std::atomic<int> failures{0};
    const int requester = uploader->registerRequester([&failures](const QString&) { ++failures; });
    QImage picture(64, 64, QImage::Format_RGBA8888);
    picture.fill(Qt::red);
    std::atomic<int> shown{0};
    const auto show = [&](VulkanFrameUploader& to, int by) {
        to.request(by, VideoFrameDescriptor::fromImage(picture), [&shown](const auto& frame) { shown += frame ? 1 : 0; });
    };
    show(*uploader, requester);
    require(QTest::qWaitFor([&] { return shown == 1; }, 5000), "a picture gets there");
    uploader->context()->loseAfter(1);
    for (int i = 0; i < 12; ++i) { // more than it has places
        show(*uploader, requester);
        QTest::qWait(10);
    }
    require(QTest::qWaitFor([&] { return failures > 0; }, 5000), "the uploader says that it cannot go on");
    check(uploader->context()->isLost(), "the device is lost");
    uploader->unregisterRequester(requester);
    nextDevice();
    const std::shared_ptr<VulkanFrameUploader> next = VulkanFrameUploader::shared(&error);
    require(next != nullptr && next != uploader, "another uploader");
    uploader.reset();
    check(next->hostFramePool() == pool, "whoever holds the frame memory keeps it");
    const std::shared_ptr<FrameBufferBlock> fresh = pool->allocate(1 << 20);
    require(fresh != nullptr, "it gives memory of the new device");
    check(pool->bufferFor(fresh.get()) != VK_NULL_HANDLE && pool->bufferFor(old.get()) == VK_NULL_HANDLE, "which the GPU reads in place, the old one is copied");
    check(old->data[17] == 42, "the old memory is still there");
    const int before = shown;
    show(*next, next->registerRequester({}));
    check(QTest::qWaitFor([&] { return shown == before + 1; }, 5000), "pictures get there again");
    DriverGuard::instance().forget();
}

// The same picture as without a crash, and far from all of it simulated again.
void testSimulations() {
    EffectStack stack;
    const int subnet = addNode(stack, "simulation.subnet");
    for (const bool during : {false, true}) {
        const int picture = outputOf(subnet, SimulationOutput::Picture);
        Studio calm(VulkanContext::shared(nullptr));
        const QImage wanted = calm.picture(stack, picture, contextAt(60));
        Studio hit(nullptr);
        hit.picture(stack, picture, contextAt(50));
        VulkanContext::shared(nullptr)->loseAfter(during ? 1 : 0); // in the middle of a picture, or between two
        if (during) {
            EffectStack shown = stack;
            shown.connect(picture, EffectStack::MediaOut);
            const EffectChain chain = shown.chain(contextAt(55));
            QString missing;
            hit.frames->frame(chain.media()[0], {}, &missing);
            check(!missing.isEmpty(), "a picture the crash took is not passed off as whole");
        }
        nextDevice();
        const QImage made = hit.picture(stack, picture, contextAt(60));
        const std::uint64_t again = hit.frames->statistics().simulationSteps;
        check(mostOf(made, 3) > 0.0F && sameBits(made, wanted), "the picture after the crash is the same");
        check(again > 0 && again <= 24, QStringLiteral("it went on from a kept state: %1 steps, not 60").arg(again));
        DriverGuard::instance().forget();
    }
}

// Particles with a light and a camera, their paths traced.
EffectStack tracedScene(int* render) {
    EffectStack stack;
    const int subnet = addNode(stack, "simulation.subnet");
    const int light = addNode(stack, "scene3d.light");
    set(stack, light, SceneValues::RotateX, -40.0F);
    const int camera = addNode(stack, "scene3d.camera");
    set(stack, camera, SceneValues::TranslateY, 1.0F);
    set(stack, camera, SceneValues::TranslateZ, 5.0F);
    int last = subnet;
    for (const int part : {light, camera}) {
        const int merge = addNode(stack, "scene3d.merge");
        require(stack.connect(last, merge) && stack.connect(part, merge, EffectPorts::Second), "a scene of all");
        last = merge;
    }
    *render = addNode(stack, "scene3d.render");
    require(stack.connect(last, *render), "a picture of it");
    set(stack, *render, SceneValues::RenderEngine, 1.0F);
    set(stack, *render, SceneValues::RenderEngine + 1, 32.0F);
    return stack;
}

// The path tracer has a thread of its own: lost at each of its submissions it must say so and
// make the same picture afterwards.
void testTraced() {
    int render = 0;
    const EffectStack stack = tracedScene(&render);
    Studio calm(VulkanContext::shared(nullptr));
    const QImage wanted = calm.picture(stack, render, contextAt(20));
    check(mostOf(wanted, 3) > 0.0F, "something is seen");
    for (const int submissions : {1, 2, 4, 8}) {
        Studio hit(nullptr);
        hit.picture(stack, render, contextAt(15));
        const std::shared_ptr<VulkanContext> device = VulkanContext::shared(nullptr);
        device->loseAfter(submissions);
        EffectStack shown = stack;
        shown.connect(render, EffectStack::MediaOut);
        const EffectChain chain = shown.chain(contextAt(20));
        QString missing;
        const auto frame = hit.frames->frame(chain.media()[0], {}, &missing);
        check(!device->isLost() || !missing.isEmpty() || frame, "a traced picture the crash took is not passed off as whole");
        device->loseAfter(0); // if it was done with fewer
        nextDevice();
        check(sameBits(hit.picture(stack, render, contextAt(20)), wanted), QStringLiteral("traced again after submission %1 it is the same").arg(submissions));
        DriverGuard::instance().forget();
    }
}

struct Ran {
    ExportPipeline::Result result;
    int restarts = 0;
    int tries = 0;
    bool gaveUp = false;
    qint64 resumed = 0;
};
// `crashes`: how often the driver goes down, each time `later` pictures on.
Ran run(VideoExportRequest request, const QString& path, int crashes, int later = 60) {
    std::atomic<bool> finished{false};
    const auto pipeline = makeVideoExport(std::move(request), path, {[](const QString& text) { std::printf("  %s\n", qPrintable(text)); }, [&finished] { finished = true; }});
    pipeline->start();
    std::weak_ptr<VulkanContext> hit;
    int done = 0;
    require(QTest::qWaitFor([&] {
        if (!finished && done < crashes && pipeline->restarts() == done && pipeline->encodedFrames() > pipeline->resumedFrames() + later) {
            if (const std::shared_ptr<VulkanContext> now = VulkanContext::shared(nullptr); now && now != hit.lock()) {
                hit = now;
                now->loseAfter(1);
                ++done;
            }
        }
        return finished.load();
    }, 100000), "The export does not end.");
    return {pipeline->result(), pipeline->restarts(), pipeline->tries(), pipeline->gaveUp(), pipeline->resumedFrames()};
}

void testExport(const QTemporaryDir& directory) {
    const QString clip = directory.filePath(QStringLiteral("clip.mp4"));
    require(writeCodedClip(clip, ExportCodec::H264), "a clip");
    constexpr int Clips = 6;
    std::vector<TimelineClip> clips;
    for (int i = 0; i < Clips; ++i) {
        clips.push_back(videoClip(i + 1, clip, i * CodedClipFrames, CodedClipFrames, 0, CodedClipFrames));
    }
    VideoExportRequest request = requestFor(clips, Clips * CodedClipFrames, ExportCodec::ProRes422HQ, 10, QSize(1920, 1080));
    request.identity = "driver";
    request.parts = 24;
    const auto whole = [&](const QString& path) {
        const std::vector<int> shown = indicesOf(path, Clips * CodedClipFrames);
        bool same = shown.size() == static_cast<std::size_t>(Clips * CodedClipFrames);
        for (std::size_t i = 0; same && i < shown.size(); ++i) {
            same = shown[i] == static_cast<int>(i) % CodedClipFrames;
        }
        return same;
    };
    const QString once = directory.filePath(QStringLiteral("once.mov"));
    const Ran ran = run(request, once, 1);
    check(ran.result.succeeded && ran.restarts >= 1 && ran.resumed > 0 && whole(once), QStringLiteral("a crash in the middle: %1 restarts, %2").arg(ran.restarts).arg(ran.result.error));
    DriverGuard::instance().forget();

    request.mostTries = 1;
    const QString given = directory.filePath(QStringLiteral("given.mov"));
    const Ran up = run(request, given, 1);
    check(!up.result.succeeded && up.gaveUp && up.tries == 1 && up.restarts == 0 && !QFile::exists(given), "it tries no more often than it was told");
    check(up.result.error.contains(QStringLiteral("crashed")) && QDir(PartedVideoEncoder::directoryOf(given)).exists(), QStringLiteral("says why and keeps the parts: ") + up.result.error);
    DriverGuard::instance().forget();
    nextDevice();
    const Ran on = run(request, given, 0);
    check(on.result.succeeded && on.resumed > 0 && whole(given), "and goes on when it is started again");
    DriverGuard::instance().forget();
}

// The same with a simulation whose paths are traced, as a film has them.
void testTracedExport(const QTemporaryDir& directory) {
    const QString still = directory.filePath(QStringLiteral("still.png"));
    QImage picture(320, 180, QImage::Format_RGB32);
    picture.fill(Qt::black);
    require(picture.save(still), "a still picture");
    int render = 0;
    EffectStack stack = tracedScene(&render);
    require(stack.connect(render, EffectStack::MediaOut), "it is what the clip shows");
    constexpr int Frames = 48;
    VideoExportRequest request = requestFor({}, Frames, ExportCodec::ProRes422HQ, 10, QSize(320, 180));
    request.timeline.clear();
    request.stillMedia.insert(still, picture);
    const int clip = request.timeline.addClip(still.toStdString(), request.timeline.tracks().front().id, 0, Frames);
    request.timeline.setClipEffects(clip, std::make_shared<const EffectStack>(stack));
    request.timelineSize = QSize(320, 180);
    request.identity = "traced";
    request.parts = 12;
    const Ran ran = run(request, directory.filePath(QStringLiteral("traced.mov")), 1, 8);
    check(ran.result.succeeded && ran.restarts >= 1 && ran.resumed > 0, QStringLiteral("traced, a crash in the middle: %1 restarts, %2").arg(ran.restarts).arg(ran.result.error));
    DriverGuard::instance().forget();
    nextDevice();
}

void testWindow() {
    QSettings settings;
    MemorySettings memory;
    memory.mostTries = 2;
    memory.save(settings);
    nextDevice();
    MainWindow window;
    window.resize(1200, 800);
    window.show();
    QTest::qWait(300);
    const auto warning = [&] { return window.findChild<QMessageBox*>(QStringLiteral("driverGaveUp")); };
    VulkanContext::shared(nullptr)->loseAfter(0);
    require(QTest::qWaitFor([&] { return window.frameUploader() && !window.frameUploader()->context()->isLost(); }, 10000), "the window takes the new device");
    check(!warning(), "one crash is no reason to warn");
    window.frameUploader()->context()->loseAfter(0);
    require(QTest::qWaitFor([&] { return warning() != nullptr; }, 5000), "after the number that is set it warns");
    check(warning()->informativeText().contains(QStringLiteral("crashed")), "with the cause");
    QTest::qWait(2500);
    check(window.frameUploader()->context()->isLost(), "and stops trying");
    QPushButton* again = nullptr;
    for (QAbstractButton* button : warning()->buttons()) {
        again = warning()->buttonRole(button) == QMessageBox::AcceptRole ? qobject_cast<QPushButton*>(button) : again;
    }
    require(again != nullptr, "there is a button");
    again->click();
    check(QTest::qWaitFor([&] { return !window.frameUploader()->context()->isLost(); }, 10000), "until the user says so");
    DriverGuard::instance().forget();
}

} // namespace

// A piece of work that takes long is told while it runs, once, and so is its end.
void testStall() {
    std::vector<QString> told;
    std::mutex mutex;
    const int listener = GpuWatch::instance().listen([&](const std::optional<GpuWatch::Stall>& stall) {
        const std::lock_guard<std::mutex> lock(mutex);
        told.push_back(stall ? GpuWatch::describe(*stall) : QString());
    });
    const std::shared_ptr<VulkanContext> context = nextDevice();
    const VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    check(vkCreateFence(context->device(), &info, nullptr, &fence) == VK_SUCCESS, "a fence");
    std::thread ends([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(GpuWatch::StallSeconds * 1000.0) + 1500));
        const VkSubmitInfo nothing{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        context->submit(VulkanContext::Queue::Graphics, nothing, fence);
    });
    check(context->wait(fence) == VK_SUCCESS, "the work ends");
    ends.join();
    vkDestroyFence(context->device(), fence, nullptr);
    check(told.size() == 2 && !told.front().isEmpty() && told.back().isEmpty(), QStringLiteral("told once that it is stuck and once that it goes on, not %1 times").arg(told.size()));
    // Two at once: the GPU goes on with the last of them.
    GpuWatch::instance().stalled({12.0, true});
    GpuWatch::instance().stalled({12.0, false});
    GpuWatch::instance().wentOn();
    check(told.size() == 4 && told[2].contains(QStringLiteral("memory")), "a full memory is named");
    GpuWatch::instance().wentOn();
    GpuWatch::instance().leave(listener);
    GpuWatch::instance().stalled({12.0, true});
    GpuWatch::instance().wentOn();
    check(told.size() == 5 && told.back().isEmpty(), "and nobody hears it who has left");
}

int main(int argc, char** argv) {
    QTemporaryDir directory;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("YosuTests"));
    QCoreApplication::setApplicationName(QStringLiteral("driver_crash_tests"));
    QString error;
    if (!VulkanContext::shared(&error)) {
        std::printf("no Vulkan device, skipped: %s\n", qPrintable(error));
        return finish("driver_crash_tests");
    }
    // One argument: that part alone.
    const QString only = app.arguments().value(1);
    const auto part = [&only](const char* name, const auto& test) {
        if (only.isEmpty() || only == QLatin1String(name)) {
            std::printf("== %s\n", name);
            nextDevice();
            test();
        }
    };
    part("guard", testGuard);
    part("stall", testStall);
    part("memory", testMemoryAndUploads);
    part("simulations", testSimulations);
    part("traced", testTraced);
    part("export", [&] { testExport(directory); });
    part("traced-export", [&] { testTracedExport(directory); });
    part("window", testWindow);
    return finish("driver_crash_tests");
}
