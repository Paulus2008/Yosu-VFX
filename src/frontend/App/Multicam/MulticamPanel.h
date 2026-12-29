#pragma once

#include "MulticamGroup.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QElapsedTimer>
#include <QImage>
#include <QWidget>

#include <functional>
#include <memory>
#include <vector>

class PartnerFrameSource;
class QComboBox;
class QPushButton;

// All angles of a group at the time of the playhead, side by side. A click
// cuts to an angle there, also while playing; with Alt the whole clip shows
// it. The group is that of the clip at the playhead, else the one chosen above,
// at a time when most of its angles run.
//
// Each angle has a small decoder of its own, at a quarter of the size where
// the hardware scales. While playing the next picture is asked for when the
// one before is there: a slow angle shows fewer, not none, and holds up no
// other. Nothing is decoded while the panel is hidden.
class MulticamPanel final : public QWidget {
public:
    struct Host {
        struct Media {
            QString file; // to decode, maybe a proxy; empty: only a sound
            qint64 lengthUs = 0; // 0: not known (yet), it may be there
            bool missing = false; // no longer in the project
        };
        std::function<Media(const QString& path)> media;
        std::function<QImage(const QImage&)> colour;            // as the viewer shows it
        std::function<void(int angle, bool wholeClip)> switchTo;
        std::function<void(int angle, int frames)> shift; // of the clip at the playhead
        std::function<void(int group)> place; // on the timeline
        std::function<void(int group)> rename;
        std::function<void(int group)> remove;
    };
    explicit MulticamPanel(Host host, QWidget* parent = nullptr);
    ~MulticamPanel() override;

    void setGroups(const MulticamGroups& groups);
    // More is known about the files, or they are decoded from others (proxies).
    void mediaChanged();
    // The clip at the playhead shows `active` of `group`; group 0: no multicam clip.
    void show(int group, int active, qint64 timeUs, bool playing);
    // The group whose clip is at the playhead; 0: none.
    int shownGroup() const noexcept { return onClip_ ? group_.id : 0; }
    int chosenGroup() const;
    void choose(int group);
    // Pictures there are, of the shown group. Tests.
    int picturesShown() const;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    struct Angle {
        Host::Media media;
        std::unique_ptr<PartnerFrameSource> source; // made with the first request
        qint64 askedMs = 0;
        std::shared_ptr<const VideoFrameDescriptor> frame;
        QImage picture; // of `frame`, as large as its tile
        bool covers = false; // it was recording at the shown time
    };
    void setGroup(const MulticamGroup* group);
    // Without decoders and pictures. A decoder ends its picture first, so they
    // go one by one while the program goes on.
    void retire();
    void request();
    qint64 fullestUs() const;
    bool covers(std::size_t index, qint64 timeUs) const;
    // Why an angle has no picture.
    QString reasonOf(std::size_t index) const;
    void refresh(std::size_t index);
    QRect grid() const;
    QRect tileOf(int index) const;
    int columns() const;
    void showButtons();

    Host host_;
    MulticamGroups groups_;
    MulticamGroup group_; // shown
    std::vector<Angle> angles_;
    QElapsedTimer clock_;
    int active_ = -1;
    bool onClip_ = false;
    bool playing_ = false;
    qint64 timeUs_ = 0;
    QComboBox* choice_ = nullptr;
    QPushButton* place_ = nullptr;
    QPushButton* more_ = nullptr;
    QWidget* shift_ = nullptr;
    QWidget* bar_ = nullptr;
};
