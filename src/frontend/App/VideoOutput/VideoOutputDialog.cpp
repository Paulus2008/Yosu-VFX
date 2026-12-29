#include "VideoOutputDialog.h"

#include "App/Theme/UiMetrics.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace {

QString key(const char* name) { return QStringLiteral("videoOutput/") + QLatin1String(name); }

} // namespace

VideoOutputDialog::VideoOutputDialog(VideoOutput& output, std::vector<std::shared_ptr<VideoOutputDevice>> devices, const OutputFormat& wanted, QWidget* parent)
    : QDialog(parent), output_(output), devices_(std::move(devices)), wanted_(wanted) {
    setObjectName(QStringLiteral("videoOutputDialog"));
    setWindowTitle(tr("Video Output"));
    device_ = new QComboBox(this);
    device_->setObjectName(QStringLiteral("outputDevice"));
    device_->setToolTip(tr("NDI is listed when its software (NDI Runtime) is installed."));
    format_ = new QComboBox(this);
    format_->setObjectName(QStringLiteral("outputFormat"));
    channels_ = new QComboBox(this);
    channels_->setObjectName(QStringLiteral("outputChannels"));
    channels_->setToolTip(tr("Two: the stereo mix. Eight: the channels of the mix as they are."));
    for (const int count : {2, 8}) {
        channels_->addItem(tr("%1 channels").arg(count), count);
    }
    state_ = new QLabel(this);
    state_->setObjectName(QStringLiteral("outputState"));
    state_->setWordWrap(true);
    state_->setMinimumWidth(UiMetrics::scaled(font(), 22.0));
    state_->setMinimumHeight(UiMetrics::scaled(font(), 3.0));
    auto* form = new QFormLayout;
    form->addRow(tr("Device"), device_);
    form->addRow(tr("Format"), format_);
    form->addRow(tr("Sound"), channels_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    send_ = buttons->addButton(tr("Start"), QDialogButtonBox::ActionRole);
    send_->setObjectName(QStringLiteral("outputSend"));
    auto* column = new QVBoxLayout(this);
    column->addLayout(form);
    column->addWidget(state_, 1);
    column->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(send_, &QPushButton::clicked, this, [this] { toggle(); });
    connect(device_, &QComboBox::currentIndexChanged, this, [this] { showFormats(); });

    const QSettings settings;
    const QString last = output_.device() ? output_.device()->id() : settings.value(key("device")).toString();
    int chosen = 0;
    {
        const QSignalBlocker blocker(device_);
        for (std::size_t index = 0; index < devices_.size(); ++index) {
            device_->addItem(devices_[index]->name());
            chosen = devices_[index]->id() == last ? static_cast<int>(index) : chosen;
        }
        device_->setCurrentIndex(chosen);
    }
    channels_->setCurrentIndex(std::max(0, channels_->findData(settings.value(key("channels"), 2))));
    showFormats();
    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] { refresh(); });
    timer->start(500);
}

void VideoOutputDialog::showFormats() {
    const int index = device_->currentIndex();
    formats_ = index >= 0 ? devices_[static_cast<std::size_t>(index)]->formats() : std::vector<OutputFormat>();
    const QString last = output_.isRunning() ? output_.format().id() : QSettings().value(key("format")).toString();
    format_->clear();
    int chosen = -1;
    int fitting = 0;
    for (std::size_t each = 0; each < formats_.size(); ++each) {
        const OutputFormat& format = formats_[each];
        format_->addItem(format.label());
        chosen = format.id() == last ? static_cast<int>(each) : chosen;
        const OutputFormat& best = formats_[static_cast<std::size_t>(fitting)];
        const auto fit = [this](const OutputFormat& f) { return (f.rate == wanted_.rate ? 2 : 0) + (f.size == wanted_.size ? 1 : 0); };
        fitting = fit(format) > fit(best) ? static_cast<int>(each) : fitting;
    }
    format_->setCurrentIndex(chosen >= 0 ? chosen : formats_.empty() ? -1 : fitting);
    failure_.clear();
    refresh();
}

void VideoOutputDialog::toggle() {
    failure_.clear();
    if (output_.isRunning()) {
        output_.stop();
    } else if (device_->currentIndex() >= 0 && format_->currentIndex() >= 0) {
        const std::shared_ptr<VideoOutputDevice>& device = devices_[static_cast<std::size_t>(device_->currentIndex())];
        const OutputFormat& format = formats_[static_cast<std::size_t>(format_->currentIndex())];
        const int channels = channels_->currentData().toInt();
        // Comes from the thread of the device or of the worker.
        const QPointer<VideoOutputDialog> guarded(this);
        const auto failed = [guarded](const QString& reason) {
            QMetaObject::invokeMethod(qApp, [guarded, reason] {
                if (guarded) {
                    guarded->showFailure(reason);
                }
            }, Qt::QueuedConnection);
        };
        QString error;
        if (output_.start(device, format, channels, failed, &error)) {
            QSettings settings;
            settings.setValue(key("device"), device->id());
            settings.setValue(key("format"), format.id());
            settings.setValue(key("channels"), channels);
            if (startedHandler_) {
                startedHandler_();
            }
        } else {
            failure_ = error;
        }
    }
    refresh();
}

void VideoOutputDialog::showFailure(const QString& reason) {
    output_.stop();
    failure_ = reason;
    refresh();
}

void VideoOutputDialog::refresh() {
    const bool running = output_.isRunning();
    send_->setText(running ? tr("Stop") : tr("Start"));
    send_->setEnabled(running || format_->currentIndex() >= 0);
    for (QWidget* choice : std::initializer_list<QWidget*>{device_, format_, channels_}) {
        choice->setEnabled(!running);
    }
    if (running) {
        const VideoOutput::Statistics now = output_.statistics();
        state_->setText(tr("Sending: %1 frames, %2 late, %3 ms a picture").arg(now.frames).arg(now.late).arg(now.packMs, 0, 'f', 1));
    } else {
        state_->setText(!failure_.isEmpty()  ? failure_
                        : formats_.empty() ? tr("The device offers no format.")
                                           : tr("The timeline goes out as the viewer shows it, with timecode and sound."));
    }
}
