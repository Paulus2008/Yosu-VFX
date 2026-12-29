#include "SourceMonitor.h"

#include "App/Workspace/ScrollPanel.h"

#include "App/Transport/TimelineAudioClock.h"
#include "App/Viewer/ImageViewer.h"
#include "App/Viewer/VideoPreview.h"
#include "SourceRuler.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/Time/TimeText.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
constexpr int ClockSampleMs = 10;
constexpr double MaximumShuttleSpeed = 16.0;
// The one strip of the mixer that plays the source.
constexpr int MonitorTrack = 1;
} // namespace

SourceMonitor::SourceMonitor(std::shared_ptr<FrameBufferAllocator> allocator, Handlers handlers, QWidget* parent)
    : QWidget(parent), handlers_(std::move(handlers)), wallClock_(std::make_unique<WallPlaybackClock>()),
      timer_(new QTimer(this)), viewer_(new ImageViewer(this)) {
    setObjectName(QStringLiteral("sourceMonitor"));
    setFocusPolicy(Qt::StrongFocus);
    target_.shuttle = [this](int direction) { shuttle(direction); };
    target_.pause = [this] { pause(); };
    target_.step = [this](int frames) {
        pause();
        seek(playhead_ + frames);
    };
    target_.toggle = [this] { speed_ != 0.0 ? pause() : play(1.0); };
    target_.markIn = [this] { markIn(); };
    target_.markOut = [this] { markOut(); };
    target_.showEntry = [this](const QString& text) { text.isNull() ? updateControls() : position_->setText(text); };
    target_.enter = [this](const QString& text, bool) {
        if (const auto input = parseTimecode(text, media_.rate)) {
            pause();
            seek(static_cast<int>(std::clamp<std::int64_t>((input->relative ? playhead_ : 0) + input->frames, 0, media_.frames)));
        }
    };

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    auto* header = new QHBoxLayout;
    header->setContentsMargins(6, 2, 2, 0);
    name_ = new QLabel(tr("Source"), this);
    // A long file name scrolls; the close button stays.
    header->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, name_, this), 1);
    auto* close = new QToolButton(this);
    close->setObjectName(QStringLiteral("sourceClose"));
    close->setText(QStringLiteral("✕"));
    close->setAutoRaise(true);
    close->setToolTip(tr("Close the source monitor"));
    connect(close, &QToolButton::clicked, this, [this] { handlers_.closed(); });
    header->addWidget(close);
    layout->addLayout(header);
    viewer_->setObjectName(QStringLiteral("sourceViewer"));
    layout->addWidget(viewer_, 1);
    ruler_ = new SourceRuler([this](int frame) {
        pause();
        seek(frame);
    }, this);
    ruler_->setObjectName(QStringLiteral("sourceRuler"));
    layout->addWidget(ruler_);

    const auto button = [this](QBoxLayout* row, const QString& text, const char* name, const QString& tip,
                               std::function<void()> action) {
        auto* made = new QPushButton(text, this);
        made->setObjectName(QString::fromLatin1(name));
        made->setToolTip(tip);
        made->setFocusPolicy(Qt::NoFocus); // the keys stay with the monitor
        connect(made, &QPushButton::clicked, this, std::move(action));
        row->addWidget(made);
        mediaButtons_.append(made);
        return made;
    };
    auto* transportRow = new QWidget(this);
    auto* transport = new QHBoxLayout(transportRow);
    transport->setContentsMargins(6, 0, 6, 0);
    position_ = new QLabel(this);
    position_->setObjectName(QStringLiteral("sourcePosition"));
    transport->addWidget(position_);
    transport->addStretch();
    button(transport, tr("In"), "sourceIn", tr("Mark In (I)"), [this] { markIn(); });
    playButton_ = button(transport, tr("Play"), "sourcePlay", tr("Play / Pause (Space, J-K-L)"), [this] { target_.toggle(); });
    button(transport, tr("Out"), "sourceOut", tr("Mark Out (O)"), [this] { markOut(); });
    transport->addStretch();
    length_ = new QLabel(this);
    length_->setObjectName(QStringLiteral("sourceLength"));
    length_->setToolTip(tr("Length from In to Out"));
    transport->addWidget(length_);
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, transportRow, this));
    auto* editRow = new QWidget(this);
    auto* edits = new QHBoxLayout(editRow);
    edits->setContentsMargins(6, 0, 6, 4);
    const auto edit = [this](SourceEdit kind) { return [this, kind] { handlers_.edit(kind); }; };
    button(edits, tr("Insert"), "sourceInsert", tr("Insert at the playhead; all unlocked tracks move right (F9)"), edit(SourceEdit::Insert));
    button(edits, tr("Overwrite"), "sourceOverwrite", tr("Overwrite from the playhead on; nothing moves (F10)"), edit(SourceEdit::Overwrite));
    button(edits, tr("Replace"), "sourceReplace", tr("Replace the clip under the playhead, aligned at the source's playhead (F11)"), edit(SourceEdit::Replace));
    edits->addStretch();
    videoButton_ = button(edits, tr("V"), "sourceVideo", tr("Edit the picture"), {[] {}});
    audioButton_ = button(edits, tr("A"), "sourceAudio", tr("Edit the sound"), {[] {}});
    for (QPushButton* part : {videoButton_, audioButton_}) {
        part->setCheckable(true);
    }
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, editRow, this));

    VideoPreview::Handlers preview;
    preview.present = [this](const VideoFrameDescriptor& frame) {
        QString notice;
        const bool shown = viewer_->setVideoFrame(handlers_.prepare(std::make_shared<const VideoFrameDescriptor>(frame)), &notice);
        if (!notice.isEmpty()) {
            handlers_.status(notice);
        }
        return shown;
    };
    preview.loading = [this](bool loading) { viewer_->setLoading(loading); };
    preview.ready = [this] {
        if (speed_ != 0.0 && !clockRunning_) {
            startClock(); // picture and sound start together
        }
    };
    preview.failed = [this](const QString& message) {
        pause();
        handlers_.status(tr("Video playback failed: %1").arg(message));
    };
    preview.clockUs = [this]() -> qint64 { return clockRunning_ ? clock().positionUs() : -1; };
    preview_ = new VideoPreview(std::move(allocator), std::move(preview), this);

    timer_->setTimerType(Qt::PreciseTimer);
    timer_->setInterval(ClockSampleMs);
    connect(timer_, &QTimer::timeout, this, [this] { advance(); });
    updateControls();
}

SourceMonitor::~SourceMonitor() = default;

void SourceMonitor::open(Media media) {
    clear();
    media_ = std::move(media);
    media_.frames = std::max(1, media_.frames);
    out_ = media_.frames - 1;
    if (!media_.still.isNull()) {
        stillPicture_ = VideoFrameDescriptor::fromImage(media_.still);
    }
    const auto offer = [](QPushButton* button, bool has) {
        button->setEnabled(has);
        button->setChecked(has);
    };
    updateControls();
    offer(videoButton_, media_.video);
    offer(audioButton_, media_.audioChannels > 0);
    if (mixer_) {
        mixer_->setMix(soundMix());
    }
    showFrame();
}

void SourceMonitor::setDecodePath(const QString& path) {
    if (!media_.path.isEmpty() && path != media_.decodePath) {
        media_.decodePath = path;
        showFrame();
    }
}

void SourceMonitor::clear() {
    pause();
    preview_->clear();
    media_ = {};
    stillPicture_.reset();
    playhead_ = in_ = out_ = 0;
    viewer_->setImage({});
    updateControls();
}

std::optional<SourceSelection> SourceMonitor::selection() const {
    if (media_.path.isEmpty()) {
        return std::nullopt;
    }
    return SourceSelection{media_.path.toStdString(), media_.rate.timeOfFrame(in_), media_.rate.timeOfFrame(out_ + 1),
                           media_.rate.timeOfFrame(playhead_), videoButton_->isChecked(), audioButton_->isChecked()};
}

void SourceMonitor::seek(int frame) {
    frame = std::clamp(frame, 0, std::max(0, media_.frames - 1));
    if (frame == playhead_ || media_.path.isEmpty()) {
        return;
    }
    playhead_ = frame;
    showFrame();
    if (speed_ == 0.0) {
        scrub();
    }
}

void SourceMonitor::showFrame() {
    ruler_->setPlayhead(playhead_);
    position_->setText(frameTimecode(playhead_, media_.rate));
    if (stillPicture_) {
        viewer_->setVideoFrame(handlers_.prepare(stillPicture_));
    } else if (media_.video) {
        preview_->show(media_.decodePath, media_.rate.timeOfFrame(playhead_).toMicroseconds(),
                       media_.rate.frameDuration().toMicroseconds(), speed_);
    }
}

void SourceMonitor::updateControls() {
    const bool loaded = !media_.path.isEmpty();
    name_->setText(loaded ? tr("Source: %1").arg(MediaAddress::displayName(media_.path)) : tr("Source"));
    ruler_->setRange(media_.frames, in_, out_);
    ruler_->setPlayhead(playhead_);
    position_->setText(frameTimecode(playhead_, media_.rate));
    length_->setText(loaded ? frameTimecode(out_ - in_ + 1, media_.rate) : QString());
    playButton_->setText(speed_ == 0.0 ? tr("Play") : speed_ == 1.0 ? tr("Pause") : tr("Pause (%1×)").arg(speed_));
    for (QPushButton* button : std::as_const(mediaButtons_)) {
        if (button != videoButton_ && button != audioButton_) {
            button->setEnabled(loaded);
        }
    }
    if (!loaded) {
        videoButton_->setEnabled(false);
        audioButton_->setEnabled(false);
    }
}

// --- Transport --------------------------------------------------------------------

PlaybackClock& SourceMonitor::clock() {
    if (media_.audioChannels == 0) {
        return *wallClock_;
    }
    if (!audioClock_) {
        mixer_ = new AudioMixer(this);
        mixer_->setObjectName(QStringLiteral("sourceMixer"));
        mixer_->setStatusHandler(handlers_.status);
        mixer_->setMonitoring(monitoring_);
        mixer_->setMix(soundMix());
        audioClock_ = std::make_unique<TimelineAudioClock>(mixer_);
    }
    return *audioClock_;
}

AudioMix SourceMonitor::soundMix() const {
    AudioMix mix;
    if (media_.audioChannels > 2) {
        mix.setLayout(media_.audioChannels == 5 || media_.audioChannels == 6 ? SpeakerLayout::Surround51
                                                                             : SpeakerLayout::Surround712);
        mix.setLfeFilter(LfeFilter::Off); // the file as it is
        AudioTrackMix strip;
        strip.mode = AudioTrackMode::Surround;
        mix.setTrack(MonitorTrack, strip);
    }
    return mix;
}

void SourceMonitor::setMonitoring(const AudioMixer::Monitoring& monitoring) {
    monitoring_ = monitoring;
    if (mixer_) {
        mixer_->setMonitoring(monitoring);
    }
}

void SourceMonitor::releaseOutput() {
    pause();
    if (mixer_) {
        mixer_->stop();
    }
}

void SourceMonitor::prepareClock() {
    PlaybackClock& current = clock();
    current.setFrameRate(media_.rate);
    TimelineClip sound;
    sound.id = 1;
    sound.sourcePath = media_.path.toStdString();
    sound.trackId = MonitorTrack;
    sound.durationFrames = media_.frames;
    current.prepare({sound});
}

void SourceMonitor::startClock() {
    prepareClock();
    clock().start(PlaybackClock::frameToUs(playhead_, media_.rate), speed_);
    clockRunning_ = true;
    timer_->start();
}

void SourceMonitor::scrub() {
    if (scrubbing_ && media_.audioChannels > 0) {
        handlers_.soundWanted();
        prepareClock();
        clock().scrub(PlaybackClock::frameToUs(playhead_, media_.rate));
    }
}

void SourceMonitor::shuttle(int direction) {
    const double sign = direction < 0 ? -1.0 : 1.0;
    play(speed_ * sign > 0.0 ? sign * std::min(MaximumShuttleSpeed, std::abs(speed_) * 2.0) : sign);
}

void SourceMonitor::play(double speed) {
    if (media_.path.isEmpty() || speed == speed_) {
        return;
    }
    if (speed_ == 0.0 && speed == 1.0 && playhead_ >= media_.frames - 1) {
        seek(in_); // again from the In point
    }
    if (speed > 0.0 ? playhead_ >= media_.frames - 1 : playhead_ <= 0) {
        return;
    }
    if (clockRunning_) {
        playhead_ = std::clamp(static_cast<int>(PlaybackClock::usToFrame(clock().positionUs(), media_.rate)), 0,
                               media_.frames - 1);
        clock().stop();
        clockRunning_ = false;
    }
    const bool started = speed_ == 0.0;
    speed_ = speed;
    if (started) {
        handlers_.soundWanted();
    }
    showFrame();
    if (!media_.video || stillPicture_ || preview_->isReady()) {
        startClock();
    }
    updateControls();
}

void SourceMonitor::pause() {
    if (speed_ == 0.0) {
        return;
    }
    timer_->stop();
    if (clockRunning_) {
        clock().stop();
        clockRunning_ = false;
    }
    speed_ = 0.0;
    showFrame(); // exactly this frame
    updateControls();
}

void SourceMonitor::advance() {
    const qint64 frame = PlaybackClock::usToFrame(clock().positionUs(), media_.rate);
    const bool backward = speed_ < 0.0;
    const int target = static_cast<int>(std::clamp<qint64>(frame, 0, media_.frames - 1));
    if (backward ? target < playhead_ : target > playhead_) {
        playhead_ = target;
        showFrame();
    }
    if (backward ? frame <= 0 : frame >= media_.frames) { // the last one is heard in full
        pause();
    }
}

void SourceMonitor::markIn() {
    if (!media_.path.isEmpty()) {
        in_ = playhead_;
        out_ = out_ < in_ ? media_.frames - 1 : out_;
        updateControls();
    }
}

void SourceMonitor::markOut() {
    if (!media_.path.isEmpty()) {
        out_ = playhead_;
        in_ = in_ > out_ ? 0 : in_;
        updateControls();
    }
}

void SourceMonitor::mousePressEvent(QMouseEvent* event) {
    setFocus(Qt::MouseFocusReason);
    event->accept();
}

void SourceMonitor::hideEvent(QHideEvent* event) {
    pause();
    QWidget::hideEvent(event);
}
