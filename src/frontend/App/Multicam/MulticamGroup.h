#pragma once

#include <QHash>
#include <QJsonArray>
#include <QString>

#include <memory>
#include <optional>
#include <vector>

// Several recordings of one event, laid on one time: the time of the group
// begins with the first of them. A clip that shows an angle knows the group by
// its id (MulticamRef). Groups belong to the project, so every timeline can
// cut them.
struct MulticamAngle {
    QString path;
    qint64 offsetUs = 0; // group time of its first frame; below 0 after shift()

    bool operator==(const MulticamAngle& o) const { return path == o.path && offsetUs == o.offsetUs; }
};

struct MulticamGroup {
    static constexpr int MaximumAngles = 16;

    int id = 0; // from 1, never used again in a project
    QString name;
    std::vector<MulticamAngle> angles; // each file once
    int sound = 0; // the angle that is heard

    int angleOf(const QString& path) const noexcept; // -1: none
    bool operator==(const MulticamGroup& o) const { return id == o.id && name == o.name && angles == o.angles && sound == o.sound; }
};

// Changed as a whole: a snapshot for the autosave shares what is there.
class MulticamGroups final {
public:
    const std::vector<MulticamGroup>& all() const noexcept { return groups_; }
    const MulticamGroup* find(int id) const noexcept;
    // The newest one with an angle of this file; null: none.
    const MulticamGroup* holding(const QString& path) const noexcept;
    // Gives it an id and its times a common beginning at 0.
    int add(MulticamGroup group);
    bool remove(int id);
    bool rename(int id, const QString& name);
    // The angle was recorded this much later than was thought.
    bool shift(int id, int angle, qint64 byUs);
    // Media under another name; two angles of the same file become one.
    bool replaceMedia(const QHash<QString, QString>& names);

    QJsonArray toJson() const;
    // Damaged groups are left out.
    static MulticamGroups fromJson(const QJsonArray& array);

private:
    std::vector<MulticamGroup> groups_;
    int nextId_ = 1;
};
