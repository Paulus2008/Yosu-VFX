// The Color page's grading and what a broadcast delivery needs: scopes, legalizer,
// timecode, subtitles, checks before the export.

#include "Suites.h"

#include "App/Theme/AppTheme.h"
#include "Support/TestCheck.h"

#include <QApplication>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <cstdio>
#include <cstring>

// Without arguments everything; or parts: grading, panel, signal, captions, delivery.
int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    AppTheme::apply(application);
    QTemporaryDir directory;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    struct Part {
        const char* name;
        void (*run)();
    };
    for (const Part& part : {Part{"grading", colortests::testGrading}, Part{"panel", colortests::testGradePanel},
                             Part{"signal", colortests::testSignal}, Part{"captions", colortests::testCaptions},
                             Part{"delivery", colortests::testDelivery}}) {
        bool wanted = argc < 2;
        for (int index = 1; index < argc; ++index) {
            wanted = wanted || std::strcmp(argv[index], part.name) == 0;
        }
        if (wanted) {
            part.run();
        }
    }
    return fxtest::finish("broadcast_color_tests");
}
