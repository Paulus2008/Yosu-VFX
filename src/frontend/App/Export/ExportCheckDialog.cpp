#include "ExportCheckDialog.h"

#include "App/Theme/UiMetrics.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>
#include <QStyle>
#include <QVBoxLayout>

#include <utility>

ExportCheckDialog::ExportCheckDialog(std::shared_ptr<const VideoExportRequest> request, int unbaked, QWidget* parent)
    : QDialog(parent), unbaked_(unbaked) {
    setWindowTitle(tr("Check Before Export"));
    setModal(true);
    setMinimumWidth(UiMetrics::scaled(font(), 30.0));
    auto* layout = new QVBoxLayout(this);
    title_ = new QLabel(tr("Looking for missing media, gaps and overs…"), this);
    title_->setObjectName(QStringLiteral("exportCheckTitle"));
    title_->setWordWrap(true);
    layout->addWidget(title_);
    progress_ = new QProgressBar(this);
    progress_->setRange(0, 100);
    layout->addWidget(progress_);
    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("exportCheckList"));
    list_->setToolTip(tr("Double click: go there"));
    list_->setMinimumHeight(UiMetrics::scaled(font(), 8.0));
    connect(list_, &QListWidget::itemDoubleClicked, this, [this](const QListWidgetItem* item) {
        if (const int frame = item->data(Qt::UserRole).toInt(); frame >= 0) {
            chosenFrame_ = frame;
            reject();
        }
    });
    layout->addWidget(list_, 1);
    bake_ = new QCheckBox(tr("Bake the simulations first"), this);
    bake_->setObjectName(QStringLiteral("exportCheckBake"));
    bake_->setChecked(true);
    bake_->setVisible(unbaked > 0);
    layout->addWidget(bake_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    export_ = buttons->addButton(tr("Export"), QDialogButtonBox::AcceptRole);
    export_->setObjectName(QStringLiteral("exportCheckGo"));
    export_->setEnabled(false);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    thread_ = std::thread([this, request = std::move(request), unbaked] {
        int shown = -1;
        std::vector<ExportIssue> issues = ExportCheck::run(*request, unbaked, cancelled_, [&](double share) {
            if (const int percent = static_cast<int>(share * 100.0); percent != shown) {
                shown = percent;
                QMetaObject::invokeMethod(this, [this, percent] { progress_->setValue(percent); }, Qt::QueuedConnection);
            }
        });
        QMetaObject::invokeMethod(this, [this, issues = std::move(issues)]() mutable { showIssues(std::move(issues)); }, Qt::QueuedConnection);
    });
}

ExportCheckDialog::~ExportCheckDialog() {
    cancelled_.store(true, std::memory_order_relaxed);
    thread_.join();
}

bool ExportCheckDialog::bakesFirst() const { return unbaked_ > 0 && bake_->isChecked(); }

void ExportCheckDialog::showIssues(std::vector<ExportIssue> issues) {
    progress_->hide();
    if (issues.empty()) {
        accept();
        return;
    }
    const bool blocked = issues.front().level == ExportIssue::Level::Error;
    title_->setText(blocked ? tr("The export cannot begin:") : tr("The export can begin, but look at this first:"));
    for (const ExportIssue& issue : issues) {
        const bool error = issue.level == ExportIssue::Level::Error;
        auto* item = new QListWidgetItem(style()->standardIcon(error ? QStyle::SP_MessageBoxCritical : QStyle::SP_MessageBoxWarning), issue.text, list_);
        item->setData(Qt::UserRole, issue.frame);
    }
    export_->setEnabled(!blocked);
    export_->setDefault(!blocked);
}
