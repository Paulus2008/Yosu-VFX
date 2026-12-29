#include "CompositionWindow.h"

#include "EffectsPanel.h"

#include <QCloseEvent>
#include <QLabel>
#include <QSettings>
#include <QVBoxLayout>

namespace {
const QString GeometryKey = QStringLiteral("workspace/compositionGeometry");
}

CompositionWindow::CompositionWindow(QWidget* parent)
    : QWidget(parent, Qt::Window | Qt::Tool) {
    setObjectName(QStringLiteral("compositionWindow"));
    setAttribute(Qt::WA_DeleteOnClose, false);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(2);
    header_ = new QLabel(this);
    header_->setObjectName(QStringLiteral("compositionHeader"));
    header_->setWordWrap(true);
    header_->setStyleSheet(QStringLiteral("color: #9aa4ad;"));
    panel_ = new EffectsPanel(this);
    panel_->setObjectName(QStringLiteral("compositionPanel"));
    layout->addWidget(header_);
    layout->addWidget(panel_, 1);
    setClipName({});
}

void CompositionWindow::setClipName(const QString& name) {
    setWindowTitle(name.isEmpty() ? tr("Composition") : tr("Composition - %1").arg(name));
    header_->setText(name.isEmpty()
                         ? tr("No clip at the playhead: move the playhead onto a video clip.")
                         : tr("Composition of %1: Media In through the nodes into Media Out; "
                              "Media Out is what the viewer and the export show.")
                               .arg(name));
}

void CompositionWindow::open() {
    if (!restored_) {
        restored_ = true;
        const QByteArray geometry = QSettings().value(GeometryKey).toByteArray();
        if (geometry.isEmpty() || !restoreGeometry(geometry)) {
            resize(1100, 680);
        }
    }
    show();
    raise();
    activateWindow();
}

void CompositionWindow::closeEvent(QCloseEvent* event) {
    saveGeometryLater();
    QWidget::closeEvent(event);
}

void CompositionWindow::moveEvent(QMoveEvent* event) {
    QWidget::moveEvent(event);
    saveGeometryLater();
}

void CompositionWindow::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    saveGeometryLater();
}

void CompositionWindow::saveGeometryLater() {
    if (restored_ && isVisible()) {
        QSettings().setValue(GeometryKey, saveGeometry());
    }
}
