#include "MulticamGroup.h"

#include <QJsonObject>

#include <algorithm>
#include <cmath>

int MulticamGroup::angleOf(const QString& path) const noexcept {
    const auto found = std::find_if(angles.begin(), angles.end(), [&path](const MulticamAngle& angle) { return angle.path == path; });
    return found == angles.end() ? -1 : static_cast<int>(found - angles.begin());
}

const MulticamGroup* MulticamGroups::find(int id) const noexcept {
    const auto found = std::find_if(groups_.begin(), groups_.end(), [id](const MulticamGroup& group) { return group.id == id; });
    return found == groups_.end() ? nullptr : &*found;
}

const MulticamGroup* MulticamGroups::holding(const QString& path) const noexcept {
    const auto found = std::find_if(groups_.rbegin(), groups_.rend(), [&path](const MulticamGroup& group) { return group.angleOf(path) >= 0; });
    return found == groups_.rend() ? nullptr : &*found;
}

int MulticamGroups::add(MulticamGroup group) {
    if (group.angles.empty()) {
        return 0;
    }
    const qint64 first = std::min_element(group.angles.begin(), group.angles.end(), [](const MulticamAngle& a, const MulticamAngle& b) {
                             return a.offsetUs < b.offsetUs;
                         })->offsetUs;
    for (MulticamAngle& angle : group.angles) {
        angle.offsetUs -= first;
    }
    group.sound = std::clamp(group.sound, 0, static_cast<int>(group.angles.size()) - 1);
    group.id = nextId_++;
    groups_.push_back(std::move(group));
    return groups_.back().id;
}

bool MulticamGroups::remove(int id) {
    const auto gone = std::remove_if(groups_.begin(), groups_.end(), [id](const MulticamGroup& group) { return group.id == id; });
    const bool any = gone != groups_.end();
    groups_.erase(gone, groups_.end());
    return any;
}

bool MulticamGroups::rename(int id, const QString& name) {
    for (MulticamGroup& group : groups_) {
        if (group.id == id && !name.trimmed().isEmpty() && group.name != name.trimmed()) {
            group.name = name.trimmed();
            return true;
        }
    }
    return false;
}

bool MulticamGroups::shift(int id, int angle, qint64 byUs) {
    for (MulticamGroup& group : groups_) {
        if (group.id == id && angle >= 0 && angle < static_cast<int>(group.angles.size()) && byUs != 0) {
            group.angles[static_cast<std::size_t>(angle)].offsetUs += byUs;
            return true;
        }
    }
    return false;
}

bool MulticamGroups::replaceMedia(const QHash<QString, QString>& names) {
    bool any = false;
    for (MulticamGroup& group : groups_) {
        for (std::size_t index = 0; index < group.angles.size();) {
            const auto name = names.constFind(group.angles[index].path);
            if (name == names.cend()) {
                ++index;
                continue;
            }
            any = true;
            if (group.angleOf(*name) >= 0 && group.angles.size() > 1) {
                group.angles.erase(group.angles.begin() + static_cast<std::ptrdiff_t>(index));
                group.sound -= group.sound > static_cast<int>(index) ? 1 : 0;
                group.sound = std::min(group.sound, static_cast<int>(group.angles.size()) - 1);
            } else {
                group.angles[index++].path = *name;
            }
        }
    }
    return any;
}

QJsonArray MulticamGroups::toJson() const {
    QJsonArray array;
    for (const MulticamGroup& group : groups_) {
        QJsonArray angles;
        for (const MulticamAngle& angle : group.angles) {
            angles.append(QJsonObject{{QStringLiteral("path"), angle.path}, {QStringLiteral("offsetUs"), static_cast<double>(angle.offsetUs)}});
        }
        array.append(QJsonObject{{QStringLiteral("id"), group.id}, {QStringLiteral("name"), group.name}, {QStringLiteral("sound"), group.sound},
                                 {QStringLiteral("angles"), angles}});
    }
    return array;
}

MulticamGroups MulticamGroups::fromJson(const QJsonArray& array) {
    MulticamGroups result;
    for (const QJsonValue& value : array) {
        const QJsonObject object = value.toObject();
        MulticamGroup group;
        group.id = object.value(QStringLiteral("id")).toInt();
        group.name = object.value(QStringLiteral("name")).toString();
        for (const QJsonValue& each : object.value(QStringLiteral("angles")).toArray()) {
            const QString path = each.toObject().value(QStringLiteral("path")).toString();
            const double offset = each.toObject().value(QStringLiteral("offsetUs")).toDouble(1.0e15);
            if (!path.isEmpty() && std::abs(offset) < 1.0e15 && group.angleOf(path) < 0 &&
                static_cast<int>(group.angles.size()) < MulticamGroup::MaximumAngles) {
                group.angles.push_back({path, static_cast<qint64>(offset)});
            }
        }
        if (group.id <= 0 || group.angles.empty() || result.find(group.id)) {
            continue;
        }
        group.sound = std::clamp(object.value(QStringLiteral("sound")).toInt(), 0, static_cast<int>(group.angles.size()) - 1);
        result.nextId_ = std::max(result.nextId_, group.id + 1);
        result.groups_.push_back(std::move(group));
    }
    return result;
}
