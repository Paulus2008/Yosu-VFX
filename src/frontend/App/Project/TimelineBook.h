#pragma once

#include "App/Project/ProjectSnapshot.h"
#include "App/Timeline/TimelineHistory.h"

#include <QHash>
#include <QPoint>
#include <QString>
#include <QStringList>

#include <memory>
#include <optional>
#include <vector>

// The timelines of a project in their order. One is open: it lives in the
// TimelineWidget and here is only its name. The others are parked: their
// clips, their undo history and where they were looked at. GUI thread.
class TimelineBook final {
public:
    // All parked histories together; those not opened for longest go first.
    static constexpr std::size_t MaximumHistoryBytes = TimelineHistory::MaximumBytes;

    struct Parked {
        std::shared_ptr<const TimelineRecord> record; // null: the open one
        std::optional<TimelineHistory> history;       // none: undo starts anew
        double zoom = 0.0; // 0: all of it is shown
        QPoint scroll;
    };

    // One timeline, open.
    TimelineBook() { reset({}, 0); }
    // The timelines of a project; empty names get one.
    void reset(std::vector<ProjectSnapshot::Timeline> timelines, int open);

    int count() const noexcept { return static_cast<int>(pages_.size()); }
    int open() const noexcept { return open_; }
    const QString& name(int index) const { return pages_[static_cast<std::size_t>(index)].name; }
    QStringList names() const;
    // `wish`, or "wish 2" if there is one of that name.
    QString freeName(const QString& wish) const;
    void rename(int index, const QString& name);
    void move(int from, int to);
    // Parks a timeline behind `index`; its place is index + 1.
    void insert(int index, const QString& name, std::shared_ptr<const TimelineRecord> record);
    bool remove(int index); // not the open one
    // Opening another one: take() hands it out, then open() parks what was
    // open until now.
    Parked take(int index);
    void open(int index, Parked previous);

    // Media under another name, or gone, in the parked timelines.
    bool replaceMedia(const QHash<QString, QString>& names);
    void removeMedia(const QString& path);
    // TimelineModel::shiftAngle() in them.
    void shiftAngle(int group, const QString& path, qint64 byUs);
    bool shows(const QString& path) const;
    // The parked record of `index`; null: it is open.
    const std::shared_ptr<const TimelineRecord>& record(int index) const { return pages_[static_cast<std::size_t>(index)].parked.record; }
    std::size_t historyBytes() const noexcept;

private:
    struct Page {
        QString name;
        Parked parked;
        std::uint64_t used = 0; // when it was open last
    };
    void boundHistories();

    std::vector<Page> pages_;
    int open_ = 0;
    std::uint64_t clock_ = 0;
};
