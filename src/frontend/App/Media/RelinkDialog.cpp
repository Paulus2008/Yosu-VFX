#include "RelinkDialog.h"

#include "App/Theme/UiMetrics.h"
#include "backend/ImageIO/ImageSequence.h"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

RelinkDialog::RelinkDialog(std::vector<MissingMedia> missing, const QString& folder, QWidget* parent)
    : QDialog(parent), missing_(std::move(missing)), folder_(folder), list_(new QTreeWidget(this)), state_(new QLabel(this)) {
    setObjectName(QStringLiteral("relinkDialog"));
    setWindowTitle(tr("Missing Media"));
    auto* layout = new QVBoxLayout(this);
    auto* text = new QLabel(tr("These files are not where the project knows them. Search a folder for all of them, "
                               "or locate one: those that moved with it follow."),
                            this);
    text->setWordWrap(true);
    layout->addWidget(text);
    list_->setObjectName(QStringLiteral("relinkList"));
    list_->setHeaderLabels({tr("File"), tr("Was in"), tr("Is now")});
    list_->setRootIsDecorated(false);
    list_->setUniformRowHeights(true);
    for (const MissingMedia& each : missing_) {
        auto* item = new QTreeWidgetItem(list_, {MediaAddress::displayName(each.path), QFileInfo(MediaAddress::parse(each.path).path).path(), tr("Missing")});
        item->setToolTip(0, each.path);
    }
    list_->setCurrentItem(list_->topLevelItem(0));
    for (int column = 0; column < 2; ++column) {
        list_->resizeColumnToContents(column);
    }
    layout->addWidget(list_, 1);
    state_->setObjectName(QStringLiteral("relinkState"));
    state_->setWordWrap(true);
    layout->addWidget(state_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    okButton_ = buttons->button(QDialogButtonBox::Ok);
    okButton_->setText(tr("Relink"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("Leave Missing"));
    searchButton_ = buttons->addButton(tr("Search Folder..."), QDialogButtonBox::ActionRole);
    searchButton_->setObjectName(QStringLiteral("relinkSearch"));
    locateButton_ = buttons->addButton(tr("Locate..."), QDialogButtonBox::ActionRole);
    layout->addWidget(buttons);
    resize(UiMetrics::scaled(font(), 60.0), UiMetrics::scaled(font(), 30.0));

    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(searchButton_, &QPushButton::clicked, this, [this] {
        if (search_.isRunning()) {
            search_.cancel();
            showState();
            return;
        }
        if (const QString chosen = QFileDialog::getExistingDirectory(this, tr("Search Folder"), folder_); !chosen.isEmpty()) {
            searchFolder(chosen);
        }
    });
    connect(locateButton_, &QPushButton::clicked, this, [this] {
        const int row = list_->indexOfTopLevelItem(list_->currentItem());
        if (row < 0) {
            return;
        }
        const QString name = MediaAddress::displayName(missing_[static_cast<std::size_t>(row)].path);
        if (const QString chosen = QFileDialog::getOpenFileName(this, tr("Locate %1").arg(name), folder_); !chosen.isEmpty()) {
            locate(row, chosen);
        }
    });
    progress_.setInterval(100);
    connect(&progress_, &QTimer::timeout, this, [this] { state_->setText(tr("Searching ... %1 files").arg(files_.load())); });
    showState();
}

std::vector<MissingMedia> RelinkDialog::open() const {
    std::vector<MissingMedia> open;
    for (const MissingMedia& each : missing_) {
        if (!names_.contains(each.path)) {
            open.push_back(each);
        }
    }
    return open;
}

void RelinkDialog::searchFolder(const QString& folder) {
    folder_ = folder;
    run([this, missing = open(), folder](const std::atomic<bool>& cancelled) {
        return MediaSearch::inFolder(missing, folder, cancelled, &files_);
    });
}

void RelinkDialog::locate(int row, const QString& path) {
    const QString from = missing_[static_cast<std::size_t>(row)].path;
    folder_ = QFileInfo(path).path();
    run([missing = open(), from, path](const std::atomic<bool>& cancelled) {
        // Of a sequence a single file was chosen.
        const QString to = ImageSequence::isPattern(MediaAddress::parse(from).path) ? ImageSequence::find(path).pattern() : path;
        return MediaSearch::movedAlike(missing, from, to.isEmpty() ? path : to, cancelled);
    });
}

void RelinkDialog::run(BackgroundTask<MediaSearch::Found>::Work work) {
    search_.cancel(); // its files are not counted any more
    files_ = 0;
    progress_.start();
    search_.start(std::move(work), this, [this](const MediaSearch::Found& found) { take(found); });
    showState();
}

void RelinkDialog::take(const MediaSearch::Found& found) {
    names_.insert(found.names);
    for (int row = 0; row < list_->topLevelItemCount(); ++row) {
        const QString& path = missing_[static_cast<std::size_t>(row)].path;
        if (const auto name = found.names.constFind(path); name != found.names.cend()) {
            list_->topLevelItem(row)->setText(2, MediaAddress::parse(*name).path);
        } else if (found.different.contains(path)) {
            list_->topLevelItem(row)->setText(2, tr("Missing: the file of that name has other contents"));
        }
    }
    showState();
}

void RelinkDialog::showState() {
    const bool searching = search_.isRunning();
    if (!searching) {
        progress_.stop();
        state_->setText(tr("%1 of %2 found").arg(names_.size()).arg(missing_.size()));
    }
    searchButton_->setText(searching ? tr("Stop") : tr("Search Folder..."));
    locateButton_->setEnabled(!searching);
    okButton_->setEnabled(!searching && !names_.isEmpty());
}
