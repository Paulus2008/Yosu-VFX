#include "SoundBrowser.h"

#include "../Theme/MatchDelegate.h"
#include "backend/Audio/Library/SoundSearch.h"
#include "backend/Audio/Playback/AudioMixer.h"

#include <QComboBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QSignalBlocker>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {

constexpr int SoundRole = Qt::UserRole; // index into SoundCatalog
constexpr int StopCheckMs = 100;
constexpr int PreviewLoops = 16; // a loop that nobody stops

bool isSound(const QTreeWidgetItem* item) { return item->data(0, SoundRole).isValid(); }

} // namespace

// Gives the files of its sounds away as any file manager does.
class SoundBrowser::Tree final : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;

protected:
    QStringList mimeTypes() const override { return {QStringLiteral("text/uri-list")}; }
    QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override {
        QList<QUrl> files;
        for (const QTreeWidgetItem* item : items) {
            if (isSound(item)) {
                files.append(QUrl::fromLocalFile(soundPath(SoundCatalog[item->data(0, SoundRole).toUInt()])));
            }
        }
        if (files.isEmpty()) {
            return nullptr;
        }
        auto* data = new QMimeData;
        data->setUrls(files);
        return data;
    }
};

SoundBrowser::SoundBrowser(QWidget* parent)
    : QWidget(parent), field_(new QLineEdit(this)), group_(new QComboBox(this)), kind_(new QComboBox(this)), tree_(new Tree(this)), note_(new QLabel(this)) {
    setObjectName(QStringLiteral("soundBrowser"));
    field_->setObjectName(QStringLiteral("soundSearch"));
    field_->setPlaceholderText(tr("Search sounds and music …"));
    field_->setToolTip(tr("What it sounds like or what it is for, in English or German: rain city, gewitter, "
                          "unheimliches flüstern.\nAlso: loop, oneshot, <3s, 5-10s, 120bpm, -rain (without).\n"
                          "Enter plays the marked one, Up / Down choose another one, Esc shows all."));
    field_->setClearButtonEnabled(true);
    field_->addAction(QIcon(QStringLiteral(":/workspace/search.svg")), QLineEdit::LeadingPosition);
    field_->installEventFilter(this);
    group_->setObjectName(QStringLiteral("soundGroup"));
    group_->addItem(tr("All categories"));
    for (int group = 0; group < SoundGroups; ++group) {
        group_->addItem(QString::fromLatin1(groupLabel(static_cast<SoundGroup>(group))), group);
    }
    kind_->setObjectName(QStringLiteral("soundKind"));
    kind_->addItem(tr("All types"));
    kind_->addItem(tr("Loops"), true);
    kind_->addItem(tr("One-shots"), false);
    for (QComboBox* combo : {group_, kind_}) {
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(8);
    }
    tree_->setObjectName(QStringLiteral("soundTree"));
    tree_->setColumnCount(2);
    tree_->setHeaderHidden(true);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree_->setItemDelegate(new MatchDelegate(tree_));
    tree_->setDragEnabled(true);
    tree_->setDragDropMode(QAbstractItemView::DragOnly);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    note_->setObjectName(QStringLiteral("soundNote"));
    note_->setWordWrap(true);
    missing_ = static_cast<int>(std::count_if(SoundCatalog.begin(), SoundCatalog.end(), [](const CatalogSound& sound) { return !QFileInfo::exists(soundPath(sound)); }));
    auto* filters = new QHBoxLayout;
    filters->addWidget(group_, 3);
    filters->addWidget(kind_, 2);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    layout->addWidget(field_);
    layout->addLayout(filters);
    layout->addWidget(tree_, 1);
    layout->addWidget(note_);
    connect(field_, &QLineEdit::textChanged, this, [this] { fill(); });
    for (QComboBox* combo : {group_, kind_}) {
        connect(combo, &QComboBox::currentIndexChanged, this, [this] { fill(); });
    }
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this] { showNote(); });
    connect(tree_, &QTreeWidget::itemClicked, this, [this](const QTreeWidgetItem* item) {
        if (isSound(item) && !item->isDisabled()) {
            toggle(static_cast<int>(item->data(0, SoundRole).toUInt()));
        }
    });
    fill();
}

void SoundBrowser::fill() {
    const QString query = field_->text().trimmed();
    SoundSearch::Filter filter;
    if (const QVariant group = group_->currentData(); group.isValid()) {
        filter.group = static_cast<SoundGroup>(group.toInt());
    }
    if (const QVariant loops = kind_->currentData(); loops.isValid()) {
        filter.loops = loops.toBool();
    }
    const std::vector<SoundSearch::Match> matches = SoundSearch::instance().find(query, filter);
    found_ = static_cast<int>(matches.size());
    const QSignalBlocker blocker(tree_);
    tree_->setUpdatesEnabled(false);
    tree_->clear();
    const auto add = [this](QTreeWidgetItem* parent, std::size_t index) {
        const CatalogSound& sound = SoundCatalog[index];
        const auto seconds = static_cast<double>(sound.seconds);
        const QString length = seconds < 60.0 ? tr("%1 s").arg(seconds, 0, 'f', seconds < 1.0 ? 2 : seconds < 10.0 ? 1 : 0)
                                              : QStringLiteral("%1:%2").arg(static_cast<int>(seconds) / 60).arg(static_cast<int>(seconds) % 60, 2, 10, QLatin1Char('0'));
        const QStringList texts{QString::fromUtf8(sound.name), sound.loops ? tr("%1 loop").arg(length) : length};
        auto* item = parent ? new QTreeWidgetItem(parent, texts) : new QTreeWidgetItem(tree_, texts);
        item->setData(0, SoundRole, static_cast<uint>(index));
        item->setToolTip(0, QString::fromUtf8(sound.about) + QStringLiteral("\n\n") +
                                (sound.part != MusicPart::Mix ? tr("One stem of the track; its four stems at the same place are the whole track.\n") : QString()) +
                                tr("Click: play or stop. Drag onto an audio track: a new clip."));
        if (missing_ > 0 && !QFileInfo::exists(soundPath(sound))) {
            item->setFlags(Qt::NoItemFlags);
        }
        return item;
    };
    std::array<QTreeWidgetItem*, SoundGroups> groups{};
    for (int group = 0; query.isEmpty() && group < SoundGroups; ++group) {
        if (!filter.group || *filter.group == static_cast<SoundGroup>(group)) {
            QTreeWidgetItem*& item = groups[static_cast<std::size_t>(group)];
            item = new QTreeWidgetItem(tree_, {QString::fromLatin1(groupLabel(static_cast<SoundGroup>(group)))});
            item->setFlags(Qt::ItemIsEnabled);
            item->setExpanded(true);
        }
    }
    QTreeWidgetItem* track = nullptr;
    for (const SoundSearch::Match& match : matches) {
        const CatalogSound& sound = SoundCatalog[match.sound];
        QTreeWidgetItem* parent = nullptr;
        if (query.isEmpty()) { // by group, stems under their track
            parent = sound.part == MusicPart::Mix ? groups[static_cast<std::size_t>(sound.group)] : track;
        }
        QTreeWidgetItem* const item = add(parent, match.sound);
        item->setData(0, MatchDelegate::LettersRole, QVariant::fromValue(match.letters));
        item->setData(0, MatchDelegate::WordRole, match.word);
        if (sound.part == MusicPart::Mix) {
            track = item;
            for (std::size_t part = 1; isMusic(sound.group) && !query.isEmpty() && part < MusicParts; ++part) {
                add(item, match.sound + part);
            }
        }
    }
    for (QTreeWidgetItem* const group : groups) { // "One-shots" leaves no music
        if (group && group->childCount() == 0) {
            delete group;
        }
    }
    if (!query.isEmpty() && tree_->topLevelItemCount() > 0) {
        tree_->setCurrentItem(tree_->topLevelItem(0));
        tree_->scrollToTop();
    }
    tree_->setUpdatesEnabled(true);
    showPlaying();
    showNote();
}

// What is marked, or how to go on.
void SoundBrowser::showNote() {
    const QString query = field_->text().trimmed();
    const bool none = found_ == 0;
    field_->setStyleSheet(none ? QLatin1String(MatchDelegate::NothingField) : QString());
    note_->setStyleSheet(QLatin1String(none ? MatchDelegate::NothingText : MatchDelegate::StatusText));
    const QTreeWidgetItem* const item = tree_->currentItem();
    if (none) {
        note_->setText(tr("Nothing fits. Fewer words or another category may help; Esc shows all."));
    } else if (missing_ > 0) {
        note_->setText(tr("%1 sounds are missing beside the program (resources/audio/library).").arg(missing_));
    } else if (item && isSound(item)) {
        const CatalogSound& sound = SoundCatalog[item->data(0, SoundRole).toUInt()];
        QStringList facts;
        if (!query.isEmpty()) {
            facts.push_back(found_ == 1 ? tr("1 found") : tr("%1 found").arg(found_));
        }
        facts.push_back(QString::fromLatin1(groupLabel(sound.group)));
        if (sound.tempo > 0) {
            facts.push_back(tr("%1 BPM").arg(sound.tempo));
        }
        note_->setText(facts.join(QStringLiteral(" · ")) + QLatin1Char('\n') + QString::fromUtf8(sound.about));
    } else {
        note_->setText(tr("%1 sounds. Click to listen, drag onto an audio track to use it.").arg(found_));
    }
}

bool SoundBrowser::eventFilter(QObject* watched, QEvent* event) {
    if (watched == field_ && event->type() == QEvent::KeyPress) {
        switch (static_cast<const QKeyEvent*>(event)->key()) {
        case Qt::Key_Up: step(-1); return true;
        case Qt::Key_Down: step(1); return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            if (const QTreeWidgetItem* const item = tree_->currentItem(); item && isSound(item) && !item->isDisabled()) {
                toggle(static_cast<int>(item->data(0, SoundRole).toUInt()));
            }
            return true;
        case Qt::Key_Escape:
            if (field_->text().isEmpty() && group_->currentIndex() == 0 && kind_->currentIndex() == 0) {
                break;
            }
            group_->setCurrentIndex(0);
            kind_->setCurrentIndex(0);
            field_->clear();
            return true;
        default: break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

// To the next sound that is shown; past the end it goes round.
void SoundBrowser::step(int direction) {
    const auto next = [&](QTreeWidgetItem* item) {
        QTreeWidgetItem* to = item ? (direction > 0 ? tree_->itemBelow(item) : tree_->itemAbove(item)) : nullptr;
        if (!to) {
            to = tree_->topLevelItem(direction > 0 ? 0 : tree_->topLevelItemCount() - 1);
        }
        return to;
    };
    QTreeWidgetItem* item = next(tree_->currentItem());
    for (int tries = 0; item && !isSound(item) && tries < SoundGroups; ++tries) {
        item = next(item);
    }
    if (item) {
        tree_->setCurrentItem(item);
        tree_->scrollToItem(item);
    }
}

SoundBrowser::~SoundBrowser() = default;

void SoundBrowser::toggle(int sound) {
    const bool again = sound == playing_;
    stopPreview();
    if (again) {
        return;
    }
    if (previewHandler_) {
        previewHandler_();
    }
    if (!player_) {
        player_ = std::make_unique<AudioMixer>();
        auto* watch = new QTimer(this);
        watch->setInterval(StopCheckMs);
        connect(watch, &QTimer::timeout, this, [this] {
            if (playing_ < 0) {
                return;
            }
            const CatalogSound& sound = SoundCatalog[static_cast<std::size_t>(playing_)];
            if (player_->positionUs() > static_cast<qint64>(sound.seconds * 1e6F) * (sound.loops ? PreviewLoops : 1)) {
                stopPreview();
            }
        });
        watch->start();
    }
    const CatalogSound& chosen = SoundCatalog[static_cast<std::size_t>(sound)];
    const double rate = player_->frameRate().framesPerSecond();
    std::vector<AudioMixerClip> clips(chosen.loops ? PreviewLoops : 1);
    for (std::size_t round = 0; round < clips.size(); ++round) {
        AudioMixerClip& clip = clips[round];
        clip.id = static_cast<int>(round);
        clip.trackId = 0;
        clip.sourcePath = soundPath(chosen);
        clip.startFrame = std::llround(static_cast<double>(round) * static_cast<double>(chosen.seconds) * rate);
        clip.durationFrames = std::llround(static_cast<double>(round + 1) * static_cast<double>(chosen.seconds) * rate) - clip.startFrame + (chosen.loops ? 0 : 1);
    }
    player_->setClips(clips);
    player_->start(0);
    playing_ = sound;
    showPlaying();
}

void SoundBrowser::stopPreview() {
    if (playing_ >= 0) {
        player_->stop();
        playing_ = -1;
        showPlaying();
    }
}

void SoundBrowser::showPlaying() {
    const QIcon play(QStringLiteral(":/workspace/play.svg"));
    const QIcon stop(QStringLiteral(":/workspace/stop.svg"));
    for (QTreeWidgetItemIterator each(tree_); *each; ++each) {
        if (isSound(*each)) {
            const bool on = static_cast<int>((*each)->data(0, SoundRole).toUInt()) == playing_;
            (*each)->setIcon(0, on ? stop : play);
        }
    }
}
