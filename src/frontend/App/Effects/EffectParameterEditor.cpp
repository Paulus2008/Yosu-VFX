#include "EffectParameterEditor.h"

#include "App/Theme/FontFamilies.h"
#include "App/Theme/UiMetrics.h"
#include "backend/Effects/Catalog/EffectCatalog.h"

#include <QColorDialog>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>

namespace {

constexpr int SliderSteps = 1000;

// At least; without a word of the parameter a small number shows more of them (NumberBox).
int decimalsFor(const EffectParameter& parameter) {
    if (parameter.decimals >= 0) {
        return parameter.decimals;
    }
    if (parameter.step > 0.0F) {
        return parameter.step >= 0.5F ? 1 : 2;
    }
    const float range = parameter.maximum - parameter.minimum;
    return range >= 100.0F ? 0 : range >= 10.0F ? 1 : 3;
}

const QString MixedText = QStringLiteral("—");

// A number, or a dash for several that differ. Then also the number that is
// there counts as an edit, once it was typed.
class NumberBox final : public QDoubleSpinBox {
public:
    using QDoubleSpinBox::QDoubleSpinBox;

    void show(double value, bool mixed) {
        const QSignalBlocker blocker(this);
        mixed_ = mixed;
        setValue(value); // writes the text also for the same number
    }
    // The typed number is the one that was hidden by the dash.
    std::function<void(double)> same;
    // `least` digits after the point, and as many more as four digits of the number need:
    // 0.0125 m is not 0.01 m. `most`: as many can be typed.
    void setDigits(int least, int most) {
        least_ = least;
        setDecimals(most);
    }

protected:
    QString textFromValue(double value) const override {
        if (mixed_) {
            return MixedText;
        }
        const double size = std::abs(value);
        const int wanted = size > 0.0 ? 3 - static_cast<int>(std::floor(std::log10(size))) : 0;
        int digits = std::clamp(wanted, least_, std::max(decimals(), least_));
        for (double scale = std::pow(10.0, digits - 1); digits > least_ && std::abs(std::round(value * scale) / scale - value) < 0.05 / scale; scale /= 10.0) {
            --digits; // no zeros at the end
        }
        QString text = locale().toString(value, 'f', digits);
        return isGroupSeparatorShown() ? text : text.remove(locale().groupSeparator());
    }
    double valueFromText(const QString& text) const override {
        // What it shows itself stands for the whole number.
        return isDash(text) || text == prefix() + textFromValue(value()) + suffix() ? value() : QDoubleSpinBox::valueFromText(withoutDash(text));
    }
    QValidator::State validate(QString& text, int& position) const override {
        if (isDash(text)) {
            return QValidator::Acceptable;
        }
        if (mixed_ && text.contains(MixedText)) {
            text = withoutDash(text);
            position = std::min(position, static_cast<int>(text.size()));
        }
        return QDoubleSpinBox::validate(text, position);
    }
    void focusOutEvent(QFocusEvent* event) override {
        settle();
        QDoubleSpinBox::focusOutEvent(event);
    }
    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            settle();
        }
        QDoubleSpinBox::keyPressEvent(event);
    }
    void stepBy(int steps) override {
        mixed_ = false;
        QDoubleSpinBox::stepBy(steps);
    }

private:
    bool isDash(const QString& text) const {
        QString bare = text;
        return mixed_ && bare.remove(suffix()).remove(prefix()).trimmed() == MixedText;
    }
    static QString withoutDash(QString text) { return text.remove(MixedText); }
    void settle() {
        if (!mixed_ || isDash(lineEdit()->text())) {
            return;
        }
        const double typed = valueFromText(lineEdit()->text());
        mixed_ = false;
        if (typed == value() && same) {
            same(typed);
        }
    }
    bool mixed_ = false;
    int least_ = 0;
};

// The style rounds the edges of the text field: with some fonts the longest choice would
// miss a pixel.
class ChoiceBox final : public QComboBox {
public:
    using QComboBox::QComboBox;
    QSize sizeHint() const override { return QComboBox::sizeHint() + QSize(2, 0); }
    QSize minimumSizeHint() const override { return QComboBox::minimumSizeHint() + QSize(2, 0); }
};

NumberBox* spinBox(const EffectParameter& parameter, QWidget* parent) {
    auto* box = new NumberBox(parent);
    box->setRange(parameter.minimum, parameter.maximum);
    box->setDigits(decimalsFor(parameter), parameter.decimals >= 0 ? parameter.decimals : 6);
    const double hundredth = (parameter.maximum - parameter.minimum) / 100.0;
    box->setSingleStep(parameter.step > 0.0F ? parameter.step : parameter.unit == QLatin1String("m") ? std::min(hundredth, 0.1) : hundredth); // a scene has metres, its room kilometres
    box->setKeyboardTracking(false);
    if (!parameter.unit.isEmpty()) {
        box->setSuffix(QLatin1Char(' ') + parameter.unit);
    }
    return box;
}

void paintSwatch(QToolButton* swatch, float r, float g, float b) {
    const QColor color = QColor::fromRgbF(std::clamp(r, 0.0F, 1.0F), std::clamp(g, 0.0F, 1.0F),
                                          std::clamp(b, 0.0F, 1.0F));
    swatch->setStyleSheet(QStringLiteral("QToolButton { background: %1; border: 1px solid #6a7079;"
                                         " border-radius: 3px; min-width: 26px; min-height: 18px; }"
                                         "QToolButton:hover { border-color: #73b5ed; }")
                              .arg(color.name()));
}

// Slider + spin box for one float; returns the refresher.
std::function<void()> numberControl(QWidget* owner, QHBoxLayout* line,
                                    const EffectParameter& parameter, std::function<float()> value,
                                    std::function<bool()> mixed, std::function<void(float)> changed, QSlider** made) {
    auto* slider = new QSlider(Qt::Horizontal, owner);
    slider->setRange(0, SliderSteps);
    *made = slider;
    NumberBox* box = spinBox(parameter, owner);
    box->same = [changed](double v) { changed(static_cast<float>(v)); };
    const bool part = parameter.sliderMinimum != parameter.sliderMaximum;
    const float minimum = part ? parameter.sliderMinimum : parameter.minimum;
    const float range = std::max(1e-6F, (part ? parameter.sliderMaximum : parameter.maximum) - minimum);
    const auto toSlider = [minimum, range](double v) {
        return static_cast<int>(std::lround(std::clamp((v - minimum) / range, 0.0, 1.0) * SliderSteps));
    };
    QObject::connect(slider, &QSlider::valueChanged, owner, [box, minimum, range](int step) {
        box->setValue(minimum + range * static_cast<float>(step) / SliderSteps);
    });
    QObject::connect(box, &QDoubleSpinBox::valueChanged, owner,
                     [slider, toSlider, changed](double v) {
                         const QSignalBlocker blocker(slider);
                         slider->setValue(toSlider(v));
                         changed(static_cast<float>(v));
                     });
    line->addWidget(slider, 1);
    line->addWidget(box);
    return [slider, box, value, mixed, toSlider] {
        const QSignalBlocker sliderBlocker(slider);
        box->show(value(), mixed());
        slider->setValue(toSlider(value()));
    };
}

} // namespace

EffectParameterEditor::EffectParameterEditor(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("effectParameterEditor"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
}

void EffectParameterEditor::setEffect(const EffectDefinition* effect, State state) {
    const bool sameEffect = content_ && effect == effect_ && state.inputs == state_.inputs;
    effect_ = effect;
    state.values = effect ? effect->normalizedValues(state.values) : std::vector<float>{};
    std::swap(state_, state);
    if (!sameEffect) {
        rebuild();
        return;
    }
    for (const Row& row : rows_) {
        if (differs(state, state_, row)) {
            row.show();
        }
    }
}

bool EffectParameterEditor::differs(const State& a, const State& b, const Row& row) {
    if (row.first == Words) {
        return a.text != b.text;
    }
    if (row.first == Font) {
        return a.font != b.font;
    }
    const auto other = [](const auto& left, const auto& right, std::size_t i) {
        using Value = typename std::decay_t<decltype(left)>::value_type;
        const bool inLeft = i < left.size();
        const bool inRight = i < right.size();
        return inLeft && inRight ? left[i] != right[i] : inLeft ? left[i] != Value() : inRight && right[i] != Value();
    };
    for (int at = row.first; at < row.first + row.count; ++at) {
        const auto i = static_cast<std::size_t>(at);
        if (other(a.values, b.values, i) || other(a.keys, b.keys, i) || other(a.links, b.links, i) || other(a.notes, b.notes, i) ||
            other(a.mixed, b.mixed, i)) {
            return true;
        }
    }
    return false;
}

void EffectParameterEditor::setChangedHandler(ChangedHandler handler) {
    changedHandler_ = std::move(handler);
}

void EffectParameterEditor::setTextHandler(TextHandler handler) {
    textHandler_ = std::move(handler);
}

void EffectParameterEditor::setFontHandler(TextHandler handler) {
    fontHandler_ = std::move(handler);
}

void EffectParameterEditor::setKeyHandler(KeyHandler handler) {
    keyHandler_ = std::move(handler);
}

EffectParameterEditor::KeyState EffectParameterEditor::keyState(int valueIndex) const {
    return valueIndex >= 0 && valueIndex < static_cast<int>(state_.keys.size())
        ? state_.keys[static_cast<std::size_t>(valueIndex)]
        : KeyState::Static;
}

void EffectParameterEditor::setLinkHandler(std::function<void(int)> handler) {
    linkHandler_ = std::move(handler);
}

void EffectParameterEditor::resetValues(int index, int count) {
    const std::vector<float> defaults = effect_->defaultValues();
    bool changed = false;
    for (int i = index; i < index + count; ++i) {
        const auto at = static_cast<std::size_t>(i);
        changed = changed || state_.values[at] != defaults[at] || isMixed(i);
        state_.values[at] = defaults[at];
        if (isMixed(i)) {
            state_.mixed[at] = 0;
        }
    }
    if (changed) {
        showRows(index, count);
        if (changedHandler_) {
            changedHandler_(state_.values);
        }
    }
}

bool EffectParameterEditor::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::MouseButtonDblClick) {
        const auto reset = std::find_if(resets_.begin(), resets_.end(),
                                        [watched](const Reset& each) { return each.widget == watched; });
        if (reset != resets_.end()) {
            resetValues(reset->index, reset->count);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void EffectParameterEditor::showRows(int first, int count) {
    for (const Row& row : rows_) {
        if (row.first < first + count && first < row.first + row.count) {
            row.show();
        }
    }
}

void EffectParameterEditor::showAll() {
    for (const Row& row : rows_) {
        row.show();
    }
}

QString EffectParameterEditor::wordsAt(int line) const {
    return line < 0 ? state_.text : state_.text.section(QLatin1Char('\n'), line, line);
}

void EffectParameterEditor::setWords(int line, const QString& words) {
    if (line < 0) {
        state_.text = words;
    } else {
        QStringList lines = state_.text.split(QLatin1Char('\n'));
        while (lines.size() <= line) {
            lines.append(QString());
        }
        lines[line] = words;
        while (lines.size() > 1 && lines.last().isEmpty()) {
            lines.removeLast();
        }
        state_.text = lines.join(QLatin1Char('\n'));
    }
    if (textHandler_) {
        textHandler_(state_.text);
    }
}

void EffectParameterEditor::setValue(int index, float value) {
    if (index < 0 || index >= static_cast<int>(state_.values.size()) ||
        (state_.values[static_cast<std::size_t>(index)] == value && !isMixed(index))) {
        return;
    }
    state_.values[static_cast<std::size_t>(index)] = value;
    if (isMixed(index)) {
        state_.mixed[static_cast<std::size_t>(index)] = 0;
        showRows(index, 1);
    }
    if (changedHandler_) {
        changedHandler_(state_.values);
    }
}

void EffectParameterEditor::rebuild() {
    rows_.clear();
    resets_.clear();
    delete content_;
    content_ = new QWidget(this);
    layout()->addWidget(content_);
    auto* grid = new QGridLayout(content_);
    grid->setContentsMargins(4, 4, 4, 4);
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(8);
    if (!effect_) {
        auto* empty = new QLabel(tr("Select a node to edit its parameters."), content_);
        empty->setObjectName(QStringLiteral("effectParameterPlaceholder"));
        grid->addWidget(empty, 0, 0);
        grid->setRowStretch(1, 1);
        content_->show();
        return;
    }

    // Value index of every parameter (Choice ids decide visibility).
    const std::vector<EffectParameter> parameters = effect_->parameters();
    std::vector<int> firstValue;
    int nextValue = 0;
    for (const EffectParameter& parameter : parameters) {
        firstValue.push_back(nextValue);
        nextValue += parameter.floatCount();
    }
    const auto valueIndexOf = [&](const QString& id) {
        for (std::size_t i = 0; i < parameters.size(); ++i) {
            if (parameters[i].id == id) {
                return firstValue[i];
            }
        }
        return -1;
    };
    // Keyframe diamond for `count` floats from `index` (Number 1, Color 3).
    const auto addKey = [this](QWidget* editor, QHBoxLayout* line, const QString& id, int index,
                               int count) {
        auto* key = new QToolButton(editor);
        key->setObjectName(QStringLiteral("keyframe_%1").arg(id));
        key->setAutoRaise(true);
        connect(key, &QToolButton::clicked, this, [this, index, count] {
            if (keyHandler_) {
                keyHandler_(index, count);
            }
        });
        line->addWidget(key);
        rows_.push_back({index, count, [this, key, index, count] {
            // A group shows its strongest state (keyed > animated > static).
            KeyState state = KeyState::Static;
            for (int i = index; i < index + count; ++i) {
                state = std::max(state, keyState(i));
            }
            key->setText(state == KeyState::Keyed ? QStringLiteral("\u25C6")
                                                  : QStringLiteral("\u25C7"));
            key->setStyleSheet(state == KeyState::Static
                                   ? QStringLiteral("QToolButton { color: #7d848d; }")
                                   : QStringLiteral("QToolButton { color: #f0b040; }"));
            key->setToolTip(state == KeyState::Keyed
                                ? tr("Delete the keyframe at this frame")
                                : state == KeyState::Animated
                                    ? tr("Add a keyframe at this frame (animated)")
                                    : tr("Animate: set a keyframe at this frame"));
        }});
    };

    const auto resets = [this](QWidget* widget, int index, int count) {
        resets_.push_back({widget, index, count});
        widget->installEventFilter(this);
        widget->setToolTip(tr("Double-click to reset"));
    };

    // Section by section: a parameter added later stands at the end of the
    // values (projects count on it) but belongs to its own section.
    std::vector<QString> sections;
    std::vector<std::pair<std::size_t, std::size_t>> order; // section, parameter
    for (std::size_t p = 0; p < parameters.size(); ++p) {
        const auto known = std::find(sections.begin(), sections.end(), parameters[p].section);
        order.emplace_back(known - sections.begin(), p);
        if (known == sections.end()) {
            sections.push_back(parameters[p].section);
        }
    }
    std::sort(order.begin(), order.end());

    int row = 0;
    QString section;
    for (const auto& [place, p] : order) {
        const EffectParameter& parameter = parameters[p];
        const int index = firstValue[p];
        if (parameter.section != section) {
            section = parameter.section;
            auto* header = new QToolButton(content_);
            header->setObjectName(QStringLiteral("section_%1").arg(section));
            header->setText(section);
            header->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            header->setAutoRaise(true);
            header->setCheckable(true);
            header->setChecked(closed_.count(section) == 0);
            header->setArrowType(header->isChecked() ? Qt::DownArrow : Qt::RightArrow);
            connect(header, &QToolButton::toggled, this, [this, header, name = section](bool open) {
                header->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
                if (open) {
                    closed_.erase(name);
                } else {
                    closed_.insert(name);
                }
                showAll();
            });
            grid->addWidget(header, row++, 0, 1, 2);
        }
        if (parameter.panel || parameter.slot >= std::max(state_.inputs, effect_->inputList().shown)) {
            continue; // a panel of its own, or nothing is wired there
        }
        auto* label = new QLabel(parameter.label, content_);
        if (parameter.floatCount() > 0) {
            resets(label, index, parameter.floatCount());
        }
        label->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        label->setContentsMargins(0, 4, 0, 0);
        grid->addWidget(label, row, 0);
        auto* editor = new QWidget(content_);
        editor->setObjectName(QStringLiteral("parameter_%1").arg(parameter.id));
        grid->addWidget(editor, row, 1);
        ++row;
        if (const int choice = valueIndexOf(parameter.visibleIf); choice >= 0 || !section.isEmpty()) {
            rows_.push_back({std::max(0, choice), choice < 0 ? 0 : 1, [this, label, editor, choice, section, shown = parameter.visibleFor] {
                const bool chosen = choice < 0 ||
                    std::find(shown.begin(), shown.end(), static_cast<int>(state_.values[static_cast<std::size_t>(choice)])) !=
                        shown.end();
                const bool visible = chosen && closed_.count(section) == 0;
                label->setVisible(visible);
                editor->setVisible(visible);
            }});
        }
        const auto valueAt = [this](int i) {
            return std::function<float()>([this, i] { return state_.values[static_cast<std::size_t>(i)]; });
        };

        if (parameter.kind == EffectParameter::Kind::Font) {
            auto* line = new QHBoxLayout(editor);
            line->setContentsMargins(0, 0, 0, 0);
            auto* fonts = new QComboBox(editor);
            fonts->setObjectName(QStringLiteral("parameterFont"));
            // As narrow as the panel; the list opens as wide as its names.
            fonts->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            fonts->setMinimumContentsLength(8);
            fonts->addItem(tr("System font"), QString());
            for (const QString& family : fontFamilies()) {
                fonts->addItem(family, family);
            }
            connect(fonts, &QComboBox::currentIndexChanged, this, [this, fonts](int) {
                state_.font = fonts->currentData().toString();
                if (fontHandler_) {
                    fontHandler_(state_.font);
                }
            });
            line->addWidget(fonts, 1);
            rows_.push_back({Font, 1, [this, fonts] {
                const QSignalBlocker blocker(fonts);
                int entry = fonts->findData(state_.font);
                if (entry < 0) { // of a project from another computer
                    fonts->addItem(tr("%1 (missing)").arg(state_.font), state_.font);
                    entry = fonts->count() - 1;
                }
                fonts->setCurrentIndex(entry);
            }});
            continue;
        }

        if (parameter.kind == EffectParameter::Kind::Text && parameter.multiline) {
            auto* line = new QHBoxLayout(editor);
            line->setContentsMargins(0, 0, 0, 0);
            auto* field = new QPlainTextEdit(editor);
            field->setObjectName(QStringLiteral("parameterWords"));
            field->setTabChangesFocus(true);
            field->setFixedHeight(UiMetrics::scaled(field->font(), 4.5));
            connect(field, &QPlainTextEdit::textChanged, this, [this, field] {
                state_.text = field->toPlainText();
                if (textHandler_) {
                    textHandler_(state_.text);
                }
            });
            line->addWidget(field, 1);
            rows_.push_back({Words, 1, [this, field] {
                if (field->toPlainText() != state_.text) {
                    const QSignalBlocker blocker(field);
                    field->setPlainText(state_.text);
                }
            }});
            continue;
        }

        if (parameter.kind == EffectParameter::Kind::Text) {
            auto* line = new QHBoxLayout(editor);
            line->setContentsMargins(0, 0, 0, 0);
            auto* field = new QLineEdit(editor);
            field->setObjectName(QStringLiteral("parameterText"));
            field->setClearButtonEnabled(true);
            connect(field, &QLineEdit::textEdited, this,
                    [this, at = parameter.line](const QString& text) { setWords(at, text); });
            line->addWidget(field, 1);
            if (!parameter.fileFilter.isEmpty()) {
                // File path: the system dialog (Explorer on Windows) picks it;
                // the field stays editable for pasted paths.
                auto* browse = new QToolButton(editor);
                browse->setObjectName(QStringLiteral("parameterBrowse"));
                browse->setText(QStringLiteral("…"));
                browse->setToolTip(tr("Choose a file"));
                connect(browse, &QToolButton::clicked, this,
                        [this, field, at = parameter.line, title = parameter.label, filter = parameter.fileFilter] {
                            const QFileInfo current(wordsAt(at));
                            const QString start = current.exists() ? current.absolutePath() : QString();
                            const QString path = QFileDialog::getOpenFileName(this, title, start, filter);
                            if (path.isEmpty()) {
                                return;
                            }
                            const QSignalBlocker blocker(field);
                            field->setText(path);
                            setWords(at, path);
                        });
                line->addWidget(browse);
            }
            rows_.push_back({Words, 1, [this, field, at = parameter.line] {
                if (const QString words = wordsAt(at); field->text() != words) {
                    const QSignalBlocker blocker(field);
                    field->setText(words);
                }
            }});
            continue;
        }

        if (parameter.kind == EffectParameter::Kind::Choice) {
            auto* line = new QHBoxLayout(editor);
            line->setContentsMargins(0, 0, 0, 0);
            if (parameter.toggle) {
                auto* box = new QCheckBox(editor);
                box->setObjectName(QStringLiteral("toggle_%1").arg(parameter.id));
                box->setAccessibleName(parameter.label);
                connect(box, &QCheckBox::checkStateChanged, this, [this, box, index](Qt::CheckState state) {
                    box->setTristate(false);
                    setValue(index, state == Qt::Unchecked ? 0.0F : 1.0F);
                    showRows(index, 1); // those shown for this choice
                });
                line->addWidget(box, 1);
                rows_.push_back({index, 1, [this, box, index] {
                    const QSignalBlocker blocker(box);
                    box->setTristate(isMixed(index));
                    box->setCheckState(isMixed(index) ? Qt::PartiallyChecked
                                       : state_.values[static_cast<std::size_t>(index)] > 0.5F ? Qt::Checked : Qt::Unchecked);
                }});
                continue;
            }
            auto* combo = new ChoiceBox(editor);
            combo->addItems(parameter.choices);
            combo->setPlaceholderText(tr("— Mixed"));
            connect(combo, &QComboBox::currentIndexChanged, this,
                    [this, index](int choice) {
                        if (choice < 0) {
                            return;
                        }
                        setValue(index, static_cast<float>(choice));
                        showRows(index, 1); // those shown for this choice
                    });
            line->addWidget(combo, 1);
            rows_.push_back({index, 1, [this, combo, index] {
                const QSignalBlocker blocker(combo);
                combo->setCurrentIndex(isMixed(index) ? -1 : static_cast<int>(state_.values[static_cast<std::size_t>(index)]));
            }});
            continue;
        }
        if (parameter.kind == EffectParameter::Kind::Color) {
            auto* swatch = new QToolButton(editor);
            swatch->setObjectName(QStringLiteral("parameterSwatch"));
            swatch->setToolTip(tr("Pick a color"));
            const auto repaint = [this, swatch, index] {
                paintSwatch(swatch, state_.values[static_cast<std::size_t>(index)],
                            state_.values[static_cast<std::size_t>(index + 1)],
                            state_.values[static_cast<std::size_t>(index + 2)]);
            };
            rows_.push_back({index, 3, repaint});
            const QString channelNames[] = {QStringLiteral("R "), QStringLiteral("G "),
                                            QStringLiteral("B ")};
            auto* line = new QHBoxLayout(editor);
            line->setContentsMargins(0, 0, 0, 0);
            addKey(editor, line, parameter.id, index, 3);
            line->addWidget(swatch);
            for (int channel = 0; channel < 3; ++channel) {
                QDoubleSpinBox* box = spinBox(parameter, editor);
                box->setPrefix(channelNames[channel]);
                connect(box, &QDoubleSpinBox::valueChanged, this,
                        [this, index, channel, repaint](double v) {
                            setValue(index + channel, static_cast<float>(v));
                            repaint();
                        });
                line->addWidget(box, 1);
                rows_.push_back({index + channel, 1, [box, value = valueAt(index + channel)] {
                    const QSignalBlocker blocker(box);
                    box->setValue(value());
                }});
            }
            connect(swatch, &QToolButton::clicked, this, [this, index, parameter] {
                const QColor initial = QColor::fromRgbF(
                    std::clamp(state_.values[static_cast<std::size_t>(index)], 0.0F, 1.0F),
                    std::clamp(state_.values[static_cast<std::size_t>(index + 1)], 0.0F, 1.0F),
                    std::clamp(state_.values[static_cast<std::size_t>(index + 2)], 0.0F, 1.0F));
                const QColor picked = QColorDialog::getColor(initial, this, parameter.label);
                if (!picked.isValid()) {
                    return;
                }
                const float channels[] = {static_cast<float>(picked.redF()),
                                          static_cast<float>(picked.greenF()),
                                          static_cast<float>(picked.blueF())};
                for (int channel = 0; channel < 3; ++channel) {
                    state_.values[static_cast<std::size_t>(index + channel)] =
                        std::clamp(channels[channel], parameter.minimum, parameter.maximum);
                }
                showRows(index, 3);
                if (changedHandler_) {
                    changedHandler_(state_.values);
                }
            });
            continue;
        }

        // Number: keyframe diamond, slider for quick changes, spin box for
        // exact values.
        auto* line = new QHBoxLayout(editor);
        line->setContentsMargins(0, 0, 0, 0);
        if (parameter.keyed) {
            addKey(editor, line, parameter.id, index, 1);
        }
        QSlider* slider = nullptr;
        rows_.push_back({index, 1, numberControl(editor, line, parameter, valueAt(index), [this, index] { return isMixed(index); },
                                                 [this, index](float v) { setValue(index, v); }, &slider)});
        resets(slider, index, 1);
        auto* note = new QLabel(editor);
        note->setObjectName(QStringLiteral("note_%1").arg(parameter.id));
        line->addWidget(note);
        rows_.push_back({index, 1, [this, note, index] {
            const auto at = static_cast<std::size_t>(index);
            const QString text = at < state_.notes.size() ? state_.notes[at] : QString();
            if (note->text() != text) {
                note->setText(text);
            }
            note->setVisible(!text.isEmpty());
        }});
        if (!linkHandler_) {
            continue;
        }
        auto* link = new QToolButton(editor);
        link->setObjectName(QStringLiteral("link_%1").arg(parameter.id));
        link->setAutoRaise(true);
        link->setText(QStringLiteral("\u0192"));
        connect(link, &QToolButton::clicked, this, [this, index] {
            if (linkHandler_) {
                linkHandler_(index);
            }
        });
        line->addWidget(link);
        rows_.push_back({index, 1, [this, link, index] {
            const QString text = index < static_cast<int>(state_.links.size()) ? state_.links[static_cast<std::size_t>(index)]
                                                                        : QString();
            link->setStyleSheet(text.isEmpty() ? QStringLiteral("QToolButton { color: #7d848d; }")
                                               : QStringLiteral("QToolButton { color: #6ed6a0; font-weight: bold; }"));
            link->setToolTip(text.isEmpty() ? tr("Drive this value with an expression or a Math node")
                                            : tr("Driven by %1 (the control sets \"value\")").arg(text));
        }});
    }
    grid->setColumnStretch(1, 1);
    grid->setRowStretch(row, 1);
    showAll();
    content_->show();
}
