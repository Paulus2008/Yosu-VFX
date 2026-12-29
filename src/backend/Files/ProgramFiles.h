#pragma once

#include <QCoreApplication>
#include <QString>

// Where the files that come with the program lie. Windows and Linux: in folders beside
// the executable; macOS: in Contents/Resources of the bundle.
namespace ProgramFiles {

inline QString folder(const char* name) {
    QString root = QCoreApplication::applicationDirPath() + QLatin1Char('/');
    if (root.endsWith(QLatin1String("/Contents/MacOS/"))) {
        root += QLatin1String("../Resources/"); // a bundle; test programs on macOS are none
    }
    return root + QLatin1String(name) + QLatin1Char('/');
}

// Shaders, the matting network, sounds, default shortcuts.
inline QString resource(const QString& relative) { return folder("resources") + relative; }
// The guide and the list of keys.
inline QString document(const QString& name) { return folder("docs") + name; }
// The licence texts and THIRD_PARTY_NOTICES.html.
inline QString licence(const QString& name) { return folder("licenses") + name; }

} // namespace ProgramFiles
