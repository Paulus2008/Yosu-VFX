// Seas, grains and what bends, from the nodes on. With names of parts only those.

#include "xpbd_granular_ocean_parts.h"

#include "Support/TestCheck.h"

#include <QGuiApplication>

using namespace fxtest;

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    QString error;
    const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error);
    require(context != nullptr, error);
    const QStringList wanted = application.arguments().mid(1);
    const auto run = [&](const char* name, auto test) {
        if (wanted.isEmpty() || wanted.contains(QLatin1String(name))) {
            test(context);
        }
    };
    run("ocean", testOcean);
    run("granular", testGranular);
    run("deformers", testDeformers);
    return finish("xpbd_granular_ocean_tests");
}
