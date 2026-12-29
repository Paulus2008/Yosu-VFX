#include "ConformDialog.h"

#include "App/Theme/UiMetrics.h"
#include "backend/Conform/ExchangeFormat.h"
#include "backend/Conform/OriginalProbe.h"
#include "backend/Footage/FootageReader.h"
#include "backend/ImageIO/MediaAddress.h"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QTableView>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

constexpr double Alike = 0.6; // less: probably another picture
constexpr int PictureHeight = 216;

QString foundBy(unsigned reasons) {
    QStringList parts;
    if (reasons & MediaMatcher::SamePath) {
        parts.append(ConformDialog::tr("path"));
    }
    if (reasons & MediaMatcher::SameTimecode) {
        parts.append(ConformDialog::tr("timecode"));
    }
    if (reasons & MediaMatcher::SameReel) {
        parts.append(ConformDialog::tr("reel"));
    }
    if (reasons & MediaMatcher::SameName) {
        parts.append(ConformDialog::tr("name"));
    }
    return parts.join(QStringLiteral(", "));
}

bool sameSource(const ExchangeClip& a, const ExchangeClip& b) { return a.file == b.file && a.reel == b.reel && a.name == b.name; }

} // namespace

// A row per clip: what the list says and which file was chosen for it.
class ConformModel final : public QAbstractTableModel {
public:
    enum Column { Record, Track, Name, Reel, Source, File, FoundBy, Picture, Columns };
    static constexpr int Offline = -1;
    static constexpr int Undecided = -2; // several fit

    ExchangeTimeline timeline;
    std::vector<MediaMatcher::Original> originals;
    std::vector<MediaMatcher::Match> matches;
    std::vector<int> choice;       // index into originals, Offline or Undecided
    std::vector<double> likeness;  // to the reference; below 0: not compared

    void reset(bool onlyOpen) {
        beginResetModel();
        rows_.clear();
        for (int clip = 0; clip < static_cast<int>(choice.size()); ++clip) {
            const double like = likeness[static_cast<std::size_t>(clip)];
            if (!onlyOpen || choice[static_cast<std::size_t>(clip)] < 0 || (like >= 0.0 && like < Alike)) {
                rows_.push_back(clip);
            }
        }
        endResetModel();
    }
    int clipOf(int row) const { return row >= 0 && row < static_cast<int>(rows_.size()) ? rows_[static_cast<std::size_t>(row)] : -1; }
    void changed() { emit dataChanged(index(0, 0), index(rowCount() - 1, Columns - 1)); }
    const MediaMatcher::Original* originalOf(int clip) const {
        const int chosen = clip >= 0 ? choice[static_cast<std::size_t>(clip)] : Offline;
        return chosen >= 0 ? &originals[static_cast<std::size_t>(chosen)] : nullptr;
    }
    bool isPicture(int clip) const { return !timeline.tracks[static_cast<std::size_t>(timeline.clips[static_cast<std::size_t>(clip)].track)].audio; }

    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : static_cast<int>(rows_.size()); }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : Columns; }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole) {
            return {};
        }
        if (orientation == Qt::Vertical) {
            return clipOf(section) + 1;
        }
        const QString names[] = {ConformDialog::tr("Timeline"), ConformDialog::tr("Track"), ConformDialog::tr("Clip"), ConformDialog::tr("Reel"),
                                 ConformDialog::tr("Source"), ConformDialog::tr("Original"), ConformDialog::tr("Found by"), ConformDialog::tr("Picture")};
        return names[section];
    }
    QVariant data(const QModelIndex& index, int role) const override {
        const int clip = clipOf(index.row());
        if (clip < 0) {
            return {};
        }
        const auto at = static_cast<std::size_t>(clip);
        const int chosen = choice[at];
        const bool strange = likeness[at] >= 0.0 && likeness[at] < Alike;
        if (role == Qt::ForegroundRole && ((index.column() == File && chosen < 0) || (index.column() == Picture && strange))) {
            return QColor(224, 108, 90);
        }
        if (role == Qt::ToolTipRole && index.column() == File) {
            return chosen >= 0 ? originals[static_cast<std::size_t>(chosen)].path : timeline.clips[at].file;
        }
        return role == Qt::DisplayRole ? QVariant(textOf(clip, index.column())) : QVariant();
    }

private:
    QString textOf(int clip, int column) const {
        const auto at = static_cast<std::size_t>(clip);
        const ExchangeClip& each = timeline.clips[at];
        const TimecodeCount count{timeline.rate, timeline.dropFrame && usesDropFrame(timeline.rate), 0};
        switch (column) {
        case Record: return count.at(timeline.start + each.start);
        case Track: {
            const ExchangeTrack& track = timeline.tracks[static_cast<std::size_t>(each.track)];
            int number = 0; // pictures count from the bottom, sounds from the top
            for (int index = track.audio ? 0 : each.track; index < static_cast<int>(timeline.tracks.size()) && (!track.audio || index <= each.track); ++index) {
                number += timeline.tracks[static_cast<std::size_t>(index)].audio == track.audio ? 1 : 0;
            }
            return QStringLiteral("%1%2").arg(track.audio ? QLatin1Char('A') : QLatin1Char('V')).arg(number);
        }
        case Name: return each.name;
        case Reel: return each.reel;
        case Source: return count.at(Conform::relabel(each.fileStart.value_or(0), each.sourceRate, timeline.rate) + timeline.rate.nearestFrame(each.in));
        case File:
            return choice[at] >= 0 ? MediaAddress::displayName(originals[static_cast<std::size_t>(choice[at])].path)
                   : choice[at] == Undecided ? ConformDialog::tr("%n files fit", nullptr, static_cast<int>(matches[at].candidates.size()))
                                             : ConformDialog::tr("Offline");
        case FoundBy: {
            const auto& candidates = matches[at].candidates;
            const auto found = std::find_if(candidates.begin(), candidates.end(), [&](const auto& candidate) { return candidate.original == choice[at]; });
            return found == candidates.end() ? QString() : foundBy(found->reasons);
        }
        case Picture: return likeness[at] < 0.0 ? QString() : ConformDialog::tr("%1 %").arg(std::lround(likeness[at] * 100.0));
        default: return {};
        }
    }

    std::vector<int> rows_; // clips shown
};

// First and last picture of the original, and of the reference below it.
class PictureStrip final : public QWidget {
public:
    explicit PictureStrip(QWidget* parent) : QWidget(parent) {
        setObjectName(QStringLiteral("conformPictures"));
        setMinimumHeight(UiMetrics::scaled(font(), 9.0));
        setMinimumWidth(UiMetrics::scaled(font(), 24.0));
    }
    void show(const QImage (&pictures)[4], bool reference) {
        std::copy(std::begin(pictures), std::end(pictures), std::begin(pictures_));
        reference_ = reference;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        const QString names[] = {ConformDialog::tr("Original: first"), ConformDialog::tr("Original: last"), ConformDialog::tr("Reference: first"), ConformDialog::tr("Reference: last")};
        const int count = reference_ ? 4 : 2;
        const int line = UiMetrics::lineHeight(font());
        for (int index = 0; index < count; ++index) {
            const QRect tile(width() * index / count, 0, width() / count - line / 4, height());
            painter.setPen(palette().color(QPalette::Text));
            painter.drawText(tile, Qt::AlignTop | Qt::AlignHCenter, names[index]);
            const QRect area = tile.adjusted(0, line, 0, 0);
            painter.fillRect(area, palette().color(QPalette::Base));
            if (!pictures_[index].isNull()) {
                QRect place(QPoint(), pictures_[index].size().scaled(area.size(), Qt::KeepAspectRatio));
                place.moveCenter(area.center());
                painter.drawImage(place, pictures_[index]);
            }
        }
    }

private:
    QImage pictures_[4];
    bool reference_ = false;
};

ConformDialog::ConformDialog(Request request, QWidget* parent)
    : QDialog(parent), request_(std::move(request)), model_(std::make_unique<ConformModel>()), table_(new QTableView(this)), summary_(new QLabel(this)),
      onlyOpen_(new QCheckBox(tr("Only open questions"), this)), candidates_(new QComboBox(this)), strip_(new PictureStrip(this)), notes_(new QLabel(this)) {
    setObjectName(QStringLiteral("conformDialog"));
    setWindowTitle(tr("Conform Timeline"));
    auto* layout = new QVBoxLayout(this);
    summary_->setObjectName(QStringLiteral("conformSummary"));
    summary_->setWordWrap(true);
    layout->addWidget(summary_);
    layout->addWidget(onlyOpen_);
    table_->setObjectName(QStringLiteral("conformTable"));
    table_->setModel(model_.get());
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setWordWrap(false);
    table_->verticalHeader()->setDefaultSectionSize(UiMetrics::scaled(font(), 1.5));
    table_->horizontalHeader()->setStretchLastSection(true);
    const char* const widest[] = {"00:00:00:00", "Track", "A001C003_230101_R1AB", "A001R1AB", "00:00:00:00", "A001C003_230101_R1AB.mov", "timecode, reel, name", "Picture"};
    for (int column = 0; column < ConformModel::Columns; ++column) {
        table_->setColumnWidth(column, UiMetrics::textWidth(font(), QString::fromLatin1(widest[column])) + UiMetrics::scaled(font(), 1.0));
    }
    layout->addWidget(table_, 1);
    auto* row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("Original of the selected clips:"), this));
    candidates_->setObjectName(QStringLiteral("conformCandidates"));
    candidates_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    candidates_->setMinimumContentsLength(24);
    row->addWidget(candidates_, 1);
    layout->addLayout(row);
    layout->addWidget(strip_, 1);
    notes_->setObjectName(QStringLiteral("conformNotes"));
    notes_->setWordWrap(true);
    layout->addWidget(notes_);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    okButton_ = buttons->button(QDialogButtonBox::Ok);
    okButton_->setText(tr("Make Timeline"));
    auto* folder = buttons->addButton(tr("Search Folder..."), QDialogButtonBox::ActionRole);
    folder->setToolTip(tr("Looks for originals that are not in the Media Bin"));
    auto* reference = buttons->addButton(tr("Reference Film..."), QDialogButtonBox::ActionRole);
    reference->setToolTip(tr("A finished film of this cut: every picture is compared with it"));
    layout->addWidget(buttons);
    resize(UiMetrics::scaled(font(), 64.0), UiMetrics::scaled(font(), 42.0));

    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(onlyOpen_, &QCheckBox::toggled, this, [this](bool on) { model_->reset(on); });
    connect(folder, &QPushButton::clicked, this, [this] {
        if (const QString path = QFileDialog::getExistingDirectory(this, tr("Search Folder"), QFileInfo(request_.list).path()); !path.isEmpty()) {
            addFolder(path);
        }
    });
    connect(reference, &QPushButton::clicked, this, [this] {
        if (const QString path = QFileDialog::getOpenFileName(this, tr("Reference Film"), QFileInfo(request_.list).path()); !path.isEmpty()) {
            setReference(path);
        }
    });
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        showCandidates();
        showPictures();
    });
    connect(candidates_, &QComboBox::activated, this, [this](int index) { choose(candidates_->itemData(index).toInt()); });
    progress_.setInterval(100);
    connect(&progress_, &QTimer::timeout, this, [this] { summary_->setText(tr("Reading media ... %1").arg(files_.load())); });
    load([media = request_.media](const std::atomic<bool>&) { return media; }, true);
}

ConformDialog::~ConformDialog() = default;

const ExchangeTimeline& ConformDialog::timeline() const noexcept { return model_->timeline; }

std::vector<MediaMatcher::Original> ConformDialog::chosen() const {
    std::vector<MediaMatcher::Original> result(model_->choice.size());
    for (std::size_t clip = 0; clip < result.size(); ++clip) {
        if (const MediaMatcher::Original* original = model_->originalOf(static_cast<int>(clip))) {
            result[clip] = *original;
        }
    }
    return result;
}

void ConformDialog::addFolder(const QString& folder) {
    load([folder](const std::atomic<bool>& cancelled) { return OriginalProbe::filesIn(folder, cancelled); }, false);
}

// The files `files` names join the originals, then all is matched again.
void ConformDialog::load(std::function<QStringList(const std::atomic<bool>&)> files, bool readList) {
    files_ = 0;
    okButton_->setEnabled(false);
    progress_.start();
    // Copies of its own: the table is still looked at while the task runs.
    auto known = std::make_shared<std::vector<MediaMatcher::Original>>(model_->originals);
    std::shared_ptr<ExchangeTimeline> old = readList ? nullptr : std::make_shared<ExchangeTimeline>(model_->timeline);
    loading_.start(
        [this, files = std::move(files), known, old, list = request_.list, rate = request_.settings.frameRate](const std::atomic<bool>& cancelled) {
            Loaded loaded;
            loaded.originals = known;
            loaded.timeline = old;
            if (!old) {
                auto read = ExchangeFormat::read(list, rate, &loaded.error);
                if (!read) {
                    return loaded;
                }
                loaded.timeline = std::make_shared<ExchangeTimeline>(std::move(*read));
            }
            QSet<QString> have;
            for (const MediaMatcher::Original& each : *known) {
                have.insert(each.path);
            }
            QStringList paths = files(cancelled);
            if (!old) { // what the list names may be there without being in the bin
                for (const ExchangeClip& clip : loaded.timeline->clips) {
                    paths.append(clip.file);
                }
            }
            QStringList fresh;
            for (const QString& path : std::as_const(paths)) {
                if (!path.isEmpty() && !have.contains(path)) {
                    have.insert(path);
                    fresh.append(path);
                }
            }
            for (MediaMatcher::Original& each : OriginalProbe::read(fresh, cancelled, &files_)) {
                known->push_back(std::move(each));
            }
            loaded.matches = MediaMatcher::match(*loaded.timeline, *known);
            return loaded;
        },
        this, [this](const Loaded& loaded) { take(loaded); });
}

void ConformDialog::take(const Loaded& loaded) {
    progress_.stop();
    ++state_; // what is being compared belongs to the table before
    if (!loaded.timeline) {
        summary_->setText(loaded.error);
        return;
    }
    // Choices made by hand stay: the originals only grew.
    const std::vector<int> before = std::move(model_->choice);
    model_->timeline = std::move(*loaded.timeline);
    model_->originals = std::move(*loaded.originals);
    model_->matches = loaded.matches;
    const std::size_t count = model_->timeline.clips.size();
    model_->choice.assign(count, ConformModel::Offline);
    model_->likeness.assign(count, -1.0);
    for (std::size_t clip = 0; clip < count; ++clip) {
        const MediaMatcher::Match& match = model_->matches[clip];
        model_->choice[clip] = clip < before.size() && before[clip] >= 0 ? before[clip]
                               : match.certain()                         ? match.candidates.front().original
                               : !match.candidates.empty()               ? ConformModel::Undecided
                                                                         : ConformModel::Offline;
    }
    notes_->setText(model_->timeline.notes.join(QLatin1Char('\n')));
    notes_->setVisible(!model_->timeline.notes.isEmpty());
    okButton_->setEnabled(count > 0);
    model_->reset(onlyOpen_->isChecked());
    showState();
    const bool open = std::any_of(model_->choice.begin(), model_->choice.end(), [](int choice) { return choice < 0; });
    if (!request_.askAlways && !open) {
        accept();
        return;
    }
    request_.askAlways = true; // whoever has seen it decides
    nextCompared_ = 0;
    table_->selectRow(0);
    compareNext();
}

void ConformDialog::showState() {
    const auto count = [this](int what) { return static_cast<int>(std::count(model_->choice.begin(), model_->choice.end(), what)); };
    const int strange = static_cast<int>(std::count_if(model_->likeness.begin(), model_->likeness.end(), [](double like) { return like >= 0.0 && like < Alike; }));
    const int all = static_cast<int>(model_->choice.size());
    QString text = tr("%1: %2 clips. %3 found, %4 with several files that fit, %5 offline.")
                       .arg(model_->timeline.name.isEmpty() ? QFileInfo(request_.list).fileName() : model_->timeline.name)
                       .arg(all).arg(all - count(ConformModel::Undecided) - count(ConformModel::Offline)).arg(count(ConformModel::Undecided)).arg(count(ConformModel::Offline));
    if (strange > 0) {
        text += QLatin1Char(' ') + tr("%n clips look different from the reference.", nullptr, strange);
    }
    summary_->setText(text);
}

void ConformDialog::showCandidates() {
    candidates_->clear();
    const int clip = model_->clipOf(table_->currentIndex().row());
    candidates_->setEnabled(clip >= 0);
    if (clip < 0) {
        return;
    }
    const auto at = static_cast<std::size_t>(clip);
    for (const MediaMatcher::Candidate& each : model_->matches[at].candidates) {
        const QString path = model_->originals[static_cast<std::size_t>(each.original)].path;
        candidates_->addItem(tr("%1  (%2)  in %3").arg(MediaAddress::displayName(path), foundBy(each.reasons), QFileInfo(MediaAddress::parse(path).path).path()), each.original);
    }
    candidates_->addItem(tr("None: leave offline"), ConformModel::Offline);
    candidates_->setCurrentIndex(candidates_->findData(model_->choice[at])); // undecided: none
}

// Clips of the same source that are still open follow: a take used fifty
// times is one question.
void ConformDialog::choose(int original) {
    std::vector<int> clips;
    for (const QModelIndex& row : table_->selectionModel()->selectedRows()) {
        clips.push_back(model_->clipOf(row.row()));
    }
    const std::vector<ExchangeClip>& all = model_->timeline.clips;
    const auto fits = [this, original](std::size_t clip) {
        const auto& candidates = model_->matches[clip].candidates;
        return original < 0 || std::any_of(candidates.begin(), candidates.end(), [original](const auto& each) { return each.original == original; });
    };
    const auto set = [this, original](std::size_t clip) {
        model_->choice[clip] = original;
        model_->likeness[clip] = -1.0;
    };
    for (const int clip : clips) {
        if (clip < 0 || !fits(static_cast<std::size_t>(clip))) {
            continue;
        }
        set(static_cast<std::size_t>(clip));
        for (std::size_t other = 0; other < all.size(); ++other) {
            if (model_->choice[other] == ConformModel::Undecided && sameSource(all[other], all[static_cast<std::size_t>(clip)]) && fits(other)) {
                set(other);
            }
        }
    }
    nextCompared_ = 0;
    model_->changed();
    showState();
    showPictures();
    compareNext();
}

void ConformDialog::setReference(const QString& path) {
    reference_ = OriginalProbe::read(path);
    if (reference_ && (!reference_->picture || !reference_->rate.isValid())) {
        reference_.reset();
    }
    if (!reference_) {
        summary_->setText(tr("%1 is no film that can be read.").arg(QFileInfo(path).fileName()));
        return;
    }
    model_->likeness.assign(model_->choice.size(), -1.0);
    ++state_;
    nextCompared_ = 0;
    showPictures();
    compareNext();
}

void ConformDialog::showPictures() {
    const int clip = model_->clipOf(table_->currentIndex().row());
    if (clip < 0 || !model_->isPicture(clip)) {
        wanted_ = -1;
        const QImage none[4];
        strip_->show(none, reference_.has_value());
        return;
    }
    wanted_ = clip; // asked for when the running comparison is done: nobody waits for a decoder
    compareNext();
}

// The selected clip first, then one after the other while the dialog is open.
void ConformDialog::compareNext() {
    if (comparing_.isRunning() || loading_.isRunning()) {
        return;
    }
    int clip = std::exchange(wanted_, -1);
    const bool shown = clip >= 0;
    if (!shown) {
        const int count = static_cast<int>(model_->choice.size());
        while (reference_ && nextCompared_ < count &&
               (!model_->isPicture(nextCompared_) || !model_->originalOf(nextCompared_) || model_->likeness[static_cast<std::size_t>(nextCompared_)] >= 0.0)) {
            ++nextCompared_;
        }
        if (!reference_ || nextCompared_ >= count) {
            return;
        }
        clip = nextCompared_++;
    }
    const auto at = static_cast<std::size_t>(clip);
    const MediaMatcher::Original* original = model_->originalOf(clip);
    // All it needs, by value: the window goes on meanwhile.
    Comparison comparison{model_->timeline.clips[at], model_->timeline.rate, model_->timeline.start, original ? std::optional(*original) : std::nullopt, reference_, shown};
    comparing_.start([comparison = std::move(comparison)](const std::atomic<bool>&) { return picturesOf(comparison); }, this,
                     [this, at, shown, chosen = model_->choice[at], state = state_](const Pictures& pictures) {
                         if (state == state_ && model_->choice[at] == chosen) {
                             model_->likeness[at] = pictures.likeness;
                             model_->changed();
                             showState();
                             if (shown) {
                                 strip_->show(pictures.shown, reference_.has_value());
                             }
                         }
                         compareNext();
                     });
}

ConformDialog::Pictures ConformDialog::picturesOf(const Comparison& of) {
    Pictures result;
    // Behind the transition: within it both clips are seen.
    const std::int64_t settled = std::min<std::int64_t>(std::max(of.clip.transition.after, of.clip.fadeIn), of.clip.frames - 1);
    const auto open = [&of](FootageReader& reader, const MediaMatcher::Original& file, const ClipRetime& retime) {
        FootageReader::Options options;
        options.path = file.path;
        options.timelineRate = of.rate;
        options.sourceRate = file.rate;
        options.sourceFrameCount = file.frames;
        options.analysisHeight = PictureHeight;
        options.retime = retime;
        return reader.open(options, FootageReader::Samples::Color);
    };
    if (of.original) {
        // As the timeline will show it.
        ExchangeTimeline one;
        one.rate = of.rate;
        one.tracks = {ExchangeTrack{}};
        one.clips = {of.clip};
        one.clips.front().track = 0;
        one.clips.front().transition = {};
        const TimelineRecord record = TimelineExchange::toRecord(one, {*of.original}, TimelineSettings());
        const TimelineClip& shown = record.model.clips().front();
        if (FootageReader reader; open(reader, *of.original, shown.retime)) {
            result.shown[0] = reader.frame(shown.sourceStartFrame + settled);
            result.shown[1] = of.both ? reader.frame(shown.sourceStartFrame + shown.durationFrames - 1) : QImage();
        }
    }
    if (of.reference) {
        // By its timecode if that runs along with the timeline, else from its first picture.
        std::int64_t zero = 0;
        if (of.reference->start) {
            const std::int64_t offset = of.start - Conform::relabel(*of.reference->start, of.reference->rate, of.rate);
            zero = offset > 0 && offset < of.rate.nearestFrame(of.reference->rate.timeOfFrame(of.reference->frames)) ? offset : 0;
        }
        if (FootageReader reader; open(reader, *of.reference, {})) {
            result.shown[2] = reader.frame(zero + of.clip.start + settled);
            result.shown[3] = of.both ? reader.frame(zero + of.clip.end() - 1) : QImage();
        }
        if (!result.shown[0].isNull() && !result.shown[2].isNull()) {
            result.likeness = OriginalProbe::likeness(result.shown[0], result.shown[2]);
        }
    }
    return result;
}
