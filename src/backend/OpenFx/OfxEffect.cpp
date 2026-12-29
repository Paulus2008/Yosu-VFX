#include "OfxEffect.h"

#include "OfxFrames.h"

#include "backend/Effects/Catalog/Library/EffectLibrary.h"

#include <QSet>

namespace {

using namespace EffectLibrary;
using Kind = OfxParameterInfo::Kind;
using Unit = OfxParameterInfo::Unit;

QString tr(const char* text) { return QCoreApplication::translate("OpenFx", text); }

// The slots pictures go into; the mask slot is the program's own.
constexpr int Slots[] = {EffectPorts::Main, EffectPorts::Second, EffectPorts::Motion, EffectPorts::Garbage, EffectPorts::Holdout, EffectPorts::Core};

QString oneLine(QString text) { return text.replace(QLatin1Char('\\'), QLatin1String("\\\\")).replace(QLatin1Char('\n'), QLatin1String("\\n")); }

std::string withLines(const QString& line) {
    QString text;
    for (qsizetype at = 0; at < line.size(); ++at) {
        const bool escaped = line[at] == QLatin1Char('\\') && at + 1 < line.size() && (line[at + 1] == QLatin1Char('n') || line[at + 1] == QLatin1Char('\\'));
        at += escaped ? 1 : 0;
        text += escaped && line[at] == QLatin1Char('n') ? QLatin1Char('\n') : line[at];
    }
    return text.toStdString();
}

class OfxNode final : public EffectDefinition {
public:
    explicit OfxNode(OfxPluginInfo info) : info_(std::make_shared<const OfxPluginInfo>(std::move(info))) {
        QStringList texts;
        for (const OfxParameterInfo& each : info_->parameters) {
            if (each.isText()) {
                texts.append(each.multiline ? oneLine(each.text) : QString(each.text).replace(QLatin1Char('\n'), QLatin1Char(' ')));
            }
        }
        int line = 0;
        for (const OfxParameterInfo& each : info_->parameters) {
            addParameter(each, texts, &line);
        }
        int slot = 0;
        for (const OfxClipInfo& clip : info_->clips) {
            const int port = slot < static_cast<int>(std::size(Slots)) ? Slots[slot++] : -1;
            slots_.push_back(port);
            if (port >= 0) {
                ports_.push_back({port, clip.label, clip.mask ? EffectStream::Mask : EffectStream::Image, !clip.optional});
            }
        }
        std::sort(ports_.begin(), ports_.end(), [](const EffectPort& a, const EffectPort& b) { return a.index < b.index; });
        if (!info_->clips.empty()) {
            const auto after = std::find_if(ports_.begin(), ports_.end(), [](const EffectPort& each) { return each.index > EffectPorts::Mask; });
            ports_.insert(after, {EffectPorts::Mask, QCoreApplication::translate("Effects", "Mask"), EffectStream::Mask, false});
        }
    }

    QString id() const override { return info_->nodeId(); }
    QString name() const override { return info_->label; }
    EffectCategory category() const override { return EffectCategory::Plugin; }
    QString group() const override { return info_->group.section(QLatin1Char('/'), 0, 0); }
    std::vector<EffectParameter> parameters() const override { return parameters_; }
    bool timeDependent() const override { return true; } // nobody but the plugin knows
    std::vector<EffectPort> inputPorts() const override { return ports_; }
    QString note() const override { return info_->description; }
    bool build(const std::vector<float>&, const EffectContext&, EffectChain*) const override { return false; } // it is rendered: plugin()

    std::shared_ptr<OfxRecipe> plugin(const std::vector<float>& values, const EffectContext& context) const override {
        auto recipe = std::make_shared<OfxRecipe>();
        recipe->plugin = info_;
        recipe->values.assign(values.begin(), values.end());
        const QStringList lines = context.text.split(QLatin1Char('\n'));
        for (const OfxParameterInfo& each : info_->parameters) {
            if (each.isText()) {
                const QString line = lines.value(static_cast<qsizetype>(recipe->texts.size()));
                recipe->texts.push_back(each.multiline ? withLines(line) : line.toStdString());
            }
        }
        recipe->frame = static_cast<double>(context.sourceFrame);
        recipe->first = static_cast<double>(context.sourceFrame - context.frame);
        recipe->frames = static_cast<double>(std::max<qint64>(1, context.totalFrames));
        recipe->rate = std::max(1.0, context.rate.framesPerSecond());
        recipe->width = context.pictureSize.width() / static_cast<double>(context.pixelScale);
        recipe->height = context.pictureSize.height() / static_cast<double>(context.pixelScale);
        return recipe;
    }
    std::vector<OfxFrameInput> pluginFrames(const OfxRecipe& recipe) const override { return ofxFramesNeeded(recipe); }
    int pluginPort(std::size_t clip) const override { return clip < slots_.size() ? slots_[clip] : -1; }

private:
    void addParameter(const OfxParameterInfo& each, const QStringList& texts, int* line) {
        const std::size_t first = parameters_.size();
        const QString name = QString::fromStdString(each.name);
        if (each.isText()) {
            // The text of a node is one: lines of it.
            const QString all = *line == 0 ? texts.join(QLatin1Char('\n')) : texts.value(*line);
            EffectParameter made = text(name, each.label, all);
            made.line = (*line)++;
            made.words = true;
            made.fileFilter = each.kind == Kind::File ? tr("All files (*)") : QString();
            parameters_.push_back(std::move(made));
        } else if (each.kind == Kind::Choice) {
            parameters_.push_back(choice(name, each.label, each.choices.isEmpty() ? QStringList{QString()} : each.choices, static_cast<int>(each.value[0])));
        } else if (each.kind == Kind::Boolean) {
            parameters_.push_back(toggle(name, each.label, each.value[0] > 0.5));
        } else if (each.kind == Kind::Color) {
            EffectParameter made = color(name, each.label, {static_cast<float>(each.value[0]), static_cast<float>(each.value[1]), static_cast<float>(each.value[2])},
                                         static_cast<float>(std::max({each.maximum[0], each.maximum[1], each.maximum[2]})));
            made.minimum = static_cast<float>(std::min({each.minimum[0], each.minimum[1], each.minimum[2]}));
            parameters_.push_back(std::move(made));
            if (each.dimension == 4) {
                parameters_.push_back(numberOf(each, 3, name + QStringLiteral(".a"), tr("%1 Alpha").arg(each.label)));
            }
        } else {
            for (int part = 0; part < each.dimension; ++part) {
                const QString partName = each.parts[static_cast<std::size_t>(part)].toUpper();
                parameters_.push_back(numberOf(each, part, each.dimension == 1 ? name : QStringLiteral("%1.%2").arg(name).arg(part),
                                               each.dimension == 1 ? each.label : QStringLiteral("%1 %2").arg(each.label, partName)));
            }
        }
        for (std::size_t index = first; index < parameters_.size(); ++index) {
            parameters_[index].section = each.group;
            parameters_[index].keyed = each.animates && !each.isText();
        }
    }

    static EffectParameter numberOf(const OfxParameterInfo& each, int part, QString id, QString label) {
        const auto at = static_cast<std::size_t>(part);
        EffectParameter made = number(std::move(id), std::move(label), static_cast<float>(each.minimum[at]), static_cast<float>(each.maximum[at]),
                                      static_cast<float>(each.value[at]),
                                      each.units[at] == Unit::Width ? tr("widths") : each.units[at] == Unit::Height ? tr("heights") : QString());
        made.sliderMinimum = static_cast<float>(each.shownMinimum[at]);
        made.sliderMaximum = static_cast<float>(each.shownMaximum[at]);
        // Of a range without end nothing sensible is known.
        if (made.sliderMaximum - made.sliderMinimum > 1.0e5F || made.sliderMaximum <= made.sliderMinimum) {
            made.sliderMinimum = std::max(made.minimum, std::min(0.0F, made.defaultValue * 2.0F));
            made.sliderMaximum = std::min(made.maximum, std::max(1.0F, made.defaultValue * 2.0F));
        }
        made.step = each.step > 0.0 ? static_cast<float>(each.step) : 0.0F;
        made.decimals = each.kind == Kind::Integer ? 0 : each.decimals;
        return made;
    }

    std::shared_ptr<const OfxPluginInfo> info_;
    std::vector<EffectParameter> parameters_;
    std::vector<EffectPort> ports_;
    std::vector<int> slots_; // per clip its port; -1: more than a node has
};

} // namespace

std::vector<std::unique_ptr<const EffectDefinition>> ofxNodes(const std::vector<OfxPluginInfo>& plugins) {
    std::vector<std::unique_ptr<const EffectDefinition>> nodes;
    QSet<QString> known;
    for (const OfxPluginInfo& plugin : plugins) {
        if (plugin.refusal.isEmpty() && !known.contains(plugin.nodeId())) {
            known.insert(plugin.nodeId());
            nodes.push_back(std::make_unique<OfxNode>(plugin));
        }
    }
    return nodes;
}
