#include "SimulationGraph.h"

#include "EffectStack.h"

#include "backend/Files/FileStamps.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/Scene3D/Model/Hash64.h"
#include "backend/Simulation/LifeCurves.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <mutex>
#include <unordered_map>

namespace {

const EffectInstance* nodeOf(const EffectStack& stack, int endpoint) {
    const int index = stack.indexOfNode(endpoint);
    return index < 0 ? nullptr : &stack.instances()[static_cast<std::size_t>(index)];
}

// Documents are immutable and shared: what they hold is hashed once.
template <typename Document>
std::uint64_t contentOf(const std::shared_ptr<const Document>& document) {
    if (!document) {
        return 0;
    }
    struct Known {
        std::weak_ptr<const Document> document;
        std::uint64_t value;
    };
    static std::mutex mutex;
    static std::unordered_map<const Document*, Known> known;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto found = known.find(document.get());
        if (found != known.end() && found->second.document.lock() == document) {
            return found->second.value;
        }
    }
    const QByteArray bytes = QJsonDocument(document->toJson()).toJson(QJsonDocument::Compact);
    Hasher64 hasher;
    hasher.addBytes(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    const std::lock_guard<std::mutex> lock(mutex);
    for (auto it = known.begin(); it != known.end();) {
        it = it->second.document.expired() ? known.erase(it) : std::next(it);
    }
    known.insert_or_assign(document.get(), Known{document, hasher.value()});
    return hasher.value();
}

void addText(Hasher64& hasher, const QString& text) {
    const QByteArray bytes = text.toUtf8();
    hasher.add(static_cast<std::uint64_t>(bytes.size()));
    hasher.addBytes(bytes.constData(), static_cast<std::size_t>(bytes.size()));
}

class Identity final {
public:
    // `pictures`: of all that is seen, else of what is simulated.
    Identity(const EffectStack& stack, const EffectContext& context, bool pictures = false) : stack_(stack), context_(context), pictures_(pictures) {}

    void addNumber(int number) { hasher_.add(number); }

    void add(int endpoint) {
        hasher_.add(endpoint / EffectStack::OutputStep); // which of its outputs
        if (endpoint == EffectStack::MediaIn) {
            hasher_.add('c');
            addSource(context_.clip);
            return;
        }
        const EffectInstance* node = nodeOf(stack_, endpoint);
        if (!node) {
            hasher_.add('-');
            return;
        }
        const std::optional<SimulationOp> kind = SimulationGraph::opOf(stack_, endpoint);
        if (!pictures_ && (kind == SimulationOp::LiquidSurface || (kind == SimulationOp::Age && isLookOnly(*node)))) { // looks
            add(node->input);
            return;
        }
        // Named by the order it is reached in, whatever its id.
        const auto [known, first] = numbers_.try_emplace(node->nodeId, static_cast<int>(numbers_.size()));
        hasher_.add(known->second);
        if (!first) {
            return;
        }
        const std::optional<SimulationOp> op = SimulationGraph::opOf(stack_, endpoint);
        const int values = pictures_ ? -1 : countedValues(op);
        addText(hasher_, node->effectId);
        if (const EffectDefinition* definition = pictures_ ? EffectCatalog::instance().find(node->effectId) : nullptr) {
            usesTime_ = usesTime_ || definition->timeDependent(); // may count from the start of the clip
        }
        hasher_.add(node->enabled);
        const std::vector<float> all = stack_.valuesOf(*node, still());
        for (int i = 0; i < static_cast<int>(all.size()) && (values < 0 || i < values); ++i) {
            const KeyframeTrack* track = node->animation.track(i);
            hasher_.add(track ? 0.0F : all[static_cast<std::size_t>(i)]);
            if (track) {
                EffectAnimation alone;
                alone.setTrack(i, *track);
                const QByteArray keys = QJsonDocument(alone.toJson()).toJson(QJsonDocument::Compact);
                hasher_.addBytes(keys.constData(), static_cast<std::size_t>(keys.size()));
            }
        }
        addSource(node->media);
        addTextOf(*node, op);
        addText(hasher_, node->font);
        hasher_.add(contentOf(node->roto));
        hasher_.add(contentOf(node->grid));
        hasher_.add(contentOf(node->track));
        hasher_.add(contentOf(node->cameraTrack));
        usesTime_ = usesTime_ || (op != SimulationOp::FieldExpression && MathCurve::usesTime(node->text)); // its time is that of the simulation
        for (const ParameterLink& link : node->links.all()) {
            if (values >= 0 && link.valueIndex >= values) {
                continue;
            }
            hasher_.add(link.valueIndex);
            addText(hasher_, link.expression);
            usesTime_ = usesTime_ || MathCurve::usesTime(link.expression);
            add(link.node > 0 ? link.node : EffectStack::Unconnected);
        }
        for (int port = 0; port < node->portCount(); ++port) {
            const bool counts = pictures_ || op != SimulationOp::Subnet || port != EffectPorts::CameraDock; // only sees it
            if (counts && node->inputAt(port) != EffectStack::Unconnected) {
                hasher_.add(port);
                add(node->inputAt(port));
            }
        }
        if (op == SimulationOp::Subnet) {
            add(SimulationGraph::outputNodeOf(stack_, node->nodeId));
        }
    }

    std::uint64_t value() {
        hasher_.add(context_.rate.num);
        hasher_.add(context_.rate.den);
        hasher_.add(context_.timelineSize.width());
        hasher_.add(context_.timelineSize.height());
        hasher_.add(context_.retime.speedPermille);
        hasher_.add(context_.retime.reverse);
        hasher_.add(context_.retime.sampling ? static_cast<int>(*context_.retime.sampling) : -1);
        if (pictures_) {
            hasher_.add(context_.pictures);
        }
        if (usesTime_) { // expressions read the frame of the timeline as well
            hasher_.add(context_.frame - context_.sourceFrame);
            hasher_.add(context_.totalFrames);
        }
        return hasher_.value();
    }

private:
    // A picture source by its name and what its files are now.
    void addSource(const QString& address) {
        addText(hasher_, address);
        if (!address.isEmpty()) {
            hasher_.add(FileStamps::shared().of(MediaAddress::parse(address).path));
        }
    }
    void addTextOf(const EffectInstance& node, std::optional<SimulationOp> op) {
        if (op == SimulationOp::Subnet) {
            return; // what it is frozen with
        }
        if (op == SimulationOp::Age && !pictures_) { // the other curves are looks
            LifeCurves drag;
            drag.tracks[LifeCurves::Drag] = LifeCurves::parse(node.text.toStdString()).tracks[LifeCurves::Drag];
            hasher_.addString(drag.text());
            return;
        }
        addText(hasher_, node.text);
        const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
        const std::vector<EffectParameter> parameters = definition ? definition->parameters() : std::vector<EffectParameter>();
        if (std::none_of(parameters.begin(), parameters.end(), [](const EffectParameter& p) { return !p.fileFilter.isEmpty(); })) {
            return;
        }
        const QStringList lines = node.text.split(QLatin1Char('\n')); // a line a file
        for (const QString& line : lines) {
            hasher_.add(line.isEmpty() ? 0 : FileStamps::shared().of(op == SimulationOp::VolumeFile ? FileStamps::sequenceOf(line) : MediaAddress::parse(line).path));
        }
    }
    // Changes how particles look and not where they are.
    static bool isLookOnly(const EffectInstance& node) {
        const bool drags = node.animation.track(AgeValues::Drag) || node.valuesAt(0)[AgeValues::Drag] != 0.0F ||
                           std::any_of(node.links.all().begin(), node.links.all().end(), [](const ParameterLink& link) { return link.valueIndex == AgeValues::Drag; });
        return !node.enabled || (!drags && LifeCurves::parse(node.text.toStdString()).isNeutral(LifeCurves::Drag));
    }
    // Values without what moves them: that is added by itself.
    EffectContext still() const {
        EffectContext context = context_;
        context.sourceFrame = 0;
        context.pictureSize = {}; // whatever size it is looked at
        context.frame = 0;
        return context;
    }
    // How many of its values the simulation depends on; -1: all.
    static int countedValues(std::optional<SimulationOp> op) {
        if (!op) {
            return -1;
        }
        switch (*op) {
        case SimulationOp::Subnet: return SubnetValues::Look;
        case SimulationOp::Output: return 0;
        case SimulationOp::Emitter: return EmitterValues::Look;
        case SimulationOp::Spawn: return SpawnValues::Look;
        case SimulationOp::Age: return AgeValues::Look;
        case SimulationOp::VolumeFile: return VolumeFileValues::Look;
        case SimulationOp::VolumeSolver: return SolverValues::Look;
        case SimulationOp::VolumeUpres: return UpresValues::Look;
        case SimulationOp::RigidFracture: return FractureValues::Look;
        case SimulationOp::RigidDebris: return RigidDebrisValues::Look;
        case SimulationOp::Whitewater: return WhitewaterValues::Look;
        case SimulationOp::Granular: return GranularSolverValues::Look;
        case SimulationOp::Deformable: return DeformableValues::Look;
        case SimulationOp::PaintField: return PaintFieldValues::Brush;
        default: return -1;
        }
    }

    const EffectStack& stack_;
    const EffectContext& context_;
    const bool pictures_;
    Hasher64 hasher_;
    std::unordered_map<int, int> numbers_;
    bool usesTime_ = false;
};

} // namespace

std::optional<SimulationOp> SimulationGraph::opOf(const EffectStack& stack, int endpoint) {
    const EffectInstance* node = nodeOf(stack, endpoint);
    const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
    return definition ? definition->simulationOp() : std::nullopt;
}

int SimulationGraph::outputNodeOf(const EffectStack& stack, int container) {
    const int id = EffectStack::nodeOfEndpoint(container);
    for (const EffectInstance& node : stack.instances()) {
        if (node.container == id && opOf(stack, node.nodeId) == SimulationOp::Output) {
            return node.nodeId;
        }
    }
    return EffectStack::Unconnected;
}

const SimulationGraph::Output& SimulationGraph::outputInfo(SimulationOutput output) {
    const auto text = [](const char* name) { return QCoreApplication::translate("Effects", name); };
    static const Output outputs[SimulationOutputCount] = {{SimulationOutput::Particles, text("Particles / Geometry"), EffectStream::Scene},
                                                          {SimulationOutput::Volume, text("Volume Grid"), EffectStream::Scene},
                                                          {SimulationOutput::Deep, text("Deep Stream"), EffectStream::Deep},
                                                          {SimulationOutput::Picture, text("rgba"), EffectStream::Image},
                                                          {SimulationOutput::Depth, text("depth.Z"), EffectStream::Image},
                                                          {SimulationOutput::Normal, text("normal.XYZ"), EffectStream::Image},
                                                          {SimulationOutput::Velocity, text("velocity.XY"), EffectStream::Image},
                                                          {SimulationOutput::Alpha, text("Alpha / Mask"), EffectStream::Mask}};
    return outputs[static_cast<std::size_t>(output)];
}

bool SimulationGraph::isWired(const EffectStack& stack, int container, int port) {
    const EffectInstance* node = nodeOf(stack, outputNodeOf(stack, container));
    return node && node->inputAt(port) != EffectStack::Unconnected;
}

std::vector<SimulationGraph::Output> SimulationGraph::outputsOf(const EffectStack& stack, int container) {
    std::vector<Output> outputs;
    const EffectInstance* node = nodeOf(stack, outputNodeOf(stack, container));
    const auto wired = [node](int port) { return node->inputAt(port) != EffectStack::Unconnected; };
    if (!node || !(wired(EffectPorts::Main) || wired(EffectPorts::Second) || wired(EffectPorts::Mask) || wired(EffectPorts::Liquid) || wired(EffectPorts::Deformables))) {
        return outputs;
    }
    const std::vector<float> switches = node->valuesAt(0);
    for (int i = 0; i < SimulationOutputCount; ++i) {
        const auto output = static_cast<SimulationOutput>(i);
        const int value = i - static_cast<int>(SimulationOutput::Deep);
        const bool shown = output == SimulationOutput::Particles ? wired(EffectPorts::Main) || wired(EffectPorts::Mask) || wired(EffectPorts::Liquid) || wired(EffectPorts::Deformables)
                           : output == SimulationOutput::Volume  ? wired(EffectPorts::Second)
                                                                 : switches[static_cast<std::size_t>(value)] > 0.5F;
        if (shown) {
            outputs.push_back(outputInfo(output));
        }
    }
    return outputs;
}

std::uint64_t SimulationGraph::identityOf(const EffectStack& stack, int container, const EffectContext& context) {
    Identity identity(stack, context);
    identity.add(EffectStack::nodeOfEndpoint(container));
    return identity.value();
}

std::uint64_t SimulationGraph::identityOfPictures(const EffectStack& stack, const std::vector<int>& sources, const EffectContext& context) {
    Identity identity(stack, context, true);
    for (std::size_t i = 0; i + 1 < sources.size(); i += 2) {
        identity.addNumber(sources[i]);
        identity.add(sources[i + 1]);
    }
    return identity.value();
}

namespace {
const QLatin1String Frozen("frozen:");
}
std::optional<std::uint64_t> SimulationGraph::frozenBakeOf(const EffectInstance& container) {
    bool known = false;
    const std::uint64_t bake = container.text.startsWith(Frozen) ? container.text.mid(Frozen.size()).toULongLong(&known, 16) : 0;
    return known ? std::optional(bake) : std::nullopt;
}
QString SimulationGraph::frozenText(std::uint64_t bake) { return Frozen + QString::number(bake, 16); }
bool SimulationGraph::rebakes(const EffectInstance& container) {
    return !frozenBakeOf(container) && container.valuesAt(0)[SubnetValues::AutoRebake] > 0.5F;
}

std::vector<EffectInstance> SimulationGraph::contentsOfNew(int container) {
    std::vector<EffectInstance> nodes;
    for (const char* id : {"simulation.input", "simulation.particleEmitter", "simulation.output"}) {
        EffectInstance node = EffectStack::instanceOf(QLatin1String(id));
        node.container = container;
        nodes.push_back(std::move(node));
    }
    return nodes;
}
