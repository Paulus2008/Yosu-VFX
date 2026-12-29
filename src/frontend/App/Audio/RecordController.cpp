#include "RecordController.h"

#include "App/Timeline/LiveTake.h"
#include "App/Timeline/TimelineWidget.h"
#include "backend/Audio/Playback/AudioMixer.h"

#include <QActionGroup>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMenu>
#include <QPermissions>
#include <QRegularExpression>
#include <QSettings>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

// Measurements that place a take; the first ones still see the output start.
constexpr std::size_t SettlingMeasurements = 4;
constexpr std::size_t Measurements = 60;
// The transport was moved: more than both clocks can differ by themselves.
constexpr qint64 JumpUs = 150000;

qint64 microseconds(std::chrono::steady_clock::duration duration) {
    return std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
}

} // namespace

RecordController::RecordController(TimelineWidget* timeline, AudioMixer* mixer, Host host, std::unique_ptr<AudioRecorder> recorder)
    : timeline_(timeline), mixer_(mixer), host_(std::move(host)), recorder_(std::move(recorder)) {
    const QSettings settings;
    device_ = settings.value(QStringLiteral("recording/device")).toString();
    if (const QVariantList saved = settings.value(QStringLiteral("recording/inputs")).toList(); saved.size() == 1 || saved.size() == 2) {
        inputs_.clear();
        for (const QVariant& input : saved) {
            inputs_.push_back(std::max(0, input.toInt()));
        }
    }
    setPreRoll(settings.value(QStringLiteral("recording/preRoll"), 0).toInt());
    timer_.setInterval(TickMs);
    connect(&timer_, &QTimer::timeout, this, [this] { tick(); });
    timeline_->setArmHandlers([this](int trackId) { toggleArm(trackId); },
                              [this](int trackId, const QPoint& at) { openMenu(trackId, at); });
}

RecordController::~RecordController() {
    if (recorder_->isRecording()) {
        recorder_->end(); // the file stays, there is no timeline any more
    }
}

void RecordController::setPreRoll(int seconds) {
    preRoll_ = std::clamp(seconds, 0, PreRolls[std::size(PreRolls) - 1]);
}

void RecordController::toggleArm(int trackId) {
    const bool same = trackId == trackId_;
    finish();
    disarm();
    if (!same) {
        arm(trackId);
    }
}

bool RecordController::arm(int trackId) {
    const TimelineTrack* track = timeline_->timeline().trackById(trackId);
    if (!track || track->type != TimelineTrackType::Audio) {
        return false;
    }
    if (track->locked) {
        host_.status(tr("The track is locked."));
        return false;
    }
#if QT_CONFIG(permissions)
    // macOS asks the person once; until then the input would deliver silence.
    const QMicrophonePermission microphone;
    if (qApp->checkPermission(microphone) == Qt::PermissionStatus::Undetermined) {
        qApp->requestPermission(microphone, this, [this, trackId](const QPermission& answer) {
            if (answer.status() == Qt::PermissionStatus::Granted) {
                arm(trackId);
            } else {
                host_.status(tr("The system does not allow access to the microphone."));
            }
        });
        return false;
    }
#endif
    const std::vector<AudioInput::Device> devices = recorder_->input().devices();
    if (devices.empty()) {
        host_.status(tr("There is no audio input."));
        return false;
    }
    if (std::none_of(devices.begin(), devices.end(), [this](const auto& device) { return device.id == device_; })) {
        device_ = devices.front().id; // none chosen yet, or not connected
        inputs_ = {0};
    }
    QString error;
    if (!recorder_->arm(device_, inputs_, &error)) {
        host_.status(tr("The input does not start: %1").arg(error));
        return false;
    }
    trackId_ = trackId;
    timer_.start();
    tick();
    return true;
}

void RecordController::disarm() {
    timer_.stop();
    recorder_->disarm();
    trackId_ = -1;
    timeline_->showArmed(-1, {}, false);
}

void RecordController::openMenu(int trackId, const QPoint& globalPosition) {
    auto* menu = new QMenu(timeline_);
    menu->setObjectName(QStringLiteral("recordMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const std::vector<AudioInput::Device> devices = recorder_->input().devices();
    menu->addSection(devices.empty() ? tr("There is no audio input") : tr("Input"));
    for (const AudioInput::Device& device : devices) {
        QMenu* const inputs = menu->addMenu(device.name);
        inputs->menuAction()->setCheckable(true);
        inputs->menuAction()->setChecked(device.id == device_);
        // Asked only when it is opened: an ASIO driver is loaded for it.
        connect(inputs, &QMenu::aboutToShow, this, [this, inputs, trackId, id = device.id] {
            if (inputs->isEmpty()) {
                fillInputs(inputs, trackId, id);
            }
        });
    }
    menu->addSeparator();
    QAction* const monitoring = menu->addAction(tr("Input Monitoring"));
    monitoring->setObjectName(QStringLiteral("recordMonitoring"));
    monitoring->setCheckable(true);
    monitoring->setChecked(recorder_->isMonitoring());
    monitoring->setToolTip(tr("Hear the input. Use headphones: it is switched off when it howls."));
    connect(monitoring, &QAction::toggled, this, [this](bool on) { recorder_->setMonitoring(on); });
    QMenu* const preRoll = menu->addMenu(tr("Pre-Roll"));
    preRoll->setObjectName(QStringLiteral("recordPreRoll"));
    auto* group = new QActionGroup(preRoll);
    for (const int seconds : PreRolls) {
        QAction* const action = preRoll->addAction(seconds == 0 ? tr("Off") : tr("%1 s").arg(seconds));
        action->setCheckable(true);
        action->setChecked(seconds == preRoll_);
        group->addAction(action);
        connect(action, &QAction::triggered, this, [this, seconds] {
            setPreRoll(seconds);
            QSettings().setValue(QStringLiteral("recording/preRoll"), seconds);
        });
    }
    menu->popup(globalPosition);
}

void RecordController::fillInputs(QMenu* menu, int trackId, const QString& device) {
    const std::vector<QString> names = recorder_->input().inputs(device);
    if (names.empty()) {
        menu->addAction(tr("Not available"))->setEnabled(false);
        return;
    }
    const auto add = [&](const QString& text, std::vector<int> inputs) {
        QAction* const action = menu->addAction(text);
        action->setCheckable(true);
        action->setChecked(device == device_ && inputs == inputs_);
        connect(action, &QAction::triggered, this,
                [this, trackId, device, inputs = std::move(inputs)] { chooseInput(trackId, device, inputs); });
    };
    menu->addSection(tr("Mono"));
    for (int input = 0; input < static_cast<int>(names.size()); ++input) {
        add(names[static_cast<std::size_t>(input)], {input});
    }
    if (names.size() > 1) {
        menu->addSection(tr("Stereo"));
        for (int left = 0; left + 1 < static_cast<int>(names.size()); left += 2) {
            add(tr("%1 + %2").arg(names[static_cast<std::size_t>(left)], names[static_cast<std::size_t>(left) + 1]), {left, left + 1});
        }
    }
}

void RecordController::chooseInput(int trackId, const QString& device, const std::vector<int>& inputs) {
    finish();
    disarm();
    device_ = device;
    inputs_ = inputs;
    QVariantList saved;
    for (const int input : inputs) {
        saved.append(input);
    }
    QSettings settings;
    settings.setValue(QStringLiteral("recording/device"), device);
    settings.setValue(QStringLiteral("recording/inputs"), saved);
    arm(trackId);
}

void RecordController::toggle() { isActive() ? finish() : start(); }

void RecordController::start() {
    if (trackId_ < 0 && !arm(timeline_->targetTrack(TimelineTrackType::Audio))) {
        return;
    }
    timeline_->pausePlayback();
    const FrameRate& rate = timeline_->frameRate();
    punchFrame_ = timeline_->playheadFrame();
    const qint64 punchUs = PlaybackClock::frameToUs(punchFrame_, rate);
    const qint64 wantedUs = static_cast<qint64>(preRoll_) * 1000000;
    fromFrame_ = static_cast<int>(PlaybackClock::usToFrame(punchUs - std::min(punchUs, wantedUs), rate));
    // Before the start of the timeline nothing rolls: that part is waited for.
    rollAt_ = std::chrono::steady_clock::now() + std::chrono::microseconds(std::max<qint64>(0, wantedUs - punchUs));
    offsets_.clear();
    peaks_.clear();
    state_ = State::Waiting;
    lastUs_ = 0;
    tick();
}

void RecordController::roll() {
    const QString path = newFile();
    QString error;
    if (path.isEmpty() || !recorder_->begin(path, &error)) {
        abandon(path.isEmpty() ? tr("There is no folder for the recording.") : error);
        return;
    }
    state_ = State::Opening;
    lastUs_ = PlaybackClock::frameToUs(fromFrame_, timeline_->frameRate());
}

void RecordController::abandon(const QString& reason) {
    state_ = State::Idle;
    timeline_->showTake(nullptr);
    host_.status(reason);
}

// <track>_<date>_<time>.wav in the folder of the host.
QString RecordController::newFile() const {
    const QString folder = host_.folder();
    const TimelineTrack* track = timeline_->timeline().trackById(trackId_);
    if (folder.isEmpty() || !track || !QDir().mkpath(folder)) {
        return {};
    }
    static const QRegularExpression unusable(QStringLiteral("[^\\w\\- ]"), QRegularExpression::UseUnicodePropertiesOption);
    QString name = QString::fromStdString(track->name).replace(unusable, QStringLiteral("_")).trimmed().left(60);
    name = QDir(folder).filePath(QStringLiteral("%1_%2").arg(name, QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"))));
    QString path = name + QStringLiteral(".wav");
    for (int next = 2; QFile::exists(path); ++next) {
        path = QStringLiteral("%1_%2.wav").arg(name).arg(next);
    }
    return path;
}

void RecordController::tick() {
    const TimelineTrack* track = timeline_->timeline().trackById(trackId_);
    if (const QString failure = recorder_->failure(); !failure.isEmpty() || !track) {
        finish();
        disarm();
        if (!failure.isEmpty()) {
            host_.status(tr("The input has stopped: %1").arg(failure));
        }
        return;
    }
    if (state_ == State::Waiting && std::chrono::steady_clock::now() >= rollAt_) {
        roll();
    } else if (state_ == State::Opening && recorder_->startedAt()) {
        state_ = State::Rolling;
        timeline_->startRecording(trackId_, fromFrame_, punchFrame_);
    } else if (state_ == State::Rolling) {
        follow();
    }
    const qint64 punchUs = PlaybackClock::frameToUs(punchFrame_, timeline_->frameRate());
    const bool punched = state_ == State::Rolling && lastUs_ >= punchUs;
    timeline_->showArmed(trackId_, recorder_->takeLevels(), punched);
    if (state_ == State::Idle) {
        return;
    }
    LiveTake take;
    take.trackId = trackId_;
    take.startFrame = punchFrame_;
    qint64 leftUs = 0;
    if (state_ == State::Waiting) {
        leftUs = std::max<qint64>(0, microseconds(rollAt_ - std::chrono::steady_clock::now())) + punchUs;
    } else if (!punched) {
        leftUs = punchUs - lastUs_;
    }
    take.countdown = static_cast<int>((leftUs + 999999) / 1000000);
    if (!offsets_.empty()) {
        recorder_->takePeaks(&peaks_);
        take.peaks = &peaks_;
        take.peaksUs = firstSampleUs();
    }
    timeline_->showTake(&take);
}

void RecordController::follow() {
    if (!timeline_->isPlaybackWanted()) { // stopped or paused by the user
        finish();
        return;
    }
    if (!timeline_->isPlaying()) {
        return; // the picture is still loading
    }
    const qint64 position = mixer_->positionUs();
    if (position <= PlaybackClock::frameToUs(fromFrame_, timeline_->frameRate())) {
        return; // nothing is heard yet
    }
    const qint64 offset = position - microseconds(std::chrono::steady_clock::now().time_since_epoch());
    if (offsets_.size() > SettlingMeasurements && std::abs(offset - offsetUs()) > JumpUs) {
        finish();
        host_.status(tr("The playhead was moved: the recording has ended there."));
        return;
    }
    lastUs_ = position;
    if (offsets_.size() < Measurements) {
        offsets_.push_back(offset);
    }
}

qint64 RecordController::firstSampleUs() const {
    return offsetUs() + microseconds(recorder_->startedAt()->time_since_epoch());
}

qint64 RecordController::offsetUs() const {
    std::vector<qint64> sorted(offsets_.begin() + static_cast<std::ptrdiff_t>(offsets_.size() > 2 * SettlingMeasurements ? SettlingMeasurements : 0),
                               offsets_.end());
    const auto middle = sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2);
    std::nth_element(sorted.begin(), middle, sorted.end());
    return *middle;
}

void RecordController::finish() {
    if (!isActive()) {
        return;
    }
    const State state = std::exchange(state_, State::Idle);
    timeline_->showTake(nullptr);
    if (state == State::Waiting) {
        return;
    }
    timeline_->stopRecording();
    const FrameRate& rate = timeline_->frameRate();
    int startFrame = punchFrame_;
    qint64 drop = 0;
    if (!offsets_.empty()) {
        const qint64 firstUs = firstSampleUs();
        // An input that came later than the punch: from the next frame on.
        const qint64 reached = PlaybackClock::usToFrame(firstUs, rate);
        startFrame = std::max(startFrame, static_cast<int>(PlaybackClock::frameToUs(reached, rate) < firstUs ? reached + 1 : reached));
        drop = std::llround(static_cast<double>(PlaybackClock::frameToUs(startFrame, rate) - firstUs) * AudioRecorder::FileRate / 1e6);
    }
    const AudioRecorder::Take take = recorder_->end(drop);
    const auto recorded = static_cast<int>(rate.frameAt(RationalTime(take.frames, AudioRecorder::FileRate)));
    const auto heard = static_cast<int>(PlaybackClock::usToFrame(lastUs_, rate)) + 1 - startFrame;
    const int duration = offsets_.empty() ? 0 : std::min(recorded, heard);
    if (duration < 1) {
        QFile::remove(take.path);
        host_.status(take.error.isEmpty() ? tr("Nothing was recorded.") : take.error);
        return;
    }
    const QString name = host_.import(take.path);
    if (name.isEmpty() || !timeline_->addRecording(name, trackId_, startFrame, duration)) {
        host_.status(tr("The recording is in %1.").arg(QDir::toNativeSeparators(take.path)));
    } else if (!take.error.isEmpty()) {
        host_.status(tr("The recording ends early: %1").arg(take.error));
    } else if (take.lostFrames > 0) {
        host_.status(tr("The disk was too slow: %1 ms of the recording are silent.").arg(take.lostFrames * 1000 / AudioRecorder::FileRate));
    } else {
        host_.status(tr("Recorded %1.").arg(QDir::toNativeSeparators(take.path)));
    }
}
