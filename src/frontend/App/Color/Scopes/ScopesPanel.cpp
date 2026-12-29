#include "ScopesPanel.h"

#include "App/Workspace/ScrollPanel.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include <utility>

namespace {

// The reference still, fitted into the widget with its aspect ratio.
class StillView final : public QWidget {
public:
    explicit StillView(QWidget* parent) : QWidget(parent) {
        setObjectName(QStringLiteral("scopeReferencePicture"));
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMinimumSize(120, 68);
    }
    void setPicture(QImage picture) {
        picture_ = std::move(picture);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), palette().color(QPalette::Base));
        if (picture_.isNull()) {
            return;
        }
        const QSize size = picture_.size().scaled(this->size(), Qt::KeepAspectRatio);
        const QRect target(QPoint((width() - size.width()) / 2, (height() - size.height()) / 2),
                           size);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target, picture_);
    }

private:
    QImage picture_;
};

} // namespace

ScopesPanel::ScopesPanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("scopesPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 6, 8, 8);
    layout->setSpacing(6);

    auto* barRow = new QWidget(this);
    auto* bar = new QHBoxLayout(barRow);
    bar->setContentsMargins(0, 0, 0, 0);
    kind_ = new QComboBox(this);
    kind_->setObjectName(QStringLiteral("scopeKind"));
    kind_->addItems({tr("Waveform"), tr("RGB Parade"), tr("Histogram"), tr("Vectorscope"), tr("CIE Chromaticity")}); // ScopeView::Kind
    signal_ = new QComboBox(this);
    signal_->setObjectName(QStringLiteral("scopeSignal"));
    signal_->addItems({tr("Output"), tr("Working space")});
    signal_->setToolTip(tr("Output: after the view transform and the legalizer. Working space: the float values below it, never clamped"));
    scale_ = new QComboBox(this);
    scale_->setObjectName(QStringLiteral("scopeScale"));
    scale_->addItems({tr("IRE (%)"), tr("PQ 10,000 nits"), tr("HLG 1000 nits"), tr("ACEScct")}); // ScopeScale
    scale_->setToolTip(tr("Scale of the scopes: the signal itself, or its light on the ST.2084, HLG or ACEScct curve"));
    limit_ = new QComboBox(this);
    limit_->setObjectName(QStringLiteral("scopeLimit"));
    limit_->setToolTip(tr("Broadcast legalizer of the timeline, in the viewer, the scopes and the export"));
    for (int limit = 0; limit < SignalLimits; ++limit) {
        limit_->addItem(signalLimitLabel(static_cast<SignalLimit>(limit)));
    }
    auto* grab = new QPushButton(tr("Grab Still"), this);
    grab->setObjectName(QStringLiteral("scopeGrabStill"));
    grab->setToolTip(tr("Keep the viewer picture as a reference still (this session)"));
    reference_ = new QComboBox(this);
    reference_->setObjectName(QStringLiteral("scopeReference"));
    reference_->setToolTip(tr("Reference still shown under the live scope"));
    reference_->addItem(tr("No Reference"));
    removeStill_ = new QPushButton(tr("Remove"), this);
    removeStill_->setObjectName(QStringLiteral("scopeRemoveStill"));
    removeStill_->setToolTip(tr("Remove the reference still"));
    for (QComboBox* combo : {kind_, signal_, scale_, limit_}) {
        bar->addWidget(combo);
    }
    bar->addStretch(1);
    bar->addWidget(grab);
    bar->addWidget(reference_, 1);
    bar->addWidget(removeStill_);
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, barRow, this));

    live_ = new ScopeView(this);
    live_->setObjectName(QStringLiteral("scopeLive"));
    layout->addWidget(live_, 3);

    referenceArea_ = new QWidget(this);
    referenceArea_->setObjectName(QStringLiteral("scopeReferenceArea"));
    auto* referenceLayout = new QVBoxLayout(referenceArea_);
    referenceLayout->setContentsMargins(0, 0, 0, 0);
    referenceLayout->setSpacing(4);
    referenceTitle_ = new QLabel(referenceArea_);
    referenceTitle_->setObjectName(QStringLiteral("scopeReferenceTitle"));
    referenceTitle_->setWordWrap(true);
    referenceLayout->addWidget(referenceTitle_);
    auto* referenceRow = new QHBoxLayout;
    auto* picture = new StillView(referenceArea_);
    referencePicture_ = picture;
    referenceScope_ = new ScopeView(referenceArea_);
    referenceScope_->setObjectName(QStringLiteral("scopeReferenceView"));
    referenceRow->addWidget(picture, 2);
    referenceRow->addWidget(referenceScope_, 3);
    referenceLayout->addLayout(referenceRow, 1);
    layout->addWidget(referenceArea_, 2);

    timer_ = new QTimer(this);
    timer_->setInterval(RefreshMs);
    connect(timer_, &QTimer::timeout, this, [this] { refresh(); });
    connect(kind_, &QComboBox::currentIndexChanged, this, [this](int index) {
        live_->setKind(static_cast<ScopeView::Kind>(index));
        referenceScope_->setKind(static_cast<ScopeView::Kind>(index));
    });
    for (QComboBox* combo : {signal_, scale_}) {
        connect(combo, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    }
    connect(limit_, &QComboBox::activated, this, [this](int index) {
        if (host_.setLimit) {
            host_.setLimit(static_cast<SignalLimit>(index));
        }
    });
    connect(grab, &QPushButton::clicked, this, [this] { grabStill(); });
    connect(reference_, &QComboBox::currentIndexChanged, this, [this] { showReference(); });
    connect(removeStill_, &QPushButton::clicked, this, [this] { removeReference(); });
    showReference();
}

void ScopesPanel::setHost(Host host) { host_ = std::move(host); }

void ScopesPanel::setLimit(SignalLimit limit) { limit_->setCurrentIndex(static_cast<int>(limit)); }

ScopeRequest ScopesPanel::request() const {
    ScopeRequest request;
    request.working = signal_->currentIndex() == 1;
    request.setup.scale = static_cast<ScopeScale>(scale_->currentIndex());
    if (host_.signal) {
        request.setup.signal = host_.signal(request.working);
    }
    return request;
}

void ScopesPanel::refresh() {
    if (!host_.measure) {
        return;
    }
    if (std::optional<VideoScopes> scopes = host_.measure(request())) {
        live_->setScopes(std::move(*scopes));
    }
}

bool ScopesPanel::grabStill() {
    const QImage picture = host_.picture ? host_.picture(StillWidth) : QImage();
    if (picture.isNull()) {
        return false;
    }
    Still still;
    still.label = host_.stillLabel ? host_.stillLabel() : QString();
    if (still.label.isEmpty()) {
        still.label = tr("Still %1").arg(stills_.size() + 1);
    }
    still.picture = picture;
    // As the live scope shows it; before its first measurement from the picture.
    still.scopes = live_->scopes();
    if (still.scopes.isEmpty()) {
        ScopeRequest shown = request();
        shown.setup.signal = host_.signal ? host_.signal(false) : VideoSignal();
        still.scopes = VideoScopes::measure(picture, shown.setup);
    }
    stills_.push_back(std::move(still));
    reference_->addItem(stills_.back().label);
    reference_->setCurrentIndex(reference_->count() - 1);
    return true;
}

void ScopesPanel::showReference() {
    // Item 0 is "No Reference"; item i is still i - 1.
    const int index = reference_->currentIndex() - 1;
    const bool shown = index >= 0 && index < stillCount();
    referenceArea_->setVisible(shown);
    removeStill_->setEnabled(shown);
    if (!shown) {
        return;
    }
    const Still& still = stills_[static_cast<std::size_t>(index)];
    referenceTitle_->setText(tr("Reference: %1").arg(still.label));
    static_cast<StillView*>(referencePicture_)->setPicture(still.picture);
    referenceScope_->setScopes(still.scopes);
}

void ScopesPanel::removeReference() {
    const int index = reference_->currentIndex() - 1;
    if (index < 0 || index >= stillCount()) {
        return;
    }
    stills_.erase(stills_.begin() + index);
    const QSignalBlocker blocker(reference_);
    reference_->removeItem(index + 1);
    reference_->setCurrentIndex(0);
    showReference();
}

void ScopesPanel::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    refresh();
    timer_->start();
}

void ScopesPanel::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    timer_->stop();
}
