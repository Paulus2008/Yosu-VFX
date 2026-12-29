// Sixteen jobs as they come in, each from the footage over its graph to the finished
// file. `production_workflows_16_tests 3 7` runs those alone; with FX_UI_GRAB set to
// a directory every job leaves three frames there to look at.

#include "Film.h"

#include "backend/RenderCore/Device/VulkanContext.h"

#include <QApplication>
#include <QElapsedTimer>

#include <cstdio>

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QApplication application(argc, argv);
    QString error;
    const std::shared_ptr<VulkanContext> device = VulkanContext::shared(&error); // the viewer of the program holds it
    if (!device) {
        std::printf("production_workflows_16_tests skipped: %s\n", qPrintable(error));
        return 0;
    }
    using namespace production;
    constexpr void (*Jobs[])() = {shatterTitle,     collapsingWall, explosion,    tracer,        godRays,           photorealPlate, projectedPainting, foggyCity,
                                  trackedHologram, greenscreen,    beautyRetouch, screenReplacement, jumpCut, anamorphicLook, hdrGrade,          atmosMix};
    const QStringList chosen = QApplication::arguments().mid(1);
    QElapsedTimer timer;
    timer.start();
    for (int job = 0; job < static_cast<int>(std::size(Jobs)); ++job) {
        if (chosen.isEmpty() || chosen.contains(QString::number(job + 1))) {
            Jobs[job]();
        }
    }
    std::printf("%.1f s, %.0f MB in use\n", static_cast<double>(timer.elapsed()) / 1000.0, privateMb());
    return fxtest::finish("production_workflows_16_tests");
}
