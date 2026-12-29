#pragma once

#include "backend/Effects/Catalog/EffectCatalog.h"

#include <QCoreApplication>

#include <functional>
#include <utility>

// The effect library, one module per category. Each module registers its
// effects with the catalog; nothing else knows the concrete effects.
namespace EffectLibrary {

void addColorEffects(EffectCatalog& catalog);
void addBlurSharpenEffects(EffectCatalog& catalog);
void addStylizeEffects(EffectCatalog& catalog);
void addOverlayEffects(EffectCatalog& catalog);
void addTextEffects(EffectCatalog& catalog);
void addCreditEffects(EffectCatalog& catalog);
void addCompositeEffects(EffectCatalog& catalog);
void addTransformEffects(EffectCatalog& catalog);
void addChannelEffects(EffectCatalog& catalog);
void addCryptomatteEffect(EffectCatalog& catalog);
void addDeepEffects(EffectCatalog& catalog);
void addWarpEffects(EffectCatalog& catalog);
void addDefocusEffects(EffectCatalog& catalog);
void addMotionEffects(EffectCatalog& catalog);
void addPaintEffects(EffectCatalog& catalog);
void addPlanarEffects(EffectCatalog& catalog);
void addMaskEffects(EffectCatalog& catalog);
void addKeyingEffects(EffectCatalog& catalog);
void addTransitionEffects(EffectCatalog& catalog);
void addScene3DEffects(EffectCatalog& catalog);
void addSimulationEffects(EffectCatalog& catalog);
void addSubnetEffects(EffectCatalog& catalog);

// Small definitions are described as data instead of one class each.
class DefinedEffect final : public EffectDefinition {
public:
    using Builder = std::function<bool(const std::vector<float>&, const EffectContext&,
                                       EffectChain*)>;
    using CurveBuilder = std::function<std::optional<MathCurve>(
        const std::vector<float>&, const QString&, QString*, const MathFrame&)>;
    using MotionBuilder = std::function<std::optional<MotionMatrix>(const std::vector<float>&)>;
    using CornersBuilder = std::function<std::optional<std::array<float, 8>>(const std::vector<float>&)>;
    using DeepBuilder = std::function<void(const std::vector<float>&, const EffectContext&, DeepRecipeNode*)>;
    using OverscanBuilder = std::function<float(const std::vector<float>&, const EffectContext&)>;

    DefinedEffect(QString id, QString name, EffectCategory category,
                  std::vector<EffectParameter> parameters, Builder builder,
                  bool timeDependent = false)
        : id_(std::move(id)), name_(std::move(name)), category_(category),
          parameters_(std::move(parameters)), builder_(std::move(builder)),
          timeDependent_(timeDependent) {}

    QString id() const override { return id_; }
    QString name() const override { return name_; }
    EffectCategory category() const override { return category_; }
    QString group() const override { return group_; }
    std::vector<EffectParameter> parameters() const override { return parameters_; }
    bool timeDependent() const override { return timeDependent_; }
    bool usesMedia() const override { return usesMedia_; }
    bool build(const std::vector<float>& values, const EffectContext& context,
               EffectChain* chain) const override {
        return builder_(values, context, chain);
    }
    std::vector<EffectPort> inputPorts() const override {
        return ports_ ? *ports_ : EffectDefinition::inputPorts();
    }
    const InputList& inputList() const override { return inputList_; }
    ListRole listRole() const override { return listRole_; }
    EffectStream outputStream() const override { return output_; }
    std::optional<MathCurve> curve(const std::vector<float>& values, const QString& text,
                                   QString* error, const MathFrame& frame) const override {
        return curve_ ? curve_(values, text, error, frame) : std::nullopt;
    }
    bool premasks(const std::vector<float>& values) const override {
        return premaskIndex_ >= 0 && values[static_cast<std::size_t>(premaskIndex_)] > 0.5F;
    }
    RotoContent rotoContent() const override { return rotoContent_; }
    bool usesGrid() const override { return usesGrid_; }
    ChannelRole channelRole() const override { return channelRole_; }
    float overscan(const std::vector<float>& values, const EffectContext& context) const override {
        return overscan_ ? overscan_(values, context) : 0.0F;
    }
    bool usesNeighbours(const std::vector<float>& values) const override {
        return neighboursIndex_ >= 0 && values[static_cast<std::size_t>(neighboursIndex_)] > 0.5F;
    }
    std::optional<std::array<float, 8>> corners(const std::vector<float>& values) const override {
        return corners_ ? corners_(values) : std::nullopt;
    }
    bool usesFootage() const override { return usesFootage_; }
    std::optional<MotionMatrix> motion(const std::vector<float>& values) const override {
        return motion_ ? motion_(values) : std::nullopt;
    }
    std::optional<SceneOp> sceneOp() const override { return sceneOp_; }
    bool deepNode(const std::vector<float>& values, const EffectContext& context, DeepRecipeNode* node) const override {
        if (deep_) {
            deep_(values, context, node);
        }
        return deep_ != nullptr;
    }
    AlphaRole alphaRole() const override { return alphaRole_; }
    QString note() const override { return note_; }

    // A 3D node (EffectDefinition::sceneOp).
    DefinedEffect& setSceneOp(SceneOp op) {
        sceneOp_ = op;
        return *this;
    }
    std::optional<SimulationOp> simulationOp() const override { return simulationOp_; }
    DefinedEffect& setSimulationOp(SimulationOp op) {
        simulationOp_ = op;
        return *this;
    }
    // A growing list of inputs (EffectDefinition::inputList), after setPorts().
    DefinedEffect& setInputList(InputList list, ListRole role = ListRole::None) {
        inputList_ = std::move(list);
        listRole_ = role;
        for (int slot = 0; slot < inputList_.shown; ++slot) {
            ports_->push_back(inputList_.at(slot));
        }
        return *this;
    }
    // A deep node (EffectDefinition::deepNode).
    DefinedEffect& setDeep(DeepBuilder deep) {
        deep_ = std::move(deep);
        return *this;
    }
    DefinedEffect& setNote(QString note) {
        note_ = std::move(note);
        return *this;
    }
    // The subcategory in the library (EffectDefinition::group).
    DefinedEffect& setGroup(QString group) {
        group_ = std::move(group);
        return *this;
    }
    // A media node (EffectDefinition::usesMedia).
    DefinedEffect& setUsesMedia(bool usesMedia) {
        usesMedia_ = usesMedia;
        return *this;
    }
    // The index of the Mask Stage value (maskStage()), see premasks().
    DefinedEffect& setPremask(int valueIndex) {
        premaskIndex_ = valueIndex;
        return *this;
    }
    DefinedEffect& setRotoContent(RotoContent content) {
        rotoContent_ = content;
        return *this;
    }
    DefinedEffect& setUsesGrid(bool usesGrid) {
        usesGrid_ = usesGrid;
        return *this;
    }
    DefinedEffect& setChannelRole(ChannelRole role) {
        channelRole_ = role;
        return *this;
    }
    DefinedEffect& setOverscan(OverscanBuilder overscan) {
        overscan_ = std::move(overscan);
        return *this;
    }
    // The index of the value that switches the motion blur on.
    DefinedEffect& setNeighbours(int valueIndex) {
        neighboursIndex_ = valueIndex;
        return *this;
    }
    DefinedEffect& setCorners(CornersBuilder corners) {
        corners_ = std::move(corners);
        return *this;
    }
    DefinedEffect& setUsesFootage(bool usesFootage) {
        usesFootage_ = usesFootage;
        return *this;
    }
    // A node with a Curve output (EffectDefinition::curve).
    DefinedEffect& setCurve(CurveBuilder curve) {
        curve_ = std::move(curve);
        return *this;
    }
    // A node with a Transform output (EffectDefinition::motion).
    DefinedEffect& setMotion(MotionBuilder motion) {
        motion_ = std::move(motion);
        return *this;
    }
    // What the node does to the alpha state (EffectDefinition::alphaRole).
    DefinedEffect& setAlphaRole(AlphaRole role) {
        alphaRole_ = role;
        return *this;
    }
    // Other ports than the default (image in + optional mask), and the
    // stream of the output.
    DefinedEffect& setPorts(std::vector<EffectPort> ports, EffectStream output) {
        ports_ = std::move(ports);
        output_ = output;
        return *this;
    }

private:
    std::optional<std::vector<EffectPort>> ports_;
    InputList inputList_;
    ListRole listRole_ = ListRole::None;
    CurveBuilder curve_;
    MotionBuilder motion_;
    CornersBuilder corners_;
    DeepBuilder deep_;
    OverscanBuilder overscan_;
    ChannelRole channelRole_ = ChannelRole::None;
    bool usesGrid_ = false;
    int neighboursIndex_ = -1;
    std::optional<SceneOp> sceneOp_;
    std::optional<SimulationOp> simulationOp_;
    EffectStream output_ = EffectStream::Image;
    QString note_;
    AlphaRole alphaRole_ = AlphaRole::Straight;
    bool usesMedia_ = false;
    RotoContent rotoContent_ = RotoContent::None;
    bool usesFootage_ = false;
    int premaskIndex_ = -1;
    QString id_;
    QString name_;
    EffectCategory category_;
    QString group_;
    std::vector<EffectParameter> parameters_;
    Builder builder_;
    bool timeDependent_ = false;
};

inline EffectParameter number(QString id, QString label, float minimum, float maximum,
                              float defaultValue, QString unit = {}) {
    EffectParameter parameter;
    parameter.id = std::move(id);
    parameter.label = std::move(label);
    parameter.minimum = minimum;
    parameter.maximum = maximum;
    parameter.defaultValue = defaultValue;
    parameter.unit = std::move(unit);
    return parameter;
}

inline EffectParameter color(QString id, QString label, std::array<float, 3> defaultColor,
                             float maximum = 1.0F) {
    EffectParameter parameter;
    parameter.id = std::move(id);
    parameter.label = std::move(label);
    parameter.kind = EffectParameter::Kind::Color;
    parameter.maximum = maximum;
    parameter.defaultColor = defaultColor;
    return parameter;
}

inline EffectParameter choice(QString id, QString label, QStringList choices,
                              int defaultIndex = 0) {
    EffectParameter parameter;
    parameter.id = std::move(id);
    parameter.label = std::move(label);
    parameter.kind = EffectParameter::Kind::Choice;
    parameter.choices = std::move(choices);
    parameter.maximum = static_cast<float>(parameter.choices.size() - 1);
    parameter.defaultValue = static_cast<float>(defaultIndex);
    return parameter;
}

// Off or on.
inline EffectParameter toggle(QString id, QString label, bool on = false) {
    EffectParameter parameter = choice(std::move(id), std::move(label), {QStringLiteral("0"), QStringLiteral("1")}, on ? 1 : 0);
    parameter.toggle = true;
    return parameter;
}

inline EffectParameter text(QString id, QString label, QString defaultText) {
    EffectParameter parameter;
    parameter.id = std::move(id);
    parameter.label = std::move(label);
    parameter.kind = EffectParameter::Kind::Text;
    parameter.defaultText = std::move(defaultText);
    return parameter;
}

// What a text node writes, and its font (EffectInstance::text, ::font).
inline EffectParameter words(QString label, QString defaultText) {
    EffectParameter parameter = text(QStringLiteral("text"), std::move(label), std::move(defaultText));
    parameter.multiline = true;
    return parameter;
}
inline EffectParameter font(QString label) {
    EffectParameter parameter;
    parameter.id = QStringLiteral("font");
    parameter.label = std::move(label);
    parameter.kind = EffectParameter::Kind::Font;
    return parameter;
}

// A Text parameter holding a file path, chosen in the system file dialog.
// `line`: of the node's text (EffectParameter::line).
inline EffectParameter file(QString id, QString label, QString filter, int line = -1) {
    EffectParameter parameter = text(std::move(id), std::move(label), QString());
    parameter.line = line;
    parameter.fileFilter = std::move(filter);
    return parameter;
}

// Added after projects were saved: those mean `value` (missingValue).
inline EffectParameter addedLater(EffectParameter parameter, float value) {
    parameter.missingValue = value;
    return parameter;
}

// Shown only while Choice `choiceId` is one of `choices`.
inline EffectParameter visibleIf(EffectParameter parameter, QString choiceId,
                                 std::vector<int> choices) {
    parameter.visibleIf = std::move(choiceId);
    parameter.visibleFor = std::move(choices);
    return parameter;
}

// A step of the spin box, and what the slider covers (else all of it).
inline EffectParameter stepped(EffectParameter parameter, float step, float sliderMinimum = 0.0F,
                               float sliderMaximum = 0.0F) {
    parameter.step = step;
    parameter.sliderMinimum = sliderMinimum;
    parameter.sliderMaximum = sliderMaximum;
    return parameter;
}

// The parameters as a group of the editor.
inline std::vector<EffectParameter> inSection(const QString& title, std::vector<EffectParameter> parameters) {
    for (EffectParameter& parameter : parameters) {
        parameter.section = title;
    }
    return parameters;
}

// The edge of a mask (Kernels/MaskOffset.h): px it moves out, px it runs over.
inline EffectParameter maskOffsetParameter(QString id, float value) {
    return number(std::move(id), QCoreApplication::translate("Effects", "Offset (Dilate / Erode)"), -250.0F, 250.0F, value,
                  QStringLiteral("px"));
}
inline EffectParameter maskSoftnessParameter(QString id) {
    return number(std::move(id), QCoreApplication::translate("Effects", "Edge Softness"), 0.0F, 250.0F, 0.0F, QStringLiteral("px"));
}

// The names of MergeMode, in its order.
QStringList mergeModeNames();

// Rec. 709 luminance weights (the default working spaces).
inline constexpr std::array<float, 3> Rec709Luma{0.2126F, 0.7152F, 0.0722F};

} // namespace EffectLibrary
