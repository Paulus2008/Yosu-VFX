#include "MainWindow.h"

#include "Effects/EffectsPanel.h"
#include "Effects/OfxPluginsDialog.h"

#include <QMenu>
#include <QStatusBar>

// OpenFX plugins: found in the background after the start.

void MainWindow::addPluginAction(QMenu* menu) {
    QAction* action = menu->addAction(tr("OpenFX Plugins…"));
    action->setObjectName(QStringLiteral("openFxAction"));
    connect(action, &QAction::triggered, this, [this] {
        OfxPluginsDialog dialog(pluginLibrary(), this);
        dialog.exec();
    });
}

OfxLibrary& MainWindow::pluginLibrary() {
    if (!plugins_) {
        plugins_ = new OfxLibrary(this);
        plugins_->setChangedHandler([this] {
            // Graphs with nodes that were unknown until now show them.
            effectsPanel_->reloadLibrary();
            refreshViewersAfterPipelineChange();
            statusBar()->showMessage(tr("The OpenFX plugins have been read."), 4000);
        });
    }
    return *plugins_;
}

void MainWindow::loadPlugins() { pluginLibrary().scan(); }
