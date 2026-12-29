#include "GradeLooks.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

QString GradeLooks::defaultPath() {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
           QStringLiteral("/grade-looks.json");
}

GradeLooks GradeLooks::load(const QString& path) {
    GradeLooks result;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return result;
    }
    const QJsonArray looks = QJsonDocument::fromJson(file.readAll()).object()
                                 .value(QStringLiteral("looks")).toArray();
    for (const QJsonValue& value : looks) {
        const QJsonObject object = value.toObject();
        const QString name = object.value(QStringLiteral("name")).toString().trimmed();
        if (name.isEmpty()) {
            continue;
        }
        result.insert(name, ColorGrade::fromJson(object));
    }
    return result;
}

bool GradeLooks::save(const QString& path, QString* error) const {
    QJsonArray looks;
    for (const Look& look : looks_) {
        QJsonObject object = look.grade.toJson();
        object.insert(QStringLiteral("name"), look.name);
        looks.append(object);
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(QJsonDocument(QJsonObject{{QStringLiteral("looks"), looks}}).toJson()) < 0 ||
        !file.commit()) {
        if (error) {
            *error = file.errorString();
        }
        return false;
    }
    return true;
}

QStringList GradeLooks::names() const {
    QStringList result;
    for (const Look& look : looks_) {
        result.append(look.name);
    }
    return result;
}

const ColorGrade* GradeLooks::find(const QString& name) const {
    for (const Look& look : looks_) {
        if (look.name == name) {
            return &look.grade;
        }
    }
    return nullptr;
}

void GradeLooks::insert(const QString& name, ColorGrade grade) {
    remove(name);
    grade.enabled = true;
    for (GradeStage& stage : grade.stages) {
        stage.window.tracker = 0;
    }
    const auto position = std::find_if(looks_.begin(), looks_.end(), [&](const Look& look) {
        return QString::compare(look.name, name, Qt::CaseInsensitive) > 0;
    });
    looks_.insert(position, {name, std::move(grade)});
}

void GradeLooks::remove(const QString& name) {
    looks_.erase(std::remove_if(looks_.begin(), looks_.end(),
                                [&](const Look& look) { return look.name == name; }),
                 looks_.end());
}
