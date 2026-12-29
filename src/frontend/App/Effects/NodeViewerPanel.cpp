#include "NodeViewerPanel.h"

#include "App/Theme/UiMetrics.h"
#include "App/Workspace/ScrollPanel.h"

#include "EffectNodeGraph.h"
#include "App/Viewer/ImageViewer.h"
#include "App/Viewer/SceneViewport.h"

#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMimeData>
#include <QPushButton>
#include <QSignalBlocker>
#include <QToolButton>
#include <QStackedWidget>
#include <QTextDocumentFragment>
#include <QVBoxLayout>

NodeViewerPanel::NodeViewerPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("nodeViewer"));
    setAcceptDrops(true);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);

    // A long node name scrolls with the buttons instead of holding the
    // splitter between the two viewports.
    auto* headerRow = new QWidget(this);
    auto* header = new QHBoxLayout(headerRow);
    header->setContentsMargins(0, 0, 0, 0);
    title_ = new QLabel(this);
    title_->setObjectName(QStringLiteral("nodeViewerTitle"));
    QFont bold = title_->font();
    bold.setBold(true);
    title_->setFont(bold);
    header->addWidget(title_, 1);
    infoToggle_ = new QToolButton(this);
    infoToggle_->setObjectName(QStringLiteral("nodeViewerInfoToggle"));
    infoToggle_->setText(tr("Info"));
    infoToggle_->setCheckable(true);
    infoToggle_->setChecked(true);
    infoToggle_->setToolTip(tr("Show or hide the node's info lines below the picture."));
    connect(infoToggle_, &QToolButton::toggled, this, [this](bool shown) { setInfoVisible(shown); });
    header->addWidget(infoToggle_);
    clear_ = new QPushButton(tr("Clear"), this);
    clear_->setObjectName(QStringLiteral("nodeViewerClear"));
    clear_->setToolTip(tr("Show no node in the Node Viewer."));
    connect(clear_, &QPushButton::clicked, this, [this] {
        if (nodeHandler_) {
            nodeHandler_(EffectStack::Unconnected);
        }
    });
    header->addWidget(clear_);
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, headerRow, this));

    note_ = new QLabel(this);
    note_->setObjectName(QStringLiteral("nodeViewerNote"));
    note_->setWordWrap(true);
    layout->addWidget(note_);

    pages_ = new QStackedWidget(this);
    placeholder_ = new QLabel(pages_);
    placeholder_->setAlignment(Qt::AlignCenter);
    placeholder_->setWordWrap(true);
    viewer_ = new ImageViewer(pages_);
    viewer_->setObjectName(QStringLiteral("nodeViewerImage"));
    scene_ = new SceneViewport(pages_);
    scene_->setObjectName(QStringLiteral("nodeViewerScene"));
    placeholderPage_ = new ScrollPanel(ScrollPanel::Kind::Panel, placeholder_, pages_);
    pages_->addWidget(placeholderPage_);
    pages_->addWidget(viewer_);
    pages_->addWidget(scene_);
    layout->addWidget(pages_, 1);

    // Info lines: optional (Info in the header, x here), at most a few
    // lines high and scrolled when longer, so they never take the picture's
    // room or fix the panel's size.
    infoBox_ = new QFrame(this);
    infoBox_->setObjectName(QStringLiteral("nodeViewerInfoBox"));
    auto* infoLayout = new QHBoxLayout(infoBox_);
    infoLayout->setContentsMargins(0, 0, 0, 0);
    infoLayout->setSpacing(2);
    info_ = new QLabel(infoBox_);
    info_->setObjectName(QStringLiteral("nodeViewerInfo"));
    info_->setTextFormat(Qt::RichText);
    info_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    info_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    auto* scroll = new ScrollPanel(ScrollPanel::Kind::Panel, info_, infoBox_);
    scroll->setMinimumWidth(UiMetrics::scaled(font(), UiMetrics::RowWidth));
    scroll->setMaximumHeight(UiMetrics::scaled(font(), 7.5));
    scroll->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    infoLayout->addWidget(scroll, 1);
    auto* close = new QToolButton(infoBox_);
    close->setObjectName(QStringLiteral("nodeViewerInfoClose"));
    close->setText(QStringLiteral("\u00d7"));
    close->setAutoRaise(true);
    close->setToolTip(tr("Hide the info lines (Info in the header shows them again)."));
    connect(close, &QToolButton::clicked, this, [this] { setInfoVisible(false); });
    infoLayout->addWidget(close, 0, Qt::AlignTop);
    layout->addWidget(infoBox_);
    showEmpty();
}

void NodeViewerPanel::setNodeHandler(std::function<void(int)> handler) {
    nodeHandler_ = std::move(handler);
}

void NodeViewerPanel::setInfoHandler(std::function<void(bool)> handler) {
    infoHandler_ = std::move(handler);
}

void NodeViewerPanel::setInfoVisible(bool visible) {
    const bool changed = visible != infoVisible_;
    infoVisible_ = visible;
    {
        const QSignalBlocker blocker(infoToggle_);
        infoToggle_->setChecked(visible);
    }
    infoBox_->setVisible(visible && !infoHtml_.isEmpty());
    if (visible) {
        info_->setText(infoHtml_); // kept up to date only while shown
    }
    if (changed && infoHandler_) {
        infoHandler_(visible);
    }
}

bool NodeViewerPanel::infoVisible() const {
    return infoVisible_;
}

void NodeViewerPanel::setPage(QWidget* page) {
    pages_->setCurrentWidget(page);
}

void NodeViewerPanel::showEmpty() {
    title_->setText(tr("Node Viewer"));
    note_->clear();
    note_->hide();
    setInfo({});
    clear_->setEnabled(false);
    placeholder_->setText(tr("Drag a node out of the graph and drop it here (or right-click a node: View in Node "
                             "Viewer) to see its picture, its tools and its state. The other viewport keeps the "
                             "render output."));
    setPage(placeholderPage_);
}

void NodeViewerPanel::showPicture(const QString& title, const QString& note) {
    title_->setText(title);
    note_->setText(note);
    note_->setVisible(!note.isEmpty());
    clear_->setEnabled(true);
    setPage(viewer_);
}

void NodeViewerPanel::showScene(const QString& title, const QString& note, std::shared_ptr<const SceneRecipe> recipe, ScenePictures pictures) {
    title_->setText(title);
    note_->setText(note);
    note_->setVisible(!note.isEmpty());
    clear_->setEnabled(true);
    scene_->setRecipe(std::move(recipe), std::move(pictures));
    setPage(scene_);
}

void NodeViewerPanel::showNothing(const QString& title, const QString& note) {
    title_->setText(title);
    note_->setText(note);
    note_->setVisible(!note.isEmpty());
    clear_->setEnabled(true);
    placeholder_->setText(note);
    setPage(placeholderPage_);
}

void NodeViewerPanel::setInfo(const std::vector<NodeInfoLine>& lines) {
    // Called for every shown frame: the label is only touched (a rich-text
    // layout and a relayout of the panel) when the lines change, and not
    // at all while hidden.
    if (lines == infoLines_) {
        return;
    }
    infoLines_ = lines;
    QString html = QStringLiteral("<table cellspacing='0' cellpadding='1'>");
    for (const NodeInfoLine& line : lines) {
        html += QStringLiteral("<tr><td style='color:#9aa0a8; padding-right:8px'>%1</td><td>%2</td></tr>")
                    .arg(line.label.toHtmlEscaped(), line.value.toHtmlEscaped());
    }
    html += QStringLiteral("</table>");
    infoHtml_ = lines.empty() ? QString() : html;
    if (infoVisible_) {
        info_->setText(infoHtml_);
    }
    infoBox_->setVisible(infoVisible_ && !infoHtml_.isEmpty());
}

QString NodeViewerPanel::title() const {
    return title_->text();
}

QString NodeViewerPanel::note() const {
    return note_->text();
}

QString NodeViewerPanel::infoText() const {
    return QTextDocumentFragment::fromHtml(infoHtml_).toPlainText();
}

bool NodeViewerPanel::showsPicture() const {
    return pages_->currentWidget() == viewer_;
}

bool NodeViewerPanel::showsScene() const {
    return pages_->currentWidget() == scene_;
}

void NodeViewerPanel::dragEnterEvent(QDragEnterEvent* event) {
    if (EffectNodeGraph::decodeNode(event->mimeData(), nullptr)) {
        event->acceptProposedAction();
    }
}

void NodeViewerPanel::dragMoveEvent(QDragMoveEvent* event) {
    if (EffectNodeGraph::decodeNode(event->mimeData(), nullptr)) {
        event->acceptProposedAction();
    }
}

void NodeViewerPanel::dropEvent(QDropEvent* event) {
    int endpoint = EffectStack::Unconnected;
    if (!EffectNodeGraph::decodeNode(event->mimeData(), &endpoint)) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    if (nodeHandler_) {
        nodeHandler_(endpoint);
    }
}
