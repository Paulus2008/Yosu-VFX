#pragma once

#include "TimelineExchange.h"
#include "backend/Concurrency/BackgroundTask.h"

#include <QDialog>
#include <QTimer>

#include <memory>

class ConformModel;
class PictureStrip;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QTableView;

// A cut of another program and the originals it means. Reading the list,
// probing the files and comparing pictures run beside the window. Shows every
// clip with what was found; where several files fit equally well, one is
// chosen here. A finished film as reference shows whether each is right.
class ConformDialog final : public QDialog {
public:
    struct Request {
        QString list;             // the file of the other program
        QStringList media;        // of the Media Bin
        TimelineSettings settings; // for what the list does not say
        bool askAlways = true;     // false: accepted by itself if nothing is open
    };
    explicit ConformDialog(Request request, QWidget* parent = nullptr);
    ~ConformDialog() override;

    // After accept.
    const ExchangeTimeline& timeline() const noexcept;
    // Per clip; without a path: offline.
    std::vector<MediaMatcher::Original> chosen() const;

    // The buttons, without their file dialogs.
    void addFolder(const QString& folder);
    void setReference(const QString& path);
    void choose(int original); // for the selected clips; -1: offline
    bool isBusy() const noexcept { return loading_.isRunning() || comparing_.isRunning(); }

private:
    struct Loaded {
        std::shared_ptr<ExchangeTimeline> timeline; // null: as before
        std::shared_ptr<std::vector<MediaMatcher::Original>> originals;
        std::vector<MediaMatcher::Match> matches;
        QString error;
    };
    struct Pictures {
        QImage shown[4]; // first and last of the original, then of the reference
        double likeness = -1.0;
    };
    struct Comparison {
        ExchangeClip clip;
        FrameRate rate;
        std::int64_t start = 0; // of the timeline
        std::optional<MediaMatcher::Original> original;
        std::optional<MediaMatcher::Original> reference;
        bool both = false; // the last pictures too
    };

    void load(std::function<QStringList(const std::atomic<bool>&)> files, bool readList);
    void take(const Loaded& loaded);
    void showState();
    void showCandidates();
    void showPictures();
    void compareNext();
    static Pictures picturesOf(const Comparison& of);

    Request request_;
    std::unique_ptr<ConformModel> model_;
    std::optional<MediaMatcher::Original> reference_;
    int wanted_ = -1;      // clip whose pictures are to be shown
    int nextCompared_ = 0; // clip
    int state_ = 0;        // counts lists, originals and references
    QTableView* table_ = nullptr;
    QLabel* summary_ = nullptr;
    QCheckBox* onlyOpen_ = nullptr;
    QComboBox* candidates_ = nullptr;
    PictureStrip* strip_ = nullptr;
    QLabel* notes_ = nullptr;
    QPushButton* okButton_ = nullptr;
    QTimer progress_;
    std::atomic<int> files_{0};
    BackgroundTask<Loaded> loading_; // last: their threads end first
    BackgroundTask<Pictures> comparing_;
};
