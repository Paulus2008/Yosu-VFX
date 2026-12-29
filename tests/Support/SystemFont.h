#pragma once

// The offscreen platform knows no fonts: widget tests bring the one the user
// sees (Segoe UI, regular and bold) and measure with it.

#include <QApplication>
#include <QDir>
#include <QFont>
#include <QFontDatabase>

#include <cstdio>

namespace fxtest {

inline void useSystemFont() {
    const QString file = QDir(qEnvironmentVariable("WINDIR", "C:/Windows")).filePath(QStringLiteral("Fonts/segoeui.ttf"));
    const int id = QFontDatabase::addApplicationFont(file);
    const QStringList families = QFontDatabase::applicationFontFamilies(id);
    if (families.isEmpty()) {
        std::printf("no Segoe UI here: the platform's own font is measured\n");
        return;
    }
    QFontDatabase::addApplicationFont(QString(file).replace(QStringLiteral("segoeui"), QStringLiteral("segoeuib")));
    QApplication::setFont(QFont(families.front(), 9));
}

} // namespace fxtest
