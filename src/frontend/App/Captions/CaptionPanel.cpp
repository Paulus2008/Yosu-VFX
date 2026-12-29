#include "CaptionPanel.h"

#include "App/Theme/FontFamilies.h"
#include "App/Theme/UiMetrics.h"
#include "App/Workspace/ScrollPanel.h"
#include "backend/Captions/CaptionText.h"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QTableView>
#include <QVBoxLayout>

#include <algorithm>
#include <limits>
#include <utility>

// The list reads the track of the host row by row: thousands of captions cost no copy.
class CaptionPanel::Rows final : public QAbstractTableModel {
public:
    Rows(const Host& host, QObject* parent) : QAbstractTableModel(parent), host_(host) {}

    void reload() {
        const int count = static_cast<int>(host_.track().captions.size());
        if (count != count_) {
            beginResetModel();
            count_ = count;
            endResetModel();
        } else if (count > 0) {
            emit dataChanged(index(0, 0), index(count - 1, 2));
        }
    }

    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : count_; }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : 3; }
    QVariant data(const QModelIndex& index, int role) const override {
        const std::vector<Caption>& captions = host_.track().captions;
        const auto row = static_cast<std::size_t>(index.row());
        if (row >= captions.size() || (role != Qt::DisplayRole && role != Qt::ToolTipRole)) {
            return {};
        }
        const Caption& caption = captions[row];
        return index.column() == 0   ? host_.timecode().at(caption.start)
               : index.column() == 1 ? host_.timecode().at(caption.end)
               : role == Qt::ToolTipRole ? caption.text
                                         : caption.text.simplified();
    }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole || orientation != Qt::Horizontal) {
            return {};
        }
        return section == 0 ? tr("In") : section == 1 ? tr("Out") : tr("Text");
    }

private:
    const Host& host_;
    int count_ = 0;
};

CaptionPanel::CaptionPanel(Host host, QWidget* parent) : QWidget(parent), host_(std::move(host)) {
    setObjectName(QStringLiteral("captionPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 6, 8, 8);
    layout->setSpacing(6);

    auto* barRow = new QWidget(this);
    auto* bar = new QHBoxLayout(barRow);
    bar->setContentsMargins(0, 0, 0, 0);
    const auto button = [&](const char* name, const QString& text, const QString& tip, auto&& clicked) {
        auto* made = new QPushButton(text, this);
        made->setObjectName(QLatin1String(name));
        made->setToolTip(tip);
        connect(made, &QPushButton::clicked, this, clicked);
        bar->addWidget(made);
        return made;
    };
    import_ = button("captionImport", tr("Import…"), tr("SubRip, WebVTT, Scenarist and MacCaption files, the subtitle stream of a video, or its closed captions (CEA-608 and CEA-708)"), [this] {
        if (importing_) {
            cancelled_.store(true, std::memory_order_relaxed);
            return;
        }
        QStringList names = CaptionReader::fileSuffixes();
        for (QString& name : names) {
            name.prepend(QLatin1String("*."));
        }
        const QString path = QFileDialog::getOpenFileName(this, tr("Import Captions"), QString(), tr("Captions and videos (%1)").arg(names.join(QLatin1Char(' '))));
        if (!path.isEmpty()) {
            importFrom(path);
        }
    });
    export_ = button("captionExport", tr("Export…"), tr("As a SubRip or WebVTT file"), [this] {
        const QString path = QFileDialog::getSaveFileName(this, tr("Export Captions"), QStringLiteral("captions.srt"), tr("SubRip (*.srt);;WebVTT (*.vtt)"));
        if (QString error; !path.isEmpty() && !exportTo(path, &error)) {
            QMessageBox::warning(this, tr("Export Captions"), error);
        }
    });
    button("captionAdd", tr("Add"), tr("A new caption at the playhead"), [this] { add(); });
    split_ = button("captionSplit", tr("Split"), tr("Divides the caption at the playhead there"), [this] { split(); });
    remove_ = button("captionRemove", tr("Remove"), tr("Removes the selected caption"), [this] { remove(); });
    shown_ = new QCheckBox(tr("Show in viewer"), this);
    shown_->setObjectName(QStringLiteral("captionShown"));
    connect(shown_, &QCheckBox::clicked, this, [this](bool shown) {
        CaptionTrack track = host_.track();
        track.shown = shown;
        host_.set(std::move(track), shown ? tr("Show Captions") : tr("Hide Captions"), false);
    });
    bar->addWidget(shown_);
    bar->addStretch(1);
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Row, barRow, this));

    note_ = new QLabel(this);
    note_->setObjectName(QStringLiteral("captionNote"));
    note_->setWordWrap(true);
    layout->addWidget(note_);

    rows_ = new Rows(host_, this);
    list_ = new QTableView(this);
    list_->setObjectName(QStringLiteral("captionList"));
    list_->setModel(rows_);
    list_->setSelectionBehavior(QAbstractItemView::SelectRows);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    list_->setWordWrap(false);
    list_->verticalHeader()->setVisible(false);
    list_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    list_->verticalHeader()->setDefaultSectionSize(UiMetrics::scaled(font(), 1.5));
    list_->horizontalHeader()->setStretchLastSection(true);
    const int timeWidth = UiMetrics::textWidth(font(), QStringLiteral("00:00:00:00")) + UiMetrics::scaled(font(), 1.0);
    list_->setColumnWidth(0, timeWidth);
    list_->setColumnWidth(1, timeWidth);
    list_->setMinimumHeight(UiMetrics::scaled(font(), 8.0));
    connect(list_->selectionModel(), &QItemSelectionModel::currentRowChanged, this, [this](const QModelIndex& row) {
        if (!showing_ && row.isValid()) {
            host_.select(row.row());
            if (const Caption* caption = chosen()) {
                host_.seek(static_cast<int>(caption->start));
            }
        }
    });
    layout->addWidget(list_, 3);
    layout->addWidget(createText(), 1);
    layout->addWidget(createLook());
    refresh();
}

CaptionPanel::~CaptionPanel() {
    cancelled_.store(true, std::memory_order_relaxed);
    if (reader_.joinable()) {
        reader_.join();
    }
}

QWidget* CaptionPanel::createText() {
    auto* box = new QGroupBox(tr("Caption"), this);
    auto* layout = new QVBoxLayout(box);
    text_ = new QPlainTextEdit(box);
    text_->setObjectName(QStringLiteral("captionText"));
    text_->setMinimumHeight(UiMetrics::scaled(font(), 3.5));
    text_->setTabChangesFocus(true);
    connect(text_, &QPlainTextEdit::textChanged, this, [this] {
        if (showing_ || !chosen()) {
            return;
        }
        CaptionTrack track = host_.track();
        track.captions[static_cast<std::size_t>(host_.selected())].text = text_->toPlainText();
        host_.set(std::move(track), tr("Edit Caption"), true);
    });
    layout->addWidget(text_, 1);
    auto* times = new QHBoxLayout;
    const auto time = [&](const char* name, const QString& label, bool start) {
        auto* edit = new QLineEdit(box);
        edit->setObjectName(QLatin1String(name));
        UiMetrics::applyMinWidth(*edit, QStringLiteral("00:00:00:000"));
        connect(edit, &QLineEdit::editingFinished, this, [this, start] { changeTime(start); });
        times->addWidget(new QLabel(label, box));
        times->addWidget(edit);
        return edit;
    };
    start_ = time("captionStart", tr("In:"), true);
    end_ = time("captionEnd", tr("Out:"), false);
    times->addStretch(1);
    layout->addLayout(times);
    return box;
}

QWidget* CaptionPanel::createLook() {
    auto* box = new QGroupBox(tr("Look of all captions"), this);
    auto* form = new QFormLayout(box);
    font_ = new QComboBox(box);
    font_->addItems(fontFamilies());
    font_->setObjectName(QStringLiteral("captionFont"));
    font_->setMinimumContentsLength(10);
    font_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    connect(font_, &QComboBox::activated, this, [this] {
        changeStyle([&](CaptionStyle& style) { style.font = font_->currentText(); });
    });
    auto* face = new QHBoxLayout;
    face->addWidget(font_, 1);
    const auto toggle = [&](const char* name, const QString& text, bool CaptionStyle::*value) {
        auto* made = new QPushButton(text, box);
        made->setObjectName(QLatin1String(name));
        made->setCheckable(true);
        connect(made, &QPushButton::clicked, this, [this, value](bool on) { changeStyle([&](CaptionStyle& style) { style.*value = on; }); });
        face->addWidget(made);
        return made;
    };
    bold_ = toggle("captionBold", tr("Bold"), &CaptionStyle::bold);
    italic_ = toggle("captionItalic", tr("Italic"), &CaptionStyle::italic);
    form->addRow(tr("Font:"), face);

    const auto number = [&](const char* name, float CaptionStyle::*value, double lowest, double highest, double factor, const QString& suffix) {
        auto* spin = new QDoubleSpinBox(box);
        spin->setObjectName(QLatin1String(name));
        spin->setRange(lowest, highest);
        spin->setDecimals(0);
        spin->setSuffix(suffix);
        connect(spin, &QDoubleSpinBox::valueChanged, this, [this, value, factor](double shown) {
            changeStyle([&](CaptionStyle& style) { style.*value = static_cast<float>(shown / factor); });
        });
        numbers_.push_back({spin, value, factor});
        return spin;
    };
    const auto pair = [&](const QString& label, QWidget* first, const QString& between, QWidget* second) {
        auto* row = new QHBoxLayout;
        row->addWidget(first, 1);
        row->addWidget(new QLabel(between, box));
        row->addWidget(second, 1);
        form->addRow(label, row);
    };
    const QString px = tr(" px");
    const QString percent = tr(" %");
    colour_ = new QPushButton(box);
    colour_->setObjectName(QStringLiteral("captionColour"));
    colour_->setToolTip(tr("Color of the letters"));
    connect(colour_, &QPushButton::clicked, this, [this] {
        const std::array<float, 3>& now = host_.track().style.colour;
        const QColor initial = QColor::fromRgbF(std::min(now[0], 1.0F), std::min(now[1], 1.0F), std::min(now[2], 1.0F));
        const QColor picked = QColorDialog::getColor(initial, this, tr("Caption Color"));
        if (picked.isValid()) {
            changeStyle([&](CaptionStyle& style) { style.colour = {picked.redF(), picked.greenF(), picked.blueF()}; });
        }
    });
    pair(tr("Size:"), number("captionSize", &CaptionStyle::size, 10, 400, 1.0, px), tr("Color:"), colour_);
    place_ = new QComboBox(box);
    place_->setObjectName(QStringLiteral("captionPlace"));
    place_->addItems({tr("Bottom"), tr("Middle"), tr("Top")}); // CaptionStyle::Place
    connect(place_, &QComboBox::activated, this, [this](int place) {
        changeStyle([&](CaptionStyle& style) { style.place = static_cast<CaptionStyle::Place>(place); });
    });
    alignment_ = new QComboBox(box);
    alignment_->setObjectName(QStringLiteral("captionAlignment"));
    alignment_->addItems({tr("Left"), tr("Centered"), tr("Right")});
    connect(alignment_, &QComboBox::activated, this, [this](int alignment) {
        changeStyle([&](CaptionStyle& style) { style.alignment = alignment; });
    });
    pair(tr("Place:"), place_, tr("Align:"), alignment_);
    lineLength_ = new QSpinBox(box);
    lineLength_->setObjectName(QStringLiteral("captionLineLength"));
    lineLength_->setRange(10, 200);
    lineLength_->setToolTip(tr("Letters of a line; longer ones are broken between words"));
    connect(lineLength_, &QSpinBox::valueChanged, this, [this](int length) {
        changeStyle([&](CaptionStyle& style) { style.lineLength = length; });
    });
    pair(tr("Margin:"), number("captionMargin", &CaptionStyle::margin, 0, 500, 1.0, px), tr("Line:"), lineLength_);
    pair(tr("Outline:"), number("captionOutline", &CaptionStyle::outline, 0, 40, 1.0, px), tr("Shadow:"),
         number("captionShadow", &CaptionStyle::shadow, 0, 100, 100.0, percent));
    language_ = new QLineEdit(box);
    language_->setObjectName(QStringLiteral("captionLanguage"));
    language_->setMaxLength(3);
    language_->setToolTip(tr("Three letters (ISO 639-2) for the subtitle stream of an export: eng, deu, fra …"));
    connect(language_, &QLineEdit::editingFinished, this, [this] {
        if (CaptionTrack track = host_.track(); !showing_ && language_->text().size() == 3 && language_->text() != track.language) {
            track.language = language_->text().toLower();
            host_.set(std::move(track), tr("Caption Language"), false);
        }
    });
    pair(tr("Field:"), number("captionBox", &CaptionStyle::box, 0, 100, 100.0, percent), tr("Language:"), language_);
    return box;
}

const Caption* CaptionPanel::chosen() const {
    const int selected = host_.selected();
    const std::vector<Caption>& captions = host_.track().captions;
    return selected >= 0 && selected < static_cast<int>(captions.size()) ? &captions[static_cast<std::size_t>(selected)] : nullptr;
}

void CaptionPanel::refresh() {
    showing_ = true;
    const CaptionTrack& track = host_.track();
    rows_->reload();
    const Caption* caption = chosen();
    if (caption) {
        const QModelIndex row = rows_->index(host_.selected(), 0);
        if (list_->currentIndex().row() != row.row()) {
            list_->setCurrentIndex(row);
        }
    } else {
        list_->clearSelection();
        list_->setCurrentIndex({});
    }
    const QString words = caption ? caption->text : QString();
    if (text_->toPlainText() != words) { // not under the cursor of the user
        text_->setPlainText(words);
    }
    const TimecodeCount timecode = host_.timecode();
    start_->setText(caption ? timecode.at(caption->start) : QString());
    end_->setText(caption ? timecode.at(caption->end) : QString());
    for (QWidget* widget : std::initializer_list<QWidget*>{text_, start_, end_, remove_}) {
        widget->setEnabled(caption != nullptr);
    }
    export_->setEnabled(!track.captions.empty());
    split_->setEnabled(!track.captions.empty());
    shown_->setChecked(track.shown);
    const CaptionStyle& style = track.style;
    font_->setCurrentIndex(font_->findText(style.font.isEmpty() ? font().family() : style.font));
    bold_->setChecked(style.bold);
    italic_->setChecked(style.italic);
    alignment_->setCurrentIndex(style.alignment);
    place_->setCurrentIndex(static_cast<int>(style.place));
    lineLength_->setValue(style.lineLength);
    language_->setText(track.language);
    for (const Number& number : numbers_) {
        number.box->setValue(static_cast<double>(style.*number.value) * number.factor);
    }
    const auto byte = [](float value) { return static_cast<int>(std::clamp(value, 0.0F, 1.0F) * 255.0F + 0.5F); };
    colour_->setStyleSheet(QStringLiteral("background-color: rgb(%1, %2, %3);").arg(byte(style.colour[0])).arg(byte(style.colour[1])).arg(byte(style.colour[2])));
    if (!importing_) {
        note_->setText(track.captions.empty() ? tr("No captions yet: import a file or add one at the playhead.")
                                              : tr("%n caption(s)", nullptr, static_cast<int>(track.captions.size())));
    }
    showing_ = false;
}

void CaptionPanel::focusText() {
    text_->setFocus();
    text_->selectAll();
}

void CaptionPanel::changeStyle(const std::function<void(CaptionStyle&)>& change) {
    if (showing_) {
        return;
    }
    CaptionTrack track = host_.track();
    change(track.style);
    host_.set(std::move(track), tr("Caption Look"), true);
}

void CaptionPanel::changeTime(bool start) {
    const Caption* caption = chosen();
    if (showing_ || !caption) {
        return;
    }
    const std::optional<TimecodeInput> input = host_.timecode().parse((start ? start_ : end_)->text());
    const std::int64_t now = start ? caption->start : caption->end;
    const std::int64_t frame = !input ? now : input->relative ? now + input->frames : input->frames;
    // Between its neighbours, at least a frame long.
    CaptionTrack track = host_.track();
    const auto index = static_cast<std::size_t>(host_.selected());
    Caption& changed = track.captions[index];
    if (start) {
        const std::int64_t before = index > 0 ? track.captions[index - 1].end : 0;
        changed.start = std::clamp(frame, before, changed.end - 1);
    } else {
        const std::int64_t behind = index + 1 < track.captions.size() ? track.captions[index + 1].start : std::numeric_limits<int>::max();
        changed.end = std::clamp(frame, changed.start + 1, behind);
    }
    host_.set(std::move(track), tr("Move Caption"), false);
    refresh(); // what was typed becomes what it is
}

void CaptionPanel::add() {
    CaptionTrack track = host_.track();
    const std::int64_t frame = host_.playhead();
    if (const int there = track.at(frame); there >= 0) {
        host_.select(there); // no room: that one is meant
        focusText();
        return;
    }
    const auto next = std::find_if(track.captions.begin(), track.captions.end(), [frame](const Caption& c) { return c.start > frame; });
    const std::int64_t length = 2 * host_.timecode().rate.nominalFramesPerSecond();
    const std::int64_t end = next == track.captions.end() ? frame + length : std::min(frame + length, next->start);
    const int index = static_cast<int>(next - track.captions.begin());
    track.captions.insert(next, {frame, end, tr("New caption")});
    host_.set(std::move(track), tr("Add Caption"), false);
    host_.select(index);
    focusText();
}

void CaptionPanel::split() {
    CaptionTrack track = host_.track();
    const std::int64_t frame = host_.playhead();
    const int index = track.at(frame);
    if (index < 0 || track.captions[static_cast<std::size_t>(index)].start == frame) {
        note_->setText(tr("There is no caption to split at the playhead."));
        return;
    }
    Caption& first = track.captions[static_cast<std::size_t>(index)];
    Caption second = first;
    second.start = first.end = frame;
    // The words go with their time: at the gap nearest to the share of the first half.
    const QString words = first.text;
    const double share = static_cast<double>(first.end - first.start) / static_cast<double>(second.end - first.start);
    const auto wanted = static_cast<qsizetype>(share * static_cast<double>(words.size()));
    qsizetype gap = -1;
    for (qsizetype i = 0; i < words.size(); ++i) {
        if (words[i].isSpace() && (gap < 0 || std::abs(i - wanted) < std::abs(gap - wanted))) {
            gap = i;
        }
    }
    if (gap > 0) {
        first.text = words.left(gap).trimmed();
        second.text = words.mid(gap).trimmed();
    }
    track.captions.insert(track.captions.begin() + index + 1, second);
    host_.set(std::move(track), tr("Split Caption"), false);
    host_.select(index + 1);
}

void CaptionPanel::remove() {
    if (!chosen()) {
        return;
    }
    CaptionTrack track = host_.track();
    track.captions.erase(track.captions.begin() + host_.selected());
    host_.set(std::move(track), tr("Remove Caption"), false);
}

void CaptionPanel::importFrom(const QString& path) {
    if (importing_) {
        return;
    }
    if (reader_.joinable()) {
        reader_.join(); // it has delivered: it is over
    }
    importing_ = true;
    dropped_ = false;
    cancelled_.store(false, std::memory_order_relaxed);
    note_->setText(tr("Reading captions from %1 …").arg(QFileInfo(path).fileName()));
    import_->setText(tr("Cancel"));
    reader_ = std::thread([this, path] {
        CaptionReader::Result result = CaptionReader::read(path, cancelled_);
        QMetaObject::invokeMethod(this, [this, result = std::move(result)]() mutable { imported(std::move(result)); }, Qt::QueuedConnection);
    });
}

void CaptionPanel::projectChanged() {
    cancelled_.store(true, std::memory_order_relaxed);
    dropped_ = importing_; // it may have been read already
}

void CaptionPanel::imported(CaptionReader::Result result) {
    importing_ = false;
    import_->setText(tr("Import…"));
    if (dropped_) {
        note_->clear();
        return;
    }
    if (!result.error.isEmpty()) {
        note_->setText(result.error);
        return;
    }
    CaptionTrack track = host_.track();
    // Files of a programme count from its timecode (mostly 01:00:00:00).
    const TimecodeCount timecode = host_.timecode();
    const double offset = static_cast<double>(timecode.start) * static_cast<double>(timecode.rate.den) / static_cast<double>(timecode.rate.num);
    track.take(result.texts, timecode.rate, result.texts.front().start >= offset ? offset : 0.0);
    track.shown = true;
    host_.set(std::move(track), tr("Import Captions"), false);
    refresh();
}

bool CaptionPanel::exportTo(const QString& path, QString* error) const {
    const bool vtt = path.endsWith(QLatin1String(".vtt"), Qt::CaseInsensitive);
    const QByteArray text = CaptionText::write(host_.track().texts(host_.timecode().rate, std::numeric_limits<int>::max()),
                                               vtt ? CaptionText::Form::WebVtt : CaptionText::Form::SubRip);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit()) {
        *error = tr("Could not write %1: %2").arg(QFileInfo(path).fileName(), file.errorString());
        return false;
    }
    return true;
}
