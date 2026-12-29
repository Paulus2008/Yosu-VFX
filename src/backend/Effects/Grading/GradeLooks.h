#pragma once

#include "ColorGrade.h"

#include <QString>
#include <QStringList>

#include <vector>

// Saved looks of the Color page: named grades the user applies to other clips,
// all stages with their curves, tables, keys and windows, but not the trackers of the
// clip they come from. Stored per user as one JSON file
// ({"looks": [{"name": ..., "stages": [...]}]}), independent of projects.
class GradeLooks final {
public:
    struct Look {
        QString name;
        ColorGrade grade;
    };

    // <AppDataLocation>/grade-looks.json.
    static QString defaultPath();

    // Empty when the file is missing or unreadable.
    static GradeLooks load(const QString& path);
    bool save(const QString& path, QString* error = nullptr) const;

    // Sorted by name (case-insensitive).
    QStringList names() const;
    const ColorGrade* find(const QString& name) const;
    // Replaces a look with the same name.
    void insert(const QString& name, ColorGrade grade);
    void remove(const QString& name);
    bool isEmpty() const noexcept { return looks_.empty(); }

private:
    std::vector<Look> looks_;
};
