#include "OfxPluginsDialog.h"

#include "App/Theme/UiMetrics.h"
#include "App/Workspace/ScrollPanel.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

OfxPluginsDialog::OfxPluginsDialog(OfxLibrary& library, QWidget* parent) : QDialog(parent), library_(library) {
    setObjectName(QStringLiteral("openFxDialog"));
    setWindowTitle(tr("OpenFX Plugins"));
    list_ = new QTreeWidget(this);
    list_->setObjectName(QStringLiteral("openFxList"));
    list_->setHeaderLabels({tr("Plugin"), tr("Version"), tr("State")});
    list_->setRootIsDecorated(false);
    list_->setMinimumSize(UiMetrics::scaled(font(), 34.0), UiMetrics::scaled(font(), 14.0));
    state_ = new QLabel(this);
    state_->setObjectName(QStringLiteral("openFxState"));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    again_ = buttons->addButton(tr("Read Again"), QDialogButtonBox::ActionRole);
    again_->setObjectName(QStringLiteral("openFxAgain"));
    again_->setToolTip(tr("Reads every plugin again, also those that failed"));
    auto* column = new QVBoxLayout(this);
    column->addWidget(list_, 1);
    column->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, state_, this));
    column->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(again_, &QPushButton::clicked, this, [this] {
        library_.scan(true);
        refresh();
    });
    library_.setProgressHandler([this] { refresh(); });
    refresh();
}

OfxPluginsDialog::~OfxPluginsDialog() { library_.setProgressHandler({}); }

void OfxPluginsDialog::refresh() {
    list_->clear();
    int usable = 0;
    const auto add = [this](const QString& name, const QString& version, const QString& state, const QString& file) {
        auto* item = new QTreeWidgetItem(list_, {name, version, state});
        for (int column = 0; column < 3; ++column) {
            item->setToolTip(column, column == 2 ? state : QDir::toNativeSeparators(file));
        }
    };
    for (const OfxLibrary::Binary& binary : library_.binaries()) {
        if (binary.plugins.empty()) {
            add(QFileInfo(binary.file).completeBaseName(), {}, binary.error.isEmpty() ? tr("Holds no picture effect") : binary.error, binary.file);
        }
        for (const OfxPluginInfo& plugin : binary.plugins) {
            usable += plugin.refusal.isEmpty() ? 1 : 0;
            add(plugin.label, QStringLiteral("%1.%2").arg(plugin.major).arg(plugin.minor), plugin.refusal.isEmpty() ? tr("Ready") : plugin.refusal, binary.file);
        }
    }
    list_->sortItems(0, Qt::AscendingOrder);
    list_->resizeColumnToContents(0);
    list_->resizeColumnToContents(1);
    QStringList folders = OfxLibrary::folders();
    for (QString& folder : folders) {
        folder = QDir::toNativeSeparators(folder);
    }
    state_->setText(library_.isScanning() ? tr("Reading the plugins …") : tr("%n plugin(s) ready, in the node library under OpenFX. Folders:\n%1", nullptr, usable).arg(folders.join(QLatin1Char('\n'))));
    again_->setEnabled(!library_.isScanning());
}
