#pragma once

#include "App/Timeline/TimelineEdits.h"
#include "App/Transport/TransportControl.h"
#include "backend/Audio/Playback/AudioMixer.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QImage>
#include <QString>
#include <QWidget>

#include <functional>
#include <memory>
#include <optional>

class ImageViewer;
class PlaybackClock;
class QLabel;
class QPushButton;
class QTimer;
class SourceRuler;
class VideoPreview;

// The source viewer: one file of the media bin with its own playhead, In and
// Out points and transport, from which clips are edited into the timeline.
// Positions are frames of the source's own rate (sound and stills: of the
// timeline's). It knows neither timeline nor project; see Handlers.
class SourceMonitor final : public QWidget {
public:
    struct Media {
        QString path;
        QString decodePath; // the proxy in use, else = path
        FrameRate rate{24, 1};
        int frames = 0;     // length
        bool video = false; // has a picture (a still counts)
        int audioChannels = 0; // 0 = no sound
        QImage still;
    };
    struct Handlers {
        std::function<void(SourceEdit)> edit;     // buttons Insert, Overwrite, Replace
        std::function<void()> soundWanted;        // about to play or scrub: the output is this monitor's now
        std::function<void()> closed;
        std::function<void(const QString&)> status;
        // A picture as the viewers show it (viewer resolution).
        std::function<std::shared_ptr<const VideoFrameDescriptor>(std::shared_ptr<const VideoFrameDescriptor>)> prepare;
    };

    // `allocator`: GPU-readable frame memory (may be null).
    SourceMonitor(std::shared_ptr<FrameBufferAllocator> allocator, Handlers handlers, QWidget* parent = nullptr);
    ~SourceMonitor() override;

    // Shows `media` from its start, with its whole length selected.
    void open(Media media);
    // Another file for the same pictures (proxies on or off).
    void setDecodePath(const QString& path);
    void clear();
    const QString& path() const noexcept { return media_.path; }
    ImageViewer* viewer() const noexcept { return viewer_; }

    // What an edit takes; nothing while empty.
    std::optional<SourceSelection> selection() const;
    int playheadFrame() const noexcept { return playhead_; }
    int inFrame() const noexcept { return in_; }
    int outFrame() const noexcept { return out_; } // last frame, inclusive
    double playbackSpeed() const noexcept { return speed_; }

    void seek(int frame);
    void shuttle(int direction);
    void play(double speed);
    void pause();
    void markIn();
    void markOut();
    void setAudioScrubbing(bool enabled) noexcept { scrubbing_ = enabled; }
    // Speakers or headphones and the device, as for the timeline.
    void setMonitoring(const AudioMixer::Monitoring& monitoring);
    // Stops and frees the audio output for another player.
    void releaseOutput();
    // The input acts on this monitor while it has the focus.
    const TransportControl::Target& transportTarget() const noexcept { return target_; }

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void showFrame();
    void updateControls();
    void advance();
    void startClock();
    // The clock of the current media: the sound's own mixer (a second one with
    // the engine of the timeline: streams, J-K-L, monitoring), made when the
    // first file with sound is played, or wall time.
    PlaybackClock& clock();
    void prepareClock();
    // Stereo as it is; more channels on speakers of their own, monitored like
    // a surround mix.
    AudioMix soundMix() const;
    void scrub();

    Handlers handlers_;
    TransportControl::Target target_;
    Media media_;
    int playhead_ = 0;
    int in_ = 0;
    int out_ = 0;
    double speed_ = 0.0;     // 0 = paused
    bool clockRunning_ = false;
    bool scrubbing_ = true;
    std::shared_ptr<const VideoFrameDescriptor> stillPicture_;
    AudioMixer::Monitoring monitoring_;
    AudioMixer* mixer_ = nullptr;
    std::unique_ptr<PlaybackClock> audioClock_;
    std::unique_ptr<PlaybackClock> wallClock_;
    QTimer* timer_ = nullptr;
    VideoPreview* preview_ = nullptr;
    ImageViewer* viewer_ = nullptr;
    SourceRuler* ruler_ = nullptr;
    QLabel* name_ = nullptr;
    QLabel* position_ = nullptr;
    QLabel* length_ = nullptr;
    QPushButton* playButton_ = nullptr;
    QPushButton* videoButton_ = nullptr;
    QPushButton* audioButton_ = nullptr;
    QList<QPushButton*> mediaButtons_; // need a source
};
