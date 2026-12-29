#pragma once

#include "backend/Captions/CaptionReader.h"
#include "backend/Captions/CaptionTrack.h"
#include "backend/Time/TimeText.h"

#include <QWidget>

#include <atomic>
#include <functional>
#include <thread>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableView;

// The Captions dock: the captions of the timeline as a list, the text and the times of
// the chosen one, and the look of all of them; import from files and videos (on a
// thread: a video is decoded for its closed captions) and export as .srt or .vtt. It
// keeps nothing itself: everything is read from the host and goes back as a whole new
// track, one step of the history each.
class CaptionPanel final : public QWidget {
public:
    struct Host {
        std::function<const CaptionTrack&()> track;
        std::function<void(CaptionTrack, const QString& edit, bool merges)> set;
        std::function<int()> selected;
        std::function<void(int)> select;
        std::function<int()> playhead;
        std::function<void(int frame)> seek;
        std::function<TimecodeCount()> timecode;
    };

    CaptionPanel(Host host, QWidget* parent = nullptr);
    ~CaptionPanel() override;

    // Other captions, or another one is selected.
    void refresh();
    void focusText();

    // As the buttons do it.
    void add();       // at the playhead
    void split();     // the one at the playhead, there
    void remove();    // the selected one
    void importFrom(const QString& path); // goes on in the background
    bool isImporting() const noexcept { return importing_; }
    // Another project is open: an import for the last one ends without a result.
    void projectChanged();
    bool exportTo(const QString& path, QString* error) const; // .srt or .vtt

private:
    class Rows;

    QWidget* createText();
    QWidget* createLook();
    void changeStyle(const std::function<void(CaptionStyle&)>& change);
    void changeTime(bool start);
    void imported(CaptionReader::Result result);
    const Caption* chosen() const;

    Host host_;
    Rows* rows_ = nullptr;
    QTableView* list_ = nullptr;
    QLabel* note_ = nullptr;
    QPushButton* import_ = nullptr;
    QPushButton* export_ = nullptr;
    QPushButton* split_ = nullptr;
    QPushButton* remove_ = nullptr;
    QCheckBox* shown_ = nullptr;
    QPlainTextEdit* text_ = nullptr;
    QLineEdit* start_ = nullptr;
    QLineEdit* end_ = nullptr;
    QLineEdit* language_ = nullptr;
    QComboBox* font_ = nullptr;
    QPushButton* bold_ = nullptr;
    QPushButton* italic_ = nullptr;
    QPushButton* colour_ = nullptr;
    QComboBox* alignment_ = nullptr;
    QComboBox* place_ = nullptr;
    struct Number {
        QDoubleSpinBox* box = nullptr;
        float CaptionStyle::*value = nullptr;
        double factor = 1.0; // shown per stored
    };
    std::vector<Number> numbers_;
    QSpinBox* lineLength_ = nullptr;
    bool showing_ = false; // the controls are being set, not used

    std::thread reader_;
    std::atomic<bool> cancelled_{false};
    bool importing_ = false;
    bool dropped_ = false; // what is being imported
};
