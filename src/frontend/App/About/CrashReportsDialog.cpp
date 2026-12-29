#include "CrashReportsDialog.h"

#include "App/Theme/UiMetrics.h"
#include "backend/Diagnostics/CrashSymbols.h"

#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFile>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QListWidget>
#include <QLocale>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QUrl>
#include <QVBoxLayout>

CrashReportsDialog::CrashReportsDialog(const QString& directory, QWidget* parent)
    : QDialog(parent), directory_(directory), list_(new QListWidget(this)), text_(new QPlainTextEdit(this)) {
    setObjectName(QStringLiteral("crashReportsDialog"));
    setWindowTitle(tr("Crash Reports"));
    list_->setObjectName(QStringLiteral("crashReportList"));
    text_->setObjectName(QStringLiteral("crashReportText"));
    text_->setReadOnly(true);
    text_->setLineWrapMode(QPlainTextEdit::NoWrap);
    text_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    text_->setPlaceholderText(tr("No crash reports. They stay on this computer; nothing is sent."));
    auto* views = new QHBoxLayout;
    views->addWidget(list_, 1);
    views->addWidget(text_, 3);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    delete_ = buttons->addButton(tr("Delete"), QDialogButtonBox::ActionRole);
    delete_->setObjectName(QStringLiteral("crashReportDelete"));
    auto* folder = buttons->addButton(tr("Open Folder"), QDialogButtonBox::ActionRole);
    auto* layout = new QVBoxLayout(this);
    layout->addLayout(views, 1);
    layout->addWidget(buttons);
    resize(UiMetrics::scaled(font(), 64.0), UiMetrics::scaled(font(), 36.0));

    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) { showReport(row); });
    connect(folder, &QPushButton::clicked, this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(directory_)); });
    connect(delete_, &QPushButton::clicked, this, [this] {
        if (const int row = list_->currentRow(); row >= 0) {
            CrashReporter::remove(reports_[static_cast<std::size_t>(row)]);
            load();
        }
    });
    load();
}

bool CrashReportsDialog::hasNew(const QString& directory) {
    const std::vector<CrashReporter::Report> reports = CrashReporter::reports(directory);
    const QString newest = reports.empty() ? QString() : reports.front().time.toString(Qt::ISODateWithMs);
    QSettings settings;
    const QString key = QStringLiteral("diagnostics/lastCrash");
    if (newest.isEmpty() || newest <= settings.value(key).toString()) {
        return false;
    }
    settings.setValue(key, newest);
    return true;
}

void CrashReportsDialog::load() {
    reports_ = CrashReporter::reports(directory_);
    list_->clear();
    for (const CrashReporter::Report& report : reports_) {
        list_->addItem(QLocale().toString(report.time, QLocale::ShortFormat) + QLatin1Char('\n') + report.cause);
    }
    list_->setCurrentRow(reports_.empty() ? -1 : 0);
    showReport(list_->currentRow());
}

void CrashReportsDialog::showReport(int row) {
    delete_->setEnabled(row >= 0);
    naming_.cancel();
    QFile file(row >= 0 ? reports_[static_cast<std::size_t>(row)].path : QString());
    const QString report = row >= 0 && file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
    text_->setPlainText(report);
    if (!report.isEmpty()) { // the names come when they are found
        naming_.start([report](const std::atomic<bool>&) { return CrashSymbols::named(report); }, this,
                      [this](const QString& named) { text_->setPlainText(named); });
    }
}
