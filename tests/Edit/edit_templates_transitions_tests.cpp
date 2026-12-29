// What the Edit page offers ready made: transitions, motion templates and
// animated titles.

#include "Suites.h"

#include "App/Theme/AppTheme.h"
#include "Support/TestCheck.h"

#include <QApplication>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <cstdio>
#include <cstring>

// Without arguments everything; or parts: transitions, templates, pixels, file.
int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    AppTheme::apply(application);
    QTemporaryDir directory;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    const auto wanted = [&](const char* part) {
        bool found = argc < 2;
        for (int index = 1; index < argc; ++index) {
            found = found || std::strcmp(argv[index], part) == 0;
        }
        return found;
    };
    if (wanted("transitions")) {
        edittests::testTransitions();
    }
    if (wanted("templates")) {
        edittests::testTemplates();
    }
    if (wanted("pixels")) {
        edittests::testTemplatePixels();
    }
    if (wanted("file")) {
        edittests::testTemplateFile();
    }
    return fxtest::finish("edit_templates_transitions_tests");
}
