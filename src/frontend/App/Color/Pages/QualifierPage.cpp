#include "QualifierPage.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

const GradeRange Share{0.0, 1.0, 0.0, 3, {}};
const GradeRange ShareToOne{0.0, 1.0, 1.0, 3, {}};
const GradeRange Soft{0.0, 0.5, 0.05, 3, {}};

} // namespace

QualifierPage::QualifierPage(QWidget* parent) : StagePage(parent) {
    auto* columns = new QHBoxLayout(this);
    columns->setContentsMargins(0, 4, 0, 0);
    columns->setSpacing(10);

    auto* key = new QGroupBox(tr("Key"), this);
    auto* first = new QVBoxLayout(key);
    enabled_ = new QCheckBox(tr("Qualifier"), key);
    enabled_->setObjectName(QStringLiteral("gradeQualifier"));
    invert_ = new QCheckBox(tr("Invert"), key);
    invert_->setObjectName(QStringLiteral("gradeQualifierInvert"));
    const auto picker = [this, key](const QString& name, const QString& text, const QString& tip, Pick pick) {
        auto* button = new QToolButton(key);
        button->setObjectName(name);
        button->setText(text);
        button->setToolTip(tip);
        button->setCheckable(true);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        connect(button, &QToolButton::clicked, this, [this, pick](bool on) {
            setPick(on ? pick : Pick::Off);
            if (picking_) {
                picking_(pick_);
            }
        });
        return button;
    };
    pickNew_ = picker(QStringLiteral("gradePick"), tr("Pick Color"), tr("Click a color in the viewer: the key is made of it"), Pick::New);
    pickAdd_ = picker(QStringLiteral("gradePickAdd"), tr("Add Color"), tr("Click another color in the viewer: the key is widened to hold it"), Pick::Add);
    for (QWidget* widget : std::initializer_list<QWidget*>{enabled_, pickNew_, pickAdd_, invert_}) {
        first->addWidget(widget);
    }
    first->addStretch(1);
    columns->addWidget(key, 1);
    connect(enabled_, &QCheckBox::toggled, this, [this](bool on) { change([on](GradeStage& stage) { stage.qualifier.enabled = on; }); });
    connect(invert_, &QCheckBox::toggled, this, [this](bool on) { change([on](GradeStage& stage) { stage.qualifier.invert = on; }); });

    const auto column = [&](const QString& title, int number, const QString& name, bool GradeQualifier::*direct, GradeQualifier::Range GradeQualifier::*range) {
        auto* box = new QGroupBox(title, this);
        auto* inside = new QVBoxLayout(box);
        auto* use = new QCheckBox(tr("Use %1").arg(title), box);
        use->setObjectName(name);
        connect(use, &QCheckBox::toggled, this, [this, direct, range](bool on) {
            change([&](GradeStage& stage) { (direct ? stage.qualifier.*direct : (stage.qualifier.*range).on) = on; });
        });
        inside->addWidget(use);
        ranges_[static_cast<std::size_t>(number)] = use;
        columns->addWidget(box, 2);
        return inside;
    };
    // `member`: a number of the qualifier itself.
    const auto number = [this](QVBoxLayout* into, const QString& id, const QString& label, const GradeRange& range, float GradeQualifier::*member) {
        addRow(into, id, label, range, [member](const GradeStage& s) { return static_cast<double>(s.qualifier.*member); },
               [member](GradeStage& s, double v) { s.qualifier.*member = static_cast<float>(v); });
    };
    QVBoxLayout* hue = column(tr("Hue"), 0, QStringLiteral("gradeKeyHue"), &GradeQualifier::hueOn, nullptr);
    number(hue, QStringLiteral("keyHue"), tr("Center"), Share, &GradeQualifier::hue);
    number(hue, QStringLiteral("keyHueWidth"), tr("Width"), {0.0, 1.0, 0.15, 3, {}}, &GradeQualifier::hueWidth);
    number(hue, QStringLiteral("keyHueSoft"), tr("Softness"), Soft, &GradeQualifier::hueSoft);
    alignRows();
    hue->addStretch(1);
    for (const auto& [title, index, name, id, member] :
         {std::tuple(tr("Saturation"), 1, QStringLiteral("gradeKeySaturation"), QStringLiteral("keySaturation"), &GradeQualifier::saturation),
          std::tuple(tr("Luminance"), 2, QStringLiteral("gradeKeyLuma"), QStringLiteral("keyLuma"), &GradeQualifier::luma)}) {
        using Range = GradeQualifier::Range;
        QVBoxLayout* inside = column(title, index, name, nullptr, member);
        const auto part = [this, inside, id = id, member = member](const QString& suffix, const QString& label, const GradeRange& range, float Range::*value) {
            addRow(inside, id + suffix, label, range, [member, value](const GradeStage& s) { return static_cast<double>((s.qualifier.*member).*value); },
                   [member, value](GradeStage& s, double v) {
                       Range& r = s.qualifier.*member;
                       r.*value = static_cast<float>(v);
                       // Neither end passes the other.
                       (value == &Range::low ? r.high : r.low) = value == &Range::low ? std::max(r.low, r.high) : std::min(r.low, r.high);
                   });
        };
        part(QStringLiteral("Low"), tr("Low"), Share, &Range::low);
        part(QStringLiteral("High"), tr("High"), ShareToOne, &Range::high);
        part(QStringLiteral("Soft"), tr("Softness"), Soft, &Range::soft);
        alignRows();
        inside->addStretch(1);
    }

    auto* matte = new QGroupBox(tr("Matte"), this);
    auto* last = new QVBoxLayout(matte);
    const GradeRange pixels{0.0, 100.0, 0.0, 1, tr("px")};
    number(last, QStringLiteral("keyDenoise"), tr("Denoise"), pixels, &GradeQualifier::denoise);
    number(last, QStringLiteral("keyCleanBlack"), tr("Clean Black"), Share, &GradeQualifier::cleanBlack);
    number(last, QStringLiteral("keyCleanWhite"), tr("Clean White"), Share, &GradeQualifier::cleanWhite);
    number(last, QStringLiteral("keyBlur"), tr("Matte Blur"), pixels, &GradeQualifier::blur);
    alignRows();
    last->addStretch(1);
    columns->addWidget(matte, 2);
}

void QualifierPage::setPick(Pick pick) {
    pick_ = pick;
    pickNew_->setChecked(pick == Pick::New);
    pickAdd_->setChecked(pick == Pick::Add);
}

void QualifierPage::addColours(const std::vector<std::array<float, 3>>& colours) {
    if (pick_ != Pick::Off) {
        change([&](GradeStage& stage) { stage.qualifier.pick(colours, moment().linear, pick_ == Pick::Add); });
    }
}

void QualifierPage::showStage() {
    const GradeQualifier& q = stage().qualifier;
    const std::pair<QCheckBox*, bool> switches[]{
        {enabled_, q.enabled}, {invert_, q.invert}, {ranges_[0], q.hueOn}, {ranges_[1], q.saturation.on}, {ranges_[2], q.luma.on}};
    for (const auto& [box, on] : switches) {
        const QSignalBlocker blocked(box);
        box->setChecked(on);
    }
    showRows();
}
