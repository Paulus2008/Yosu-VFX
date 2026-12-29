#include "MulticamDialog.h"

#include "backend/ImageIO/MediaAddress.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>

#include <algorithm>

MulticamDialog::MulticamDialog(std::vector<MulticamSync::Source> sources, const QString& name, QWidget* parent)
    : QDialog(parent), sources_(std::move(sources)), name_(new QLineEdit(name, this)), method_(new QComboBox(this)), sound_(new QComboBox(this)),
      state_(new QLabel(this)) {
    setObjectName(QStringLiteral("multicamDialog"));
    setWindowTitle(tr("Create Multicam"));
    using MulticamSync::Method;
    method_->setObjectName(QStringLiteral("multicamMethod"));
    const bool sounds = std::count_if(sources_.begin(), sources_.end(), [](const MulticamSync::Source& source) { return source.sound; }) > 1;
    if (MulticamSync::canUseTimecode(sources_)) {
        method_->addItem(tr("Timecode"), static_cast<int>(Method::Timecode));
    }
    if (MulticamSync::canUseMarkers(sources_)) {
        method_->addItem(tr("Clip marker"), static_cast<int>(Method::Marker));
    }
    if (sounds) {
        method_->addItem(tr("Sound"), static_cast<int>(Method::Sound));
    }
    method_->addItem(tr("Beginning of the files"), static_cast<int>(Method::Start));
    // Clocks that were never set to one another put the cameras hours apart.
    const auto usable = [this](Method method) { return MulticamSync::apart(sources_, MulticamSync::offsets(sources_, method, std::atomic<bool>(false)).offsetsUs).isEmpty(); };
    if (static_cast<Method>(method_->itemData(0).toInt()) == Method::Timecode && !usable(Method::Timecode)) {
        method_->setCurrentIndex(1);
    }
    sound_->setObjectName(QStringLiteral("multicamSound"));
    for (int index = 0; index < static_cast<int>(sources_.size()); ++index) {
        const MulticamSync::Source& source = sources_[static_cast<std::size_t>(index)];
        if (source.sound) {
            sound_->addItem(MediaAddress::displayName(source.path), index);
        }
    }
    sound_->setEnabled(sound_->count() > 0);
    auto* form = new QFormLayout(this);
    form->addRow(tr("Name"), name_);
    form->addRow(tr("Synchronize by"), method_);
    form->addRow(tr("Sound from"), sound_);
    state_->setWordWrap(true);
    state_->setText(tr("%n angles", nullptr, static_cast<int>(sources_.size())));
    form->addRow(state_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    ok_ = buttons->button(QDialogButtonBox::Ok);
    ok_->setText(tr("Create"));
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] { work(); });
    connect(buttons, &QDialogButtonBox::rejected, this, [this] {
        task_.cancel();
        reject();
    });
    progress_.setInterval(100);
    connect(&progress_, &QTimer::timeout, this,
            [this] { state_->setText(tr("Listening ... %1 of %2 files").arg(read_.load()).arg(sources_.size())); });
}

void MulticamDialog::work() {
    ok_->setEnabled(false);
    method_->setEnabled(false);
    read_ = 0;
    progress_.start();
    const auto method = static_cast<MulticamSync::Method>(method_->currentData().toInt());
    task_.start([this, sources = sources_, method](const std::atomic<bool>& cancelled) { return MulticamSync::offsets(sources, method, cancelled, &read_); },
                this, [this](const MulticamSync::Result& result) { done(result); });
}

void MulticamDialog::done(const MulticamSync::Result& result) {
    progress_.stop();
    result_ = result;
    group_.name = name_->text().trimmed().isEmpty() ? tr("Multicam") : name_->text().trimmed();
    group_.sound = std::max(0, sound_->currentData().toInt());
    for (std::size_t index = 0; index < sources_.size(); ++index) {
        group_.angles.push_back({sources_[index].path, result.offsetsUs[index]});
    }
    accept();
}
