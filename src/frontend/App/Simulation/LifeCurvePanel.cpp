#include "LifeCurvePanel.h"

#include "App/Theme/UiMetrics.h"
#include "LifeCurvePlot.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>

namespace {

QDoubleSpinBox* spin(QWidget* parent, const char* name, double low, double high, double step, const QString& tip) {
    auto* box = new QDoubleSpinBox(parent);
    box->setObjectName(QLatin1String(name));
    box->setRange(low, high);
    box->setDecimals(3);
    box->setSingleStep(step);
    box->setKeyboardTracking(false); // an edit when it is typed, not while
    box->setToolTip(tip);
    return box;
}

template <typename Entry>
bool chosen(const std::vector<Entry>& entries, int index) { return index >= 0 && index < static_cast<int>(entries.size()); }

} // namespace

LifeCurvePanel::LifeCurvePanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("lifeCurvePanel"));
    auto* layout = new QVBoxLayout(this);
    const int gap = UiMetrics::scaled(font(), 0.3);
    layout->setContentsMargins(0, gap, 0, gap);
    layout->setSpacing(gap);
    layout->addWidget(new QLabel(tr("<b>Over the Life</b>"), this));

    which_ = new QComboBox(this);
    which_->setObjectName(QStringLiteral("lifeCurve"));
    which_->addItems({tr("Scale / Radius Multiplier"), tr("Opacity / Alpha Curve"), tr("Spin / Angular Velocity"), tr("Drag Multiplier"),
                      tr("Temperature Multiplier")});
    which_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    which_->setMinimumContentsLength(8);
    which_->setToolTip(tr("Which curve is shown; each multiplies what the node or its emitter says. Without keys a curve is 1 throughout."));
    clearCurve_ = new QPushButton(tr("Clear"), this);
    clearCurve_->setObjectName(QStringLiteral("lifeClear"));
    clearCurve_->setToolTip(tr("Remove all keys of this curve"));
    auto* head = new QHBoxLayout();
    head->addWidget(which_, 1);
    head->addWidget(clearCurve_);
    layout->addLayout(head);

    plot_ = new LifeCurvePlot(curves_, [this](int selected, bool done) {
        key_ = selected;
        done ? commit() : show();
    }, this);
    layout->addWidget(plot_);

    keyAt_ = spin(this, "lifeKeyAt", 0.0, 1.0, 0.05, tr("Where in the life the selected key is: 0 birth, 1 death"));
    keyValue_ = spin(this, "lifeKeyValue", 0.0, LifeCurves::Highest, 0.1, tr("The factor at the selected key"));
    auto* key = new QGridLayout();
    key->addWidget(new QLabel(tr("Age"), this), 0, 0);
    key->addWidget(keyAt_, 0, 1);
    key->addWidget(new QLabel(tr("Factor"), this), 1, 0);
    key->addWidget(keyValue_, 1, 1);
    key->setColumnStretch(1, 1);
    layout->addLayout(key);

    layout->addWidget(new QLabel(tr("Color Ramp (linear, above 1 as well)"), this));
    bar_ = new LifeRampBar(curves_, [this](int selected, bool done) {
        stop_ = selected;
        done ? commit() : show();
    }, this);
    layout->addWidget(bar_);
    auto* stop = new QGridLayout();
    stopAt_ = spin(this, "lifeStopAt", 0.0, 1.0, 0.05, tr("Where in the life the selected stop is: 0 birth, 1 death"));
    stop->addWidget(new QLabel(tr("Age"), this), 0, 0);
    stop->addWidget(stopAt_, 0, 1);
    const QString names[3] = {tr("Red"), tr("Green"), tr("Blue")};
    constexpr const char* Ids[3] = {"lifeStopRed", "lifeStopGreen", "lifeStopBlue"};
    for (int c = 0; c < 3; ++c) {
        auto* box = spin(this, Ids[c], 0.0, LifeCurves::Highest, 0.1, tr("Linear light of the selected stop; above 1 it glows"));
        stopColor_[static_cast<std::size_t>(c)] = box;
        stop->addWidget(new QLabel(names[c], this), c + 1, 0);
        stop->addWidget(box, c + 1, 1);
        connect(box, &QDoubleSpinBox::valueChanged, this, [this, c](double value) {
            if (chosen(curves_.ramp, stop_)) {
                curves_.ramp[static_cast<std::size_t>(stop_)].color[static_cast<std::size_t>(c)] = static_cast<float>(value);
                commit();
            }
        });
    }
    stop->setColumnStretch(1, 1);
    layout->addLayout(stop);

    connect(which_, &QComboBox::currentIndexChanged, this, [this] {
        key_ = -1;
        show();
    });
    connect(clearCurve_, &QPushButton::clicked, this, [this] {
        curves_.tracks[track()].clear();
        key_ = -1;
        commit();
    });
    // A number moves it past others: it is taken out and set again.
    const auto moveKey = [this] {
        auto& keys = curves_.tracks[track()];
        if (chosen(keys, key_)) {
            keys.erase(keys.begin() + key_);
            key_ = static_cast<int>(curves_.setKey(track(), static_cast<float>(keyAt_->value()), static_cast<float>(keyValue_->value())));
            commit();
        }
    };
    connect(keyAt_, &QDoubleSpinBox::valueChanged, this, moveKey);
    connect(keyValue_, &QDoubleSpinBox::valueChanged, this, moveKey);
    connect(stopAt_, &QDoubleSpinBox::valueChanged, this, [this](double at) {
        if (chosen(curves_.ramp, stop_)) {
            LifeCurves::Stop moved = curves_.ramp[static_cast<std::size_t>(stop_)];
            moved.at = static_cast<float>(at);
            curves_.ramp.erase(curves_.ramp.begin() + stop_);
            const auto place = std::upper_bound(curves_.ramp.begin(), curves_.ramp.end(), moved.at,
                                                [](float t, const LifeCurves::Stop& s) { return t < s.at; });
            stop_ = static_cast<int>(curves_.ramp.insert(place, moved) - curves_.ramp.begin());
            commit();
        }
    });
    show();
}

LifeCurves::Track LifeCurvePanel::track() const { return static_cast<LifeCurves::Track>(std::max(which_->currentIndex(), 0)); }

void LifeCurvePanel::setText(const QString& text) {
    LifeCurves curves = LifeCurves::parse(text.toStdString());
    if (curves.tracks == curves_.tracks && curves.ramp == curves_.ramp) {
        return; // its own edit comes back
    }
    curves_ = std::move(curves);
    key_ = stop_ = -1;
    show();
}

void LifeCurvePanel::commit() {
    show();
    if (changedHandler_) {
        changedHandler_(QString::fromStdString(curves_.text()));
    }
}

void LifeCurvePanel::show() {
    const auto& keys = curves_.tracks[track()];
    const bool key = chosen(keys, key_);
    const bool stop = chosen(curves_.ramp, stop_);
    const auto put = [](QDoubleSpinBox* box, bool enabled, double value) {
        const QSignalBlocker blocker(box);
        box->setEnabled(enabled);
        box->setValue(value);
    };
    {
        const QSignalBlocker blocker(keyValue_);
        keyValue_->setMinimum(track() == LifeCurves::Spin ? -LifeCurves::Highest : 0.0);
    }
    put(keyAt_, key, key ? keys[static_cast<std::size_t>(key_)].at : 0.0);
    put(keyValue_, key, key ? keys[static_cast<std::size_t>(key_)].value : 1.0);
    const LifeCurves::Stop shown = stop ? curves_.ramp[static_cast<std::size_t>(stop_)] : LifeCurves::Stop();
    put(stopAt_, stop, shown.at);
    for (std::size_t c = 0; c < 3; ++c) {
        put(stopColor_[c], stop, shown.color[c]);
    }
    clearCurve_->setEnabled(!keys.empty());
    plot_->show(track(), key_);
    bar_->show(stop_);
}
