// What comes from outside into the node graph: Cryptomatte ids of renderers, OpenFX
// plugins, Python scripts.

#include "ExtensionSuites.h"

#include "../Support/TestCheck.h"
#include "backend/OpenFx/OfxLibrary.h"

#include <QApplication>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <cstdio>
#include <cstring>

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (const std::optional<int> code = OfxLibrary::readIfAsked(argc, argv)) {
        return *code;
    }
    // Nothing of the user is read or written.
    QStandardPaths::setTestModeEnabled(true);
    const QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QApplication application(argc, argv);
    // A part alone: its name as the argument.
    const auto wanted = [&](const char* part) { return argc < 2 || std::strcmp(argv[1], part) == 0; };
    if (wanted("cryptomatte")) extensiontests::testCryptomatte();
    if (wanted("openfx")) extensiontests::testOpenFx();
    if (wanted("python")) extensiontests::testPython();
    return fxtest::finish("ofx_cryptomatte_python_tests");
}
