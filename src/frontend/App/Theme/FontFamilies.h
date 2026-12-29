#pragma once

#include <QFontDatabase>
#include <QStringList>

#include <algorithm>

// The font families a user can choose from. Read once: asking the system takes long.
inline const QStringList& fontFamilies() {
    static const QStringList families = [] {
        QStringList all = QFontDatabase::families();
        all.erase(std::remove_if(all.begin(), all.end(), [](const QString& family) { return QFontDatabase::isPrivateFamily(family); }),
                  all.end());
        return all;
    }();
    return families;
}
