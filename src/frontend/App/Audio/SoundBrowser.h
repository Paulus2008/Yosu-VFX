#pragma once

#include "backend/Audio/Library/SoundCatalog.h"

#include <QWidget>

#include <functional>
#include <memory>

class AudioMixer;
class QComboBox;
class QLabel;
class QLineEdit;
class QTreeWidget;
class QTreeWidgetItem;

// The bundled sounds by group, each track of the music with its stems below it. A search
// (SoundSearch) shows them by how well they fit. A click plays one, another click stops
// it (loops go on); dragged onto an audio track of the timeline, stereo or 3D, it becomes
// a clip there.
class SoundBrowser final : public QWidget {
public:
    explicit SoundBrowser(QWidget* parent = nullptr);
    ~SoundBrowser() override;

    // Asked before a sound plays (the timeline may have to be quiet).
    void setPreviewHandler(std::function<void()> handler) { previewHandler_ = std::move(handler); }
    void stopPreview();
    bool isPlaying() const noexcept { return playing_ >= 0; }

protected:
    // Of the search field: Up / Down choose, Enter plays, Esc shows all.
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    class Tree;
    void fill();
    void step(int direction);
    void toggle(int sound);
    void showPlaying();
    void showNote();

    QLineEdit* field_ = nullptr;
    QComboBox* group_ = nullptr;
    QComboBox* kind_ = nullptr;
    Tree* tree_ = nullptr;
    QLabel* note_ = nullptr;
    int found_ = 0;
    int missing_ = 0; // files beside the program
    // Made with the first sound that is played: its device and threads cost
    // something.
    std::unique_ptr<AudioMixer> player_;
    int playing_ = -1; // index into SoundCatalog
    std::function<void()> previewHandler_;
};
