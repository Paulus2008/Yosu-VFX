#include "CryptomattePanel.h"

#include "App/Theme/UiMetrics.h"

#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QSignalBlocker>
#include <QToolButton>

#include <algorithm>

CryptomattePanel::CryptomattePanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("cryptomattePanel"));
    auto* layout = new QGridLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    set_ = new QComboBox(this);
    set_->setObjectName(QStringLiteral("cryptoSet"));
    set_->setToolTip(tr("The ids the file holds: by object, material or asset"));
    set_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    set_->setMinimumContentsLength(8);
    objects_ = new QListWidget(this);
    objects_->setObjectName(QStringLiteral("cryptoObjects"));
    objects_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    objects_->setToolTip(tr("The objects in the matte. Pick Object in the viewer: a click takes one, Shift + click adds or removes it."));
    objects_->setMinimumHeight(UiMetrics::scaled(font(), 4.0));
    name_ = new QLineEdit(this);
    name_->setObjectName(QStringLiteral("cryptoName"));
    name_->setPlaceholderText(tr("Add by name"));
    name_->setToolTip(tr("The full name of the object in the 3D scene, then Enter"));
    const auto button = [this](const char* name, const QString& text) {
        auto* made = new QToolButton(this);
        made->setObjectName(QLatin1String(name));
        made->setText(text);
        return made;
    };
    remove_ = button("cryptoRemove", tr("Remove"));
    clear_ = button("cryptoClear", tr("Clear"));
    layout->addWidget(new QLabel(tr("Matte from"), this), 0, 0);
    layout->addWidget(set_, 0, 1);
    layout->addWidget(objects_, 1, 0, 1, 2);
    layout->addWidget(name_, 2, 0, 1, 2);
    auto* row = new QHBoxLayout;
    row->addWidget(remove_);
    row->addWidget(clear_);
    row->addStretch(1);
    layout->addLayout(row, 3, 0, 1, 2);
    layout->setColumnStretch(1, 1);

    connect(set_, &QComboBox::activated, this, [this] {
        if (set_->currentText() != selection_.set) {
            selection_ = {set_->currentText(), {}}; // ids of another set mean nothing here
            changed();
        }
    });
    connect(name_, &QLineEdit::returnPressed, this, [this] {
        const QString name = name_->text().trimmed();
        const std::vector<std::uint32_t> ids = selection_.ids();
        if (!name.isEmpty() && std::find(ids.begin(), ids.end(), Cryptomatte::idOf(name)) == ids.end()) {
            selection_.toggle({Cryptomatte::idOf(name), name});
            changed();
        }
        name_->clear();
    });
    connect(remove_, &QToolButton::clicked, this, [this] {
        std::vector<Cryptomatte::Selection::Object> kept;
        for (int row = 0; row < objects_->count(); ++row) {
            if (!objects_->item(row)->isSelected()) {
                kept.push_back(selection_.objects[static_cast<std::size_t>(row)]);
            }
        }
        if (kept.size() != selection_.objects.size()) {
            selection_.objects = std::move(kept);
            changed();
        }
    });
    connect(clear_, &QToolButton::clicked, this, [this] {
        selection_.objects.clear();
        changed();
    });
}

void CryptomattePanel::setNode(const QString& selection, const QStringList& layers) {
    selection_ = Cryptomatte::Selection::parse(selection);
    QStringList sets = Cryptomatte::setsOf(layers);
    if (!selection_.set.isEmpty() && !sets.contains(selection_.set)) {
        sets.append(selection_.set);
    }
    if (selection_.set.isEmpty() && !sets.isEmpty()) {
        // A new node starts with the first; after the panel is shown as a whole.
        selection_.set = sets.front();
        QMetaObject::invokeMethod(this, [this] { changed(); }, Qt::QueuedConnection);
    }
    const QSignalBlocker blocker(set_);
    set_->clear();
    set_->addItems(sets);
    set_->setCurrentIndex(static_cast<int>(sets.indexOf(selection_.set)));
    showObjects();
}

void CryptomattePanel::showObjects() {
    objects_->clear();
    for (const Cryptomatte::Selection::Object& object : selection_.objects) {
        objects_->addItem(object.label());
    }
    remove_->setEnabled(!selection_.objects.empty());
    clear_->setEnabled(!selection_.objects.empty());
}

void CryptomattePanel::changed() {
    showObjects();
    if (changedHandler_) {
        changedHandler_(selection_.toString());
    }
}
