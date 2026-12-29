#include "EffectStack.h"

#include "MatteRequest.h"
#include "SimulationGraph.h"
#include "TrackSource.h"

#include "backend/Effects/Composition/ContactSheet.h"
#include "backend/Effects/Motion/Retime.h"
#include "backend/Effects/Channels/ChannelRouting.h"
#include "backend/Effects/Channels/CryptoOutput.h"
#include "backend/ImageIO/CryptomatteNames.h"
#include "backend/Deep/DeepRecipe.h"
#include "backend/OpenFx/OfxRecipe.h"
#include "backend/Scene3D/Model/Hash64.h"
#include "backend/Effects/Roto/PaintProgram.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/Scene3D/Graph/SceneHost.h"
#include "backend/Scene3D/Graph/SceneManagers.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Graph/SceneLayers.h"
#include "backend/Scene3D/Math/Inertia.h"
#include "SubnetGraph.h"
#include "backend/Simulation/SimulationRecipe.h"
#include "backend/Text/TextFields.h"
#include "backend/Text/TextOutlines.h"
#include "backend/Tracking/Camera/CameraTrackBinding.h"
#include "backend/Tracking/Camera/CameraTrackerParameters.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <QCoreApplication>
#include <QJsonObject>
#include <QJsonValue>

namespace {

const QString GraphKey = QStringLiteral("graph");

const EffectInstance* nodeOf(const EffectStack& stack, int nodeId) {
    const int index = stack.indexOfNode(nodeId);
    return index < 0 ? nullptr : &stack.instances()[static_cast<std::size_t>(index)];
}

// True if the node's main input is a picture. Nodes without one are
// generators in 2D terms (a mask shape, a media node, Render 3D, whose Main
// port takes a Scene).
bool hasPictureInput(const EffectDefinition* definition) {
    const std::optional<EffectPort> main = definition->port(EffectPorts::Main);
    return main && !isDataStream(main->stream);
}

std::vector<EffectPort> mainOnly() {
    return {{EffectPorts::Main, QCoreApplication::translate("Effects", "Input"),
             EffectStream::Image, true}};
}

bool isValid(const EffectStack& stack, int endpoint, std::vector<int>& visiting);

// The wires a container has inside: whether what the output `endpoint` shows is made.
bool deliversOutput(const EffectStack& stack, int endpoint, std::vector<int>& visiting) {
    const EffectInstance* output = nodeOf(stack, SimulationGraph::outputNodeOf(stack, endpoint));
    const auto fed = [&](int source) { return source != EffectStack::Unconnected && isValid(stack, source, visiting); };
    const std::vector<EffectStack::Output> outputs = stack.outputsOf(EffectStack::nodeOfEndpoint(endpoint));
    if (std::none_of(outputs.begin(), outputs.end(), [endpoint](const EffectStack::Output& o) { return o.endpoint == endpoint; })) {
        return false; // open inside, or switched off
    }
    switch (static_cast<SimulationOutput>(EffectStack::outputOfEndpoint(endpoint))) {
    case SimulationOutput::Particles: return fed(output->input) || fed(output->mask) || fed(output->inputAt(EffectPorts::Liquid)) || fed(output->inputAt(EffectPorts::Deformables));
    case SimulationOutput::Volume: return fed(output->second);
    default: return fed(output->input) || fed(output->second) || fed(output->mask) || fed(output->inputAt(EffectPorts::Liquid)) || fed(output->inputAt(EffectPorts::Deformables));
    }
}

// True if `endpoint` yields a picture: Media In, or a node whose required
// ports are all fed by valid endpoints (optional ports may be open or
// broken; they are then ignored). `visiting` guards against cycles.
bool isValid(const EffectStack& stack, int endpoint, std::vector<int>& visiting) {
    if (endpoint == EffectStack::MediaIn) {
        return true;
    }
    const EffectInstance* node = nodeOf(stack, endpoint);
    if (!node || std::find(visiting.begin(), visiting.end(), endpoint) != visiting.end()) {
        return false;
    }
    visiting.push_back(endpoint);
    if (const std::optional<SimulationOp> op = SimulationGraph::opOf(stack, endpoint);
        op == SimulationOp::Subnet || op == SimulationOp::Input) {
        const bool valid = op == SimulationOp::Subnet ? deliversOutput(stack, endpoint, visiting) : [&] {
            const EffectInstance* container = nodeOf(stack, node->container);
            return container && container->input != EffectStack::Unconnected && isValid(stack, container->input, visiting);
        }();
        visiting.pop_back();
        return valid;
    }
    bool valid = true;
    const auto fed = [&](int port) {
        const int source = node->inputAt(port);
        return source != EffectStack::Unconnected && isValid(stack, source, visiting);
    };
    for (const EffectPort& port : stack.portsOf(endpoint)) {
        if (port.required && !fed(port.index) && (port.alternative < 0 || !fed(port.alternative))) {
            valid = false;
            break;
        }
    }
    visiting.pop_back();
    return valid;
}

bool isValid(const EffectStack& stack, int endpoint) {
    std::vector<int> visiting;
    return isValid(stack, endpoint, visiting);
}

// True if `source` on `port` is part of what a connected node renders: a
// strictly required port always is (the graph is valid), any other port
// (optional, or required with an alternative) only when it delivers.
bool deliversInto(const EffectStack& stack, const EffectPort& port, int source) {
    return source != EffectStack::Unconnected &&
           ((port.required && port.alternative < 0) || isValid(stack, source));
}

// The 3D op of the node at `endpoint` (none for Media In and 2D nodes).
std::optional<SceneOp> sceneOpOf(const EffectStack& stack, int endpoint) {
    const EffectInstance* node = nodeOf(stack, endpoint);
    const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
    return definition ? definition->sceneOp() : std::nullopt;
}

// A node used as a mask: valid, and not a bypassed generator (that one
// produces nothing, so the mask is ignored).
bool isActiveMask(const EffectStack& stack, int endpoint) {
    if (endpoint == EffectStack::Unconnected || !isValid(stack, endpoint)) {
        return false;
    }
    const EffectInstance* node = nodeOf(stack, endpoint);
    if (!node || node->enabled) {
        return true;
    }
    const EffectDefinition* definition = EffectCatalog::instance().find(node->effectId);
    return !definition || hasPictureInput(definition);
}

// `node`'s values with keyframes and links at the frame of `context`;
// `visiting` cuts loops of Math nodes linked to each other.
std::vector<float> linkedValues(const EffectStack& stack, const EffectInstance& node,
                                const EffectContext& context, std::vector<int>& visiting) {
    const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
    std::vector<float> values = node.valuesAt(context.sourceFrame);
    if (!definition) {
        return values;
    }
    values = definition->normalizedValues(values);
    if (node.links.isEmpty() ||
        std::find(visiting.begin(), visiting.end(), node.nodeId) != visiting.end()) {
        return values;
    }
    visiting.push_back(node.nodeId);
    const MathFrame frame = context.mathFrame();
    for (const ParameterLink& link : node.links.all()) {
        if (link.valueIndex >= static_cast<int>(values.size())) {
            continue;
        }
        float& value = values[static_cast<std::size_t>(link.valueIndex)];
        value = ParameterLinks::evaluate(link, value, frame);
        const EffectInstance* math = nodeOf(stack, link.node);
        const EffectDefinition* function =
            math && math->enabled ? EffectCatalog::instance().find(math->effectId) : nullptr;
        if (function && function->outputStream() == EffectStream::Curve) {
            if (const std::optional<MathCurve> curve = function->curve(
                    linkedValues(stack, *math, context, visiting), math->text, nullptr, frame)) {
                value = (*curve)(value);
            }
        }
    }
    visiting.pop_back();
    return definition->normalizedValues(values);
}

// The same as an effect builds from it: parameters in px at the scale of
// the picture.
std::vector<float> buildValues(const EffectStack& stack, const EffectInstance& node,
                               const EffectContext& context) {
    std::vector<int> visiting;
    std::vector<float> values = linkedValues(stack, node, context, visiting);
    const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
    if (definition && context.pixelScale != 1.0F) {
        std::size_t index = 0;
        for (const EffectParameter& parameter : definition->parameters()) {
            if (parameter.kind == EffectParameter::Kind::Number && parameter.unit == QLatin1String("px")) {
                values[index] *= context.pixelScale;
            }
            index += static_cast<std::size_t>(parameter.floatCount());
        }
    }
    return values;
}

// True if the node's values or expressions change with the frame.
bool changesOverTime(const EffectStack& stack, const EffectInstance& node, std::vector<int>& visiting) {
    const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
    if (!node.animation.isEmpty() || (node.grid && node.grid->isAnimated()) || (node.roto && node.roto->isAnimated()) ||
        (definition && definition->showsWords() ? TextFields::usesTime(node.text) : MathCurve::usesTime(node.text))) {
        return true;
    }
    if (std::find(visiting.begin(), visiting.end(), node.nodeId) != visiting.end()) {
        return false;
    }
    visiting.push_back(node.nodeId);
    const bool changes = std::any_of(
        node.links.all().begin(), node.links.all().end(), [&](const ParameterLink& link) {
            const EffectInstance* math = nodeOf(stack, link.node);
            return MathCurve::usesTime(link.expression) || (math && changesOverTime(stack, *math, visiting));
        });
    visiting.pop_back();
    return changes;
}

// A 3D node that wears footage or reads an animated file: the frame is in its
// pictures and vertices, not only in its values.
bool readsFootage(const EffectInstance& node, const EffectDefinition& definition) {
    const std::optional<SceneOp> op = definition.sceneOp();
    if (op != SceneOp::Mesh && op != SceneOp::Card && op != SceneOp::Light && op != SceneOp::Text) {
        return false;
    }
    const std::vector<EffectPort> ports = definition.inputPorts();
    return node.text.contains(QLatin1String(".usd"), Qt::CaseInsensitive) || node.text.contains(QLatin1Char('#')) ||
           node.text.contains(QLatin1Char('%')) || std::any_of(ports.begin(), ports.end(), [&node](const EffectPort& port) {
               return port.stream == EffectStream::Image && node.inputAt(port.index) != EffectStack::Unconnected;
           });
}

// Compiles the graph into a stack program (EffectChain.h), depth first
// from Media Out. A node that feeds several inputs is compiled once: its
// picture is stored in a slot and loaded for the others.
//
// A node hands on more than its picture: every other layer of the clip or of a
// media node upstream (EXR). A layer is compiled only where a Shuffle or
// ChannelCopy asks for it (`layer_`): it goes back along the main inputs to its
// file, through the nodes that move pixels, past all others. So a file of fifty
// layers costs what the graph reads of it.
class GraphCompiler final {
public:
    // `startsOnSource` false: the chain must fetch Media In itself.
    GraphCompiler(const EffectStack& stack, const EffectContext& context, bool startsOnSource = true)
        : stack_(stack), context_(context), currentIsSource_(startsOnSource) {
        for (const int index : stack.renderedNodes()) {
            const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
            const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
            routes_ = routes_ || (definition && definition->channelRole() != ChannelRole::None);
            for (const int source : {node.input, node.second, node.mask}) {
                if (source > 0) {
                    ++uses_[source];
                }
            }
            if (definition && definition->rotoContent() == RotoContent::Strokes) {
                ++uses_[node.input]; // strokes take pictures from it again
                ++uses_[node.second];
            }
            for (const EffectPort& port : stack.portsOf(node.nodeId)) {
                if (port.index >= EffectPorts::Plate && !isDataStream(port.stream) && node.inputAt(port.index) > 0) {
                    ++uses_[node.inputAt(port.index)];
                }
            }
        }
    }

    void compile(int endpoint) {
        const auto uses = uses_.find(endpoint);
        const EffectInstance* node = nodeOf(stack_, endpoint);
        if (uses == uses_.end() || (uses->second < 2 && !routes_) || !node || !node->enabled ||
            std::find(active_.begin(), active_.end(), endpoint) != active_.end()) {
            compileNode(endpoint);
            return;
        }
        const std::pair<int, QString> key(endpoint, layer_);
        if (const auto stored = slots_.find(key); stored != slots_.end()) {
            chain_.load(stored->second);
            currentIsSource_ = false;
            return;
        }
        compileNode(endpoint);
        if (!currentIsSource_) {
            const int slot = chain_.slotCount();
            chain_.store(slot);
            slots_.emplace(key, slot);
        }
    }

    // The motion of the tracker at `endpoint` at the frame of `context`.
    std::optional<MotionMatrix> motionOf(int endpoint, const EffectContext& context) const {
        const EffectInstance* node = nullptr;
        const EffectDefinition* tracker = trackerAt(endpoint, &node);
        return tracker ? tracker->motion(buildValues(stack_, *node, context)) : std::nullopt;
    }

private:
    // The same for one layer of what `endpoint` hands on.
    void compile(int endpoint, const QString& layer) {
        const QString outer = std::exchange(layer_, layer == ChannelRouting::Rgba ? QString() : layer);
        compile(endpoint);
        layer_ = outer;
    }

    // Media In, or the layer of its file.
    void clip() {
        if (layer_.isEmpty() && (!shifted_ || context_.clip.isEmpty())) {
            source();
        } else if (context_.clip.isEmpty()) {
            blank();
        } else {
            EffectMediaRequest request{layer_.isEmpty() ? context_.clip : MediaAddress::withLayer(context_.clip, layer_), context_.sourceFrame};
            request.ofClip = true;
            chain_.appendMedia(request, MediaFit::InPlace);
            currentIsSource_ = false;
        }
    }

    void blank() { append(EffectChain::blank().passes().front()); }

    // The pictures of a growing list that deliver one, in the order of its slots.
    std::vector<int> listed(const EffectInstance& node, const EffectDefinition& definition) const {
        std::vector<int> sources;
        const EffectDefinition::InputList& list = definition.inputList();
        for (int port = list.first; port < std::min(node.portCount(), list.first + list.most); ++port) {
            if (const int source = node.inputAt(port); source != EffectStack::Unconnected && isValid(stack_, source) && !isEmptyMedia(source)) {
                sources.push_back(source);
            }
        }
        return sources;
    }

    // Switch, Dissolve and Contact Sheet: Main is picture 1, the list the others.
    // Only what is seen is computed.
    void compileList(const EffectInstance& node, const EffectDefinition& definition) {
        const std::vector<float> values = valuesOf(node);
        const auto picture = [&](int number) {
            const int source = node.inputAt(number == 1 ? static_cast<int>(EffectPorts::Main) : definition.inputList().first + number - 2);
            source != EffectStack::Unconnected && isValid(stack_, source) ? compile(source) : blank();
        };
        if (definition.listRole() == ListRole::Sheet) {
            compileSheet(node, definition, values);
            return;
        }
        const float which = values.front();
        const bool blends = definition.listRole() == ListRole::Dissolve;
        const int number = static_cast<int>(blends ? std::floor(which) : std::lround(which));
        const float part = blends ? which - static_cast<float>(number) : 0.0F;
        picture(number);
        if (part > 0.0F) {
            push();
            picture(number + 1);
            push();
            append({EffectKernel::Fill, {0.0F, 0.0F, 0.0F, part}});
            append({EffectKernel::MaskMix, {}});
        }
    }

    void compileSheet(const EffectInstance& node, const EffectDefinition& definition, const std::vector<float>& values) {
        std::vector<int> sources = listed(node, definition);
        if (node.input != EffectStack::Unconnected && isValid(stack_, node.input) && !isEmptyMedia(node.input)) {
            sources.insert(sources.begin(), node.input);
        }
        const auto cells = contactSheet(static_cast<int>(sources.size()), static_cast<int>(std::lround(values[0])), values[1], context_.pictureAspect);
        blank();
        for (std::size_t index = 0; index < sources.size(); ++index) {
            push();
            compile(sources[index]);
            complete_ = chain_.appendTransform(cells[index], static_cast<int>(TransformEdge::Transparent), 0) && complete_;
            append({EffectKernel::Merge, {static_cast<float>(MergeMode::Over), 1.0F}});
        }
    }

    // The picture on the hold stack and the current one, `route` per channel.
    void shuffle(const std::array<int, 4>& route) {
        std::vector<float> parameters(route.begin(), route.end());
        append({EffectKernel::Shuffle, std::move(parameters)});
    }

    void compileShuffle(const EffectInstance& node) {
        const ChannelRouting::Shuffle routing = ChannelRouting::Shuffle::parse(node.text);
        const int output = routing.outputOf(layer_);
        if (output < 0) {
            compile(node.input); // not made here
            return;
        }
        std::array<int, 4> route{};
        std::copy_n(routing.route.begin() + output * 4, 4, route.begin());
        const auto reads = [&route](int first) {
            return std::any_of(route.begin(), route.end(), [first](int from) { return from >= first && from < first + 4; });
        };
        const auto input = [&](int index) {
            const bool own = index == 1 && node.second != EffectStack::Unconnected && isValid(stack_, node.second);
            compile(own ? node.second : node.input, routing.in[static_cast<std::size_t>(index)]);
        };
        if (!reads(0) && !reads(4)) {
            const auto constant = [&route](std::size_t channel) { return route[channel] == ChannelRouting::Shuffle::One ? 1.0F : 0.0F; };
            append({EffectKernel::Fill, {constant(0), constant(1), constant(2), constant(3)}});
            return;
        }
        if (route == std::array<int, 4>{0, 1, 2, 3} || route == std::array<int, 4>{4, 5, 6, 7}) {
            input(route[0] / 4); // the layer as it is
            return;
        }
        if (reads(4)) {
            input(1);
        } else {
            input(0);
        }
        push();
        if (reads(4) && reads(0)) {
            input(0);
        }
        shuffle(route);
    }

    void compileCopy(const EffectInstance& node) {
        compile(node.input);
        if (!layer_.isEmpty()) {
            return; // only the picture changes
        }
        const ChannelRouting::Copy copy = ChannelRouting::Copy::parse(node.text);
        const bool own = node.second != EffectStack::Unconnected && isValid(stack_, node.second);
        std::array<bool, 4> done{};
        for (std::size_t first = 0; first < copy.picks.size(); ++first) {
            const QString& layer = copy.picks[first].layer;
            if (layer.isEmpty() || done[first]) {
                continue;
            }
            // All channels out of this layer in one pass; the others stay.
            std::array<int, 4> route{4, 5, 6, 7};
            for (std::size_t channel = first; channel < copy.picks.size(); ++channel) {
                if (copy.picks[channel].layer == layer) {
                    route[channel] = copy.picks[channel].channel;
                    done[channel] = true;
                }
            }
            push(); // the picture so far
            compile(own ? node.second : node.input, layer);
            shuffle(route);
        }
    }

    // The plugin gets its pictures as chains of their own, all in the raster of the
    // clip; what it makes of them is one more picture of the host.
    bool compilePlugin(const EffectInstance& node, const EffectDefinition& definition) {
        EffectContext context = context_;
        context.text = node.text;
        const std::shared_ptr<OfxRecipe> recipe = definition.plugin(valuesOf(node), context);
        if (!recipe) {
            return false;
        }
        for (std::size_t clip = 0; clip < recipe->plugin->clips.size(); ++clip) {
            const std::optional<EffectPort> port = definition.port(definition.pluginPort(clip));
            const int source = port ? node.inputAt(port->index) : EffectStack::Unconnected;
            recipe->clips.push_back(port && deliversInto(stack_, *port, source) ? branchPicture(source, false, &recipe->pictures, {}, true) : -1);
        }
        if (recipe->plugin->temporal && !placesOnly_) {
            recipe->others = definition.pluginFrames(*recipe);
            for (OfxFrameInput& other : recipe->others) {
                const int source = node.inputAt(definition.pluginPort(static_cast<std::size_t>(other.clip)));
                other.row = branchPicture(source, false, &recipe->pictures, {}, true, other.offset);
            }
        }
        Hasher64 whose;
        whose.add(node.nodeId);
        whose.addArray(std::vector<char16_t>(reinterpret_cast<const char16_t*>(context_.clip.constData()), reinterpret_cast<const char16_t*>(context_.clip.constData()) + context_.clip.size()));
        recipe->node = whose.value();
        recipe->finalize();
        const bool masked = isActiveMask(stack_, node.mask) && definition.hasPort(EffectPorts::Mask);
        if (masked) {
            compile(node.input);
            push();
        }
        complete_ = chain_.appendPlugin(recipe) && complete_;
        currentIsSource_ = false;
        if (masked) {
            push();
            compile(node.mask, ChannelRouting::Rgba);
            append({EffectKernel::MaskMix, {}});
        }
        return true;
    }

    // The matte is a layer the footage makes of its ids (Cryptomatte.h): it comes
    // through the nodes before this one like the picture does.
    void compileCrypto(const EffectInstance& node) {
        const Cryptomatte::Selection selection = Cryptomatte::Selection::parse(node.text);
        const CryptoOutput output = cryptoOutputOf(valuesOf(node));
        if (!layer_.isEmpty() || selection.set.isEmpty()) {
            compile(node.input);
            return;
        }
        const Cryptomatte::Request request{selection.set, output == CryptoOutput::Colours ? Cryptomatte::Request::Kind::Colours : Cryptomatte::Request::Kind::Matte, selection.ids()};
        if (output != CryptoOutput::Picture) {
            compile(node.input, request.toLayer());
            return;
        }
        compile(node.input);
        push();
        compile(node.input, request.toLayer());
        shuffle({4, 5, 6, 0}); // the picture with the matte as its alpha
    }

    // --- deep pictures ----------------------------------------------------------

    // What a camera sees of the samples at `endpoint`: the picture, their distance, or the
    // numbers the nearest one carries.
    void compileDeep(int endpoint) {
        const SceneLayerInfo* named = layer_.isEmpty() ? nullptr : sceneLayerNamed(layer_.toStdString());
        const SceneLayer layer = named ? named->layer : SceneLayer::Picture;
        const bool known = layer_.isEmpty() || (named && layer != SceneLayer::NormalView);
        const std::shared_ptr<const DeepRecipe> recipe = known ? deepAt(endpoint) : nullptr;
        if (!recipe) {
            blank(); // it has no other layer
            return;
        }
        complete_ = chain_.appendDeep(recipe, layer, MediaFit::Fit) && complete_;
        currentIsSource_ = false;
    }

    std::int32_t addDeep(int endpoint, DeepRecipe* recipe, std::unordered_map<int, std::int32_t>* rows) {
        if (endpoint == EffectStack::Unconnected || !isValid(stack_, endpoint) ||
            std::find(active_.begin(), active_.end(), endpoint) != active_.end()) {
            return -1;
        }
        if (const auto known = rows->find(endpoint); known != rows->end()) {
            return known->second;
        }
        const EffectInstance* node = nodeOf(stack_, endpoint);
        const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
        std::int32_t row = -1;
        if (definition && readsSamples(*definition)) {
            active_.push_back(endpoint);
            DeepRecipeNode step;
            EffectContext context = context_;
            context.text = node->text;
            const bool acts = node->enabled && definition->deepNode(buildValues(stack_, *node, context_), context, &step);
            row = acts ? addDeepNode(*node, std::move(step), recipe, rows) : addDeep(node->input, recipe, rows);
            active_.pop_back();
        } else if (definition && node->enabled && isSceneRender(definition)) {
            bool gap = false;
            const std::shared_ptr<const SceneRecipe> scene = renderScene(*node, &gap);
            row = scene && !gap ? addDeepScene(*scene, Render3DOptions::fromValues(valuesOf(*node)), recipe) : -1;
        } else if (const std::shared_ptr<const SceneRecipe> scene = isWholePicture(endpoint) ? simulationScene(*node) : nullptr) {
            row = addDeepScene(*scene, Render3DOptions(), recipe);
        } else { // a picture: one sample per pixel at its depth
            DeepRecipeNode step;
            step.op = DeepOp::Picture;
            step.sources = {deepPicture(endpoint, {}, &recipe->pictures), deepPicture(endpoint, QStringLiteral("depth"), &recipe->pictures)};
            row = append(std::move(step), recipe);
        }
        rows->emplace(endpoint, row);
        return row;
    }

    std::int32_t addDeepNode(const EffectInstance& node, DeepRecipeNode step, DeepRecipe* recipe, std::unordered_map<int, std::int32_t>* rows) {
        const bool second = node.second != EffectStack::Unconnected && isValid(stack_, node.second);
        std::vector<ScenePictureSource>* pictures = &recipe->pictures;
        switch (step.op) {
        case DeepOp::File: {
            const QString file = node.text.trimmed();
            EffectChain chain;
            if (file.isEmpty() && !context_.clip.isEmpty()) {
                EffectMediaRequest request{MediaAddress::withLayer(context_.clip, MediaAddress::DeepLayer), context_.sourceFrame};
                request.ofClip = true;
                chain.appendMedia(request, MediaFit::InPlace);
            } else if (!file.isEmpty()) {
                chain.appendMedia({MediaAddress::withLayer(file, MediaAddress::DeepLayer), context_.sourceFrame}, MediaFit::InPlace);
            } else {
                return -1;
            }
            step.sources[0] = addPicture(std::move(chain), true, pictures);
            break;
        }
        case DeepOp::Picture:
            step.sources[0] = deepPicture(node.input, {}, pictures);
            if (step.constantDistance > 0.0F) {
                const float z = std::exchange(step.constantDistance, 0.0F);
                EffectChain chain;
                chain.append({EffectKernel::Fill, {z, z, z, 1.0F}});
                step.sources[1] = addPicture(std::move(chain), true, pictures);
            } else {
                step.sources[1] = deepPicture(second ? node.second : node.input, QStringLiteral("depth"), pictures);
            }
            break;
        case DeepOp::Recolor:
            step.inputs[0] = addDeep(node.input, recipe, rows);
            step.sources[0] = second ? deepPicture(node.second, {}, pictures) : -1;
            break;
        case DeepOp::Merge:
        case DeepOp::Holdout:
            step.inputs = {addDeep(node.input, recipe, rows), second ? addDeep(node.second, recipe, rows) : -1};
            if (step.inputs[1] < 0 || (step.inputs[0] < 0 && step.op == DeepOp::Merge)) {
                return std::max(step.inputs[0], step.inputs[1]); // one alone
            }
            break;
        default:
            step.inputs[0] = addDeep(node.input, recipe, rows);
            break;
        }
        const bool fed = step.op == DeepOp::File || step.op == DeepOp::Picture || step.inputs[0] >= 0;
        return fed ? append(std::move(step), recipe) : -1;
    }

    // Every surface a Render 3D sees. Through a lens each pixel takes the samples of
    // the pixel it looks at.
    std::int32_t addDeepScene(const SceneRecipe& scene, const Render3DOptions& options, DeepRecipe* recipe) {
        if (scene.isEmpty()) {
            return -1;
        }
        const RenderLens lens = renderLens(scene);
        auto rendered = std::make_shared<SceneRecipe>(scene);
        rendered->render = options;
        rendered->overscan = lens.active ? lens.overscan : rendered->overscan;
        rendered->finalize();
        EffectChain chain;
        chain.appendScene(std::move(rendered), SceneLayer::Picture, nullptr, MediaFit::InPlace);
        DeepRecipeNode step;
        step.op = DeepOp::Scene;
        step.sources[0] = addPicture(std::move(chain), true, &recipe->pictures);
        const std::int32_t row = append(std::move(step), recipe);
        EffectChain map;
        if (!lens.active || !appendLens(lens, 0, &map, true)) {
            return row;
        }
        DeepRecipeNode bend;
        bend.op = DeepOp::Place;
        bend.inputs[0] = row;
        bend.values[DeepPlaceValues::Scale] = bend.values[DeepPlaceValues::Size] = 1.0F;
        bend.sources[0] = addPicture(std::move(map), true, &recipe->pictures);
        return append(std::move(bend), recipe);
    }

    static std::int32_t append(DeepRecipeNode step, DeepRecipe* recipe) {
        recipe->nodes.push_back(std::move(step));
        return static_cast<std::int32_t>(recipe->nodes.size() - 1);
    }
    // The picture at `endpoint`, or a layer of it as numbers.
    std::int32_t deepPicture(int endpoint, const QString& layer, std::vector<ScenePictureSource>* pictures) {
        return branchPicture(endpoint, !layer.isEmpty(), pictures, layer);
    }

    // The motion to the next frame, where one of its layers is asked for.
    void compileFlow(const EffectInstance& node) {
        const std::optional<OpticalFlow::Layer> layer = OpticalFlow::layerNamed(layer_);
        if (!layer) {
            compile(node.input);
            return;
        }
        const std::vector<float> values = valuesOf(node);
        const QString outer = std::exchange(layer_, QString());
        compile(node.input);
        push(); // for its size, below
        push();
        compileAt(node.input, 1);
        layer_ = outer;
        flow(values.data());
        append({EffectKernel::FlowLayer, {static_cast<float>(*layer), values[MotionValues::Occlusion]}});
    }
    void flow(const float* values) {
        complete_ = OpticalFlow::append(&chain_, context_.pictureSize, MotionValues::flowSettings(values)) && complete_;
        currentIsSource_ = false;
    }

    // Keeps the current picture for later; hold() puts it on the hold stack.
    int keep() {
        const int slot = chain_.slotCount();
        chain_.store(slot);
        return slot;
    }
    void hold(int slot) {
        chain_.load(slot);
        currentIsSource_ = false;
        push();
    }

    // The input at one other frame.
    void compileFrame(const EffectInstance& node) {
        const std::vector<float> values = valuesOf(node);
        const std::int64_t offset = node.effectId == MotionValues::FrameHold ? Retime::heldFrame(values.data(), context_.sourceFrame) - context_.sourceFrame
                                                                             : std::llround(values.front());
        compileAt(node.input, static_cast<int>(offset));
    }

    // The input at another time; between two of its frames a new picture.
    void compileRetime(const EffectInstance& node) {
        using namespace MotionValues;
        const std::vector<float> values = valuesOf(node);
        const Retime::Moment moment =
            Retime::momentAt(Retime::positionAt(node, context_.sourceFrame), static_cast<double>(values[Rate]), context_.rate.framesPerSecond());
        const auto at = [&](std::int64_t frame) { compileAt(node.input, static_cast<int>(frame - context_.sourceFrame)); };
        if (moment.isFrame() || !layer_.isEmpty()) {
            at(moment.nearest()); // numbers of a layer are not mixed
            return;
        }
        at(moment.first);
        push();
        push();
        at(moment.second);
        const int second = keep();
        flow(values.data() + FlowStart);
        const int state = keep();
        hold(second);
        chain_.load(state);
        append({EffectKernel::FlowBlend, {moment.part, values[FlowStart + Occlusion], values[Suppression], values[Fallback]}});
    }

    // The strokes of a RotoPaint node onto its input: a pass for every picture
    // they are taken from.
    void compilePaint(const EffectInstance& node) {
        compile(node.input);
        const bool masked = isActiveMask(stack_, node.mask);
        if (masked) {
            push();
        }
        const double aspect = static_cast<double>(pictureAspect());
        const std::optional<MotionMatrix> here = motionOf(node.motion, context_);
        const RotoMotion motion = RotoMotion::at(here, aspect);
        for (const PaintProgram::Pass& pass :
             PaintProgram::passesOf(node.roto ? node.roto->strokesAt(context_.sourceFrame, motion) : std::vector<RotoStroke>())) {
            push(); // the painting so far
            if (pass.source == RotoStroke::Source::Input) {
                compileAt(node.input, pass.frameOffset);
            } else if (pass.source == RotoStroke::Source::Background) {
                if (isValid(stack_, node.second)) {
                    compileAt(node.second, pass.frameOffset);
                } else {
                    blank();
                }
            }
            if (pass.follow && here) {
                // The other frame, its surface where it is at this one.
                const std::optional<MotionMatrix> there = motionOf(node.motion, at(shiftedFrame(pass.frameOffset)));
                const std::optional<MotionMatrix> back = there ? there->inverse() : std::nullopt;
                if (back) {
                    chain_.appendTransform(*here * *back, static_cast<int>(TransformEdge::Clamp), 1);
                }
            }
            append({EffectKernel::Paint, PaintProgram::build(pass.strokes, aspect)});
        }
        if (masked) {
            push();
            compile(node.mask);
            append({EffectKernel::MaskMix, {}});
        }
    }

    // `offset` source frames on, but never before the first.
    std::int64_t shiftedFrame(int offset) const { return std::max<std::int64_t>(0, context_.sourceFrame + offset); }

    // What `endpoint` puts out `offset` source frames later.
    void compileAt(int endpoint, int offset) {
        if (offset == 0) {
            compile(endpoint);
            return;
        }
        GraphCompiler other(stack_, at(shiftedFrame(offset)), false);
        other.shifted_ = true;
        other.active_ = active_;
        other.layer_ = layer_;
        other.compile(endpoint);
        complete_ = complete_ && other.complete();
        chain_.appendChain(other.take());
        currentIsSource_ = false;
    }

    // True if the node moves pixels: the layers of its input go through it.
    static bool carriesLayers(const EffectDefinition& definition) {
        return definition.category() == EffectCategory::Transform && definition.outputStream() == EffectStream::Image;
    }

    // The baked pictures of a container, or what they were baked from: outside the frames
    // it has, and for a layer that was not stored.
    void compileBaked(const EffectInstance& node) {
        const std::int64_t frame = context_.sourceFrame;
        const QStringList layers = node.text.split(QLatin1Char('\n'));
        if (frame < static_cast<std::int64_t>(node.values[0]) || frame > static_cast<std::int64_t>(node.values[1]) ||
            (!layer_.isEmpty() && layer_ != ChannelRouting::Rgba && !layers.contains(layer_))) {
            compile(node.input);
            return;
        }
        const bool layer = !layer_.isEmpty() && layer_ != ChannelRouting::Rgba;
        EffectMediaRequest request{layer ? MediaAddress::withLayer(node.media, layer_) : node.media, frame};
        request.data = true; // in the working space already
        complete_ = chain_.appendMedia(request, MediaFit::Stretch) && complete_;
        currentIsSource_ = false;
    }

    void compileNode(int endpoint) {
        const EffectInstance* node = nodeOf(stack_, endpoint);
        if (node && node->effectId == SubnetGraph::BakedId) {
            active_.push_back(endpoint);
            compileBaked(*node);
            active_.pop_back();
            return;
        }
        if (endpoint == EffectStack::MediaIn || !node ||
            std::find(active_.begin(), active_.end(), endpoint) != active_.end()) {
            clip();
            return;
        }
        const EffectDefinition* definition = EffectCatalog::instance().find(node->effectId);
        if (!definition) {
            compile(node->input); // unknown effect: skipped
            return;
        }
        if (definition->simulationOp() == SimulationOp::Subnet) {
            compileSimulation(*node, static_cast<SimulationOutput>(EffectStack::outputOfEndpoint(endpoint)));
            return;
        }
        if (isDataStream(definition->outputStream())) {
            // A curve or a motion is no picture (wired to Media Out or an
            // image port by mistake): nothing, not the clip.
            append(EffectChain::blank().passes().front());
            return;
        }
        if (readsSamples(*definition)) {
            compileDeep(endpoint);
            return;
        }
        active_.push_back(endpoint);
        if (definition->listRole() != ListRole::None && node->enabled) {
            compileList(*node, *definition);
            active_.pop_back();
            return;
        }
        if (layer_.isEmpty() && node->enabled && compilePlugin(*node, *definition)) {
            active_.pop_back();
            return;
        }
        const bool hasMain = hasPictureInput(definition);
        const ChannelRole role = node->enabled ? definition->channelRole() : ChannelRole::None;
        if (role == ChannelRole::Shuffle || role == ChannelRole::Copy) {
            role == ChannelRole::Shuffle ? compileShuffle(*node) : compileCopy(*node);
            active_.pop_back();
            return;
        }
        if (role == ChannelRole::Flow || role == ChannelRole::Retime) {
            role == ChannelRole::Flow ? compileFlow(*node) : compileRetime(*node);
            active_.pop_back();
            return;
        }
        if (role == ChannelRole::Crypto) {
            compileCrypto(*node);
            active_.pop_back();
            return;
        }
        if (role == ChannelRole::Frame) {
            compileFrame(*node);
            active_.pop_back();
            return;
        }
        if (layer_.isEmpty() && node->enabled && definition->rotoContent() == RotoContent::Strokes) {
            compilePaint(*node);
            active_.pop_back();
            return;
        }
        if (isSceneRender(definition)) {
            const SceneLayerInfo* layer = sceneLayerNamed(layer_.toStdString());
            if (layer_.isEmpty() || layer || !node->enabled) {
                compileSceneRender(*node, layer ? layer->layer : SceneLayer::Picture);
            } else {
                blank(); // it has no such layer
            }
            active_.pop_back();
            return;
        }
        if (!layer_.isEmpty() && node->enabled && !definition->usesMedia() && !carriesLayers(*definition)) {
            if (hasMain) {
                compile(node->input); // it only changes the picture
            } else {
                blank();
            }
            active_.pop_back();
            return;
        }
        if (!node->enabled) {
            // Bypassed: the main input passes; a generator yields Media In.
            if (hasMain) {
                compile(node->input);
            } else {
                clip();
            }
            active_.pop_back();
            return;
        }
        if (hasMain) {
            compile(node->input);
        }
        const std::vector<float> values = valuesOf(*node);
        const bool hasMask = definition->hasPort(EffectPorts::Mask) && isActiveMask(stack_, node->mask);
        const bool premasked = hasMask && definition->premasks(values);
        const bool masked = hasMask && !premasked;
        if (masked) {
            push(); // the node's input, kept for MaskMix
        }
        // Second port: a picture (merge foreground) or a curve (mask falloff).
        const std::optional<EffectPort> second = definition->port(EffectPorts::Second);
        const bool curve = second && second->stream == EffectStream::Curve;
        const bool merge = second && !second->guide && !isDataStream(second->stream);
        // A merge that cannot be built leaves its background.
        const std::optional<EffectPort> plate = definition->port(EffectPorts::Plate);
        const bool hasPlate = plate && plate->stream == EffectStream::Image;
        std::vector<int> more = merge ? listed(*node, *definition) : std::vector<int>();
        const bool ownSecond = merge && deliversInto(stack_, *second, node->second) && !isEmptyMedia(node->second);
        const int foreground = ownSecond || more.empty() ? node->second : more.front();
        if (!ownSecond && !more.empty()) {
            more.erase(more.begin()); // it stands in for the first one
        }
        const bool secondFed = ownSecond || foreground != node->second;
        const bool plateFed = hasPlate && deliversInto(stack_, *plate, node->inputAt(EffectPorts::Plate));
        const EffectChain background = merge ? chain_ : EffectChain();
        const Slots backgroundSlots = merge ? slots_ : Slots();
        const bool backgroundIsSource = currentIsSource_;
        if (merge) {
            push(); // background below the foreground
            if (readsLayer(role)) {
                compile(secondFed ? foreground : node->input, ChannelRouting::Copy::Pick::parse(node->text).layer);
            } else if (secondFed) {
                // A node that moves the layers of its picture is told how by a picture.
                compile(foreground, carriesLayers(*definition) ? ChannelRouting::Rgba : layer_);
            } else if (!second->derived) {
                append(EffectChain::blank().passes().front()); // open B: nothing
            }
        }
        if (hasPlate) {
            push(); // the second picture, below the plate
            if (plateFed) {
                compile(node->inputAt(EffectPorts::Plate));
            }
        }
        // Build into a copy so an effect is either complete or absent.
        EffectChain attempt = chain_;
        // Keyframes at the exact source frame; media nodes see their media.
        EffectContext nodeContext = context_;
        nodeContext.media = layer_.isEmpty() || node->media.isEmpty() ? node->media : MediaAddress::withLayer(node->media, layer_);
        nodeContext.text = node->text;
        nodeContext.font = node->font;
        nodeContext.roto = node->roto;
        nodeContext.grid = node->grid;
        if (definition->usesFootage()) {
            const TrackSource footage = trackSource(stack_, endpoint, context_.sourceFrame);
            nodeContext.footage = {footage.kind != TrackSource::Kind::None, footage.media, footage.frameOffset,
                                   footage.kind == TrackSource::Kind::Clip ? static_cast<int>(MediaFit::InPlace) : footage.fit};
        }
        if (second && second->guide) {
            nodeContext.guides = guidesOf(*node, *definition);
        }
        nodeContext.plateWired = hasPlate ? plateFed : secondFed;
        if (premasked) {
            GraphCompiler mask(stack_, context_, false);
            mask.compile(node->mask);
            complete_ = complete_ && mask.complete();
            nodeContext.mask = std::make_shared<const EffectChain>(mask.take());
        }
        if (curve) {
            nodeContext.falloff = falloffOf(node->second);
        }
        if (definition->hasPort(EffectPorts::Motion)) {
            nodeContext.motion = motionOf(node->motion, context_);
            nodeContext.corners = cornersOf(node->motion, context_);
        }
        if (const std::optional<EffectPort> lights = definition->port(EffectPorts::CameraDock); lights && lights->stream == EffectStream::Scene) {
            nodeContext.lights = lightsOf(node->inputAt(EffectPorts::CameraDock));
        }
        if (definition->usesNeighbours(values)) {
            for (const int step : {-1, 1}) {
                EffectContext there = context_;
                there.frame += step;
                there.sourceFrame += step;
                nodeContext.neighbours[step < 0 ? 0 : 1] = {buildValues(stack_, *node, there), motionOf(node->motion, there),
                                                            cornersOf(node->motion, there)};
            }
        }
        if (definition->build(values, nodeContext, &attempt)) {
            if (attempt != chain_) {
                currentIsSource_ = false;
            }
            chain_ = std::move(attempt);
            // The further foregrounds one after the other, each like the first.
            for (const int source : more) {
                push();
                compile(source);
                complete_ = definition->build(values, nodeContext, &chain_) && complete_;
                currentIsSource_ = false;
            }
        } else {
            complete_ = false;
            if (merge) {
                chain_ = background;
                slots_ = backgroundSlots;
                currentIsSource_ = backgroundIsSource;
            }
        }
        applyMattes(*node, *definition);
        if (masked) {
            push(); // the effect's result
            compile(node->mask, ChannelRouting::Rgba);
            append({EffectKernel::MaskMix, {}});
        }
        active_.pop_back();
    }

    // A media node nothing was chosen for yet.
    bool isEmptyMedia(int endpoint) const {
        const EffectInstance* node = nodeOf(stack_, endpoint);
        const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
        return definition && definition->usesMedia() && node->media.isEmpty();
    }

    // The masks of `node` for the network of the host (MatteRequest.h).
    std::shared_ptr<const MatteGuides> guidesOf(const EffectInstance& node, const EffectDefinition& definition) {
        EffectContext context = context_;
        if (!context.pictureSize.isEmpty()) {
            const QSize size = context.pictureSize.scaled(MatteGuideSize, MatteGuideSize, Qt::KeepAspectRatio);
            context.pixelScale *= static_cast<float>(size.width()) / static_cast<float>(context.pictureSize.width());
            context.pictureSize = size;
        }
        const auto chainOf = [&](int port) -> std::shared_ptr<const EffectChain> {
            const int source = node.inputAt(port);
            if (!definition.hasPort(port) || !isActiveMask(stack_, source)) {
                return nullptr;
            }
            GraphCompiler mask(stack_, context, false);
            mask.compile(source);
            complete_ = complete_ && mask.complete();
            return std::make_shared<const EffectChain>(mask.take());
        };
        auto guides = std::make_shared<MatteGuides>();
        guides->trimap = chainOf(EffectPorts::Second);
        guides->core = chainOf(EffectPorts::Core);
        guides->garbage = chainOf(EffectPorts::Garbage);
        return guides;
    }

    // The matte inputs of a keyer onto its result.
    void applyMattes(const EffectInstance& node, const EffectDefinition& definition) {
        const std::pair<int, MatteInput> inputs[] = {{EffectPorts::Core, MatteInput::Core},
                                                     {EffectPorts::Holdout, MatteInput::Holdout},
                                                     {EffectPorts::Garbage, MatteInput::Garbage}};
        const float mask = definition.outputStream() == EffectStream::Mask ? 1.0F : 0.0F;
        for (const auto& [index, input] : inputs) {
            const std::optional<EffectPort> port = definition.port(index);
            if (port && port->stream == EffectStream::Mask && isActiveMask(stack_, node.inputAt(index))) {
                push(); // the key so far
                compile(node.inputAt(index));
                append({EffectKernel::MatteCombine, {static_cast<float>(input), mask}});
            }
        }
    }

public:
    EffectChain take() {
        chain_.dropUnusedStores();
        chain_.joinSceneLayers();
        return std::move(chain_);
    }
    bool complete() const noexcept { return complete_; }

    // The recipe a Render 3D node renders (EffectStack::sceneAtOutput): its
    // scene plus the node's render options; null without a valid scene.
    //
    // The 3D view shows the scene in space, also where the render shows nothing:
    // a tracked camera holds its nearest solved pose, a Camera Manager without a
    // slot here leaves the scene's own camera. Only the 2D picture
    // (compileSceneRender) keeps such frames empty.
    std::shared_ptr<const SceneRecipe> renderRecipe(const EffectInstance& node) {
        viewing_ = true;
        bool gap = false;
        const std::shared_ptr<const SceneRecipe> scene = renderScene(node, &gap);
        viewing_ = false;
        if (!scene) {
            return nullptr;
        }
        auto recipe = std::make_shared<SceneRecipe>(*scene);
        recipe->render = Render3DOptions::fromValues(valuesOf(node));
        recipe->finalize();
        return recipe;
    }

    // The 3D subgraph at `endpoint` as the 3D view shows it (Node Viewer):
    // tracked cameras hold their nearest solved pose in a gap. Null if
    // `endpoint` puts out no scene.
    std::shared_ptr<const SceneRecipe> viewedScene(int endpoint) {
        viewing_ = true;
        std::shared_ptr<const SceneRecipe> recipe = sceneOf(endpoint);
        viewing_ = false;
        return recipe;
    }

    // The samples at `endpoint`; null if there are none.
    std::shared_ptr<const DeepRecipe> deepAt(int endpoint) {
        auto recipe = std::make_shared<DeepRecipe>();
        std::unordered_map<int, std::int32_t> rows;
        const std::int32_t last = addDeep(endpoint, recipe.get(), &rows);
        if (last < 0) {
            return nullptr;
        }
        recipe->nodes.resize(static_cast<std::size_t>(last) + 1); // the result is the last one
        recipe->finalize();
        return recipe;
    }

public:
    // Nodes that take samples: the deep ones and Deep To Image.
    static bool readsSamples(const EffectDefinition& definition) {
        const std::optional<EffectPort> main = definition.port(EffectPorts::Main);
        return definition.outputStream() == EffectStream::Deep || (main && main->stream == EffectStream::Deep);
    }

    // Render 3D (Scene on Main, a picture out): the bridge from the 3D
    // subgraph into the 2D chain. The optional Background (Second) is the
    // picture the render is composited over (Over, premultiplied, on the
    // GPU), like a scanline renderer's bg input: Media In or any 2D branch
    // goes in directly, no extra Merge. Bypassed or without a valid scene it
    // passes the background on (none: Media In when bypassed, else nothing).
    static bool isSceneRender(const EffectDefinition* definition) {
        const std::optional<EffectPort> main = definition->port(EffectPorts::Main);
        return main && main->stream == EffectStream::Scene &&
               definition->outputStream() == EffectStream::Image;
    }

private:
    // The picture of a Render 3D over its background, or one layer of it alone.
    void compileSceneRender(const EffectInstance& node, SceneLayer layer) {
        const bool picture = layer == SceneLayer::Picture;
        const bool background = picture && node.second != EffectStack::Unconnected && isValid(stack_, node.second);
        bool gap = false;
        const std::shared_ptr<const SceneRecipe> scene = node.enabled ? renderScene(node, &gap) : nullptr;
        if (gap) {
            // A docked Camera Manager defines no camera at this frame: no
            // picture (transparent), not even the background, and no
            // fallback to another or the default camera.
            blank();
            return;
        }
        if (!scene) {
            if (background) {
                compile(node.second);
            } else if (!node.enabled) {
                clip();
            } else {
                blank();
            }
            return;
        }
        std::shared_ptr<const SceneRecipe> next;
        if (layer == SceneLayer::Velocity ||
            (layer == SceneLayer::Picture && Render3DOptions::fromValues(valuesOf(node)).motionBlur != Render3DOptions::MotionBlur::Off)) {
            next = placesAt(node, context_.sourceFrame + 1);
        }
        if (background) {
            compile(node.second);
            push(); // the background, below the render
        }
        appendRender(*scene, Render3DOptions::fromValues(valuesOf(node)), layer, std::move(next));
        if (background) {
            append({EffectKernel::Merge, {static_cast<float>(MergeMode::Over), 1.0F}});
        }
    }

    // Lens distortion of the active camera: render overscanned, distort the render
    // back into the picture (the plate keeps its own, real distortion). The layers
    // bend like the picture.
    void appendRender(const SceneRecipe& scene, const Render3DOptions& options, SceneLayer layer, std::shared_ptr<const SceneRecipe> next) {
        const RenderLens lens = renderLens(scene);
        auto recipe = std::make_shared<SceneRecipe>(scene);
        recipe->render = options;
        recipe->overscan = lens.active ? lens.overscan : recipe->overscan;
        recipe->finalize();
        complete_ = chain_.appendScene(std::move(recipe), layer, std::move(next), MediaFit::Fit) &&
                    appendLens(lens, layer == SceneLayer::Picture ? 1 : 0, &chain_) && complete_;
        currentIsSource_ = false;
    }

    // --- simulations ------------------------------------------------------------

    // The outputs that stand for the whole picture, with all its samples.
    bool isWholePicture(int endpoint) const {
        const auto output = static_cast<SimulationOutput>(EffectStack::outputOfEndpoint(endpoint));
        return SimulationGraph::opOf(stack_, endpoint) == SimulationOp::Subnet &&
               (output == SimulationOutput::Deep || output == SimulationOutput::Picture);
    }

    // A picture of what a container simulates, or a layer of it.
    void compileSimulation(const EffectInstance& container, SimulationOutput output) {
        const SceneLayerInfo* asked = sceneLayerNamed(layer_.toStdString());
        SceneLayer layer = asked ? asked->layer : SceneLayer::Picture;
        switch (output) {
        case SimulationOutput::Particles:
        case SimulationOutput::Volume: blank(); return; // a scene is no picture
        case SimulationOutput::Depth: layer = SceneLayer::Depth; break;
        case SimulationOutput::Normal: layer = SceneLayer::Normal; break;
        case SimulationOutput::Velocity: layer = SceneLayer::Velocity; break;
        default: break;
        }
        const std::shared_ptr<const SceneRecipe> scene =
            container.enabled && (layer_.isEmpty() || asked) ? simulationScene(container) : nullptr;
        if (!scene) {
            blank();
            return;
        }
        std::shared_ptr<const SceneRecipe> next;
        if (layer == SceneLayer::Velocity) {
            const EffectContext there = at(context_.sourceFrame + 1);
            GraphCompiler other(stack_, there, false);
            other.placesOnly_ = true;
            next = other.simulationScene(container);
        }
        appendRender(*scene, Render3DOptions(), layer, std::move(next));
        if (output == SimulationOutput::Alpha) {
            push();
            shuffle({3, 3, 3, 3});
        }
    }

    // All a container simulates, through its camera and in its light. Null: nothing.
    std::shared_ptr<const SceneRecipe> simulationScene(const EffectInstance& container) {
        trackGap_ = false;
        const EffectInstance* output = nodeOf(stack_, SimulationGraph::outputNodeOf(stack_, container.nodeId));
        if (!output) {
            return nullptr;
        }
        auto recipe = std::make_shared<SceneRecipe>();
        recipe->cardAspect = pictureAspect();
        std::unordered_map<int, std::int32_t> rows;
        std::vector<int> visiting;
        const auto fed = [&](int source) { return source != EffectStack::Unconnected && isValid(stack_, source); };
        const std::int32_t view = addScene(container.inputAt(EffectPorts::CameraDock), *recipe, rows, visiting);
        const std::int32_t simulation = addSimulation(container, {fed(output->input), fed(output->second), fed(output->mask), fed(output->inputAt(EffectPorts::Liquid)), fed(output->inputAt(EffectPorts::Deformables))}, *recipe);
        if (simulation < 0 || trackGap_) {
            return nullptr;
        }
        mergeRows(*recipe, simulation, view, true); // the last row: the simulation, or this
        recipe->finalize();
        return recipe;
    }

    struct Shown { // of a simulation
        bool particles = false;
        bool volume = false;
        bool rigid = false; // its bodies are looked at
        bool liquid = false;
        bool deformable = false;
        bool any() const { return particles || volume || rigid || liquid || deformable; }
    };
    // The row of what `container` puts out of its simulation; -1: nothing.
    std::int32_t addSimulation(const EffectInstance& container, const Shown& shown, SceneRecipe& recipe) {
        SceneRecipeNode row;
        row.op = SceneOp::Simulation;
        row.graphNode = container.nodeId;
        row.enabled = container.enabled;
        row.particles = shown.particles;
        row.volume = shown.volume;
        row.rigid = shown.rigid;
        row.liquid = shown.liquid;
        row.deformable = shown.deformable;
        row.simulation = shown.any() ? simulationRecipe(container, placesOnly_ ? Shown() : shown, &recipe.pictures) : nullptr;
        return row.simulation ? recipe.add(std::move(row)) : -1;
    }

    std::shared_ptr<const SimulationRecipe> simulationRecipe(const EffectInstance& container, const Shown& looks, std::vector<ScenePictureSource>* pictures) {
        const std::vector<float> values = valuesOf(container);
        const auto whole = [&values](int index) { return static_cast<int>(std::lround(values[static_cast<std::size_t>(index)])); };
        auto recipe = std::make_shared<SimulationRecipe>();
        recipe->node = container.nodeId;
        recipe->start = whole(SubnetValues::Start);
        recipe->last = std::clamp(whole(SubnetValues::End) - whole(SubnetValues::Start), 0, MostSimulationSteps);
        recipe->step = static_cast<std::int32_t>(std::clamp<std::int64_t>(context_.sourceFrame - recipe->start, -1, recipe->last));
        recipe->framesPerSecond = context_.rate.framesPerSecond();
        recipe->substeps = whole(SubnetValues::Substeps);
        recipe->mayCoarsen = context_.draft;
        if (context_.draft) {
            recipe->particleShare = 1 << whole(SubnetValues::PreviewParticles);
            recipe->voxelShare = 1 << whole(SubnetValues::PreviewVoxels);
        }
        recipe->identity = SimulationGraph::identityOf(stack_, container.nodeId, context_);
        recipe->bake = SimulationGraph::frozenBakeOf(container).value_or(recipe->identity);
        auto now = std::make_shared<SimulationMoment>(momentOf(container));
        if (context_.draft) {
            recipe->particleShare = std::max(recipe->particleShare, shareToFit(*now, MostDraftParticles));
        }
        for (const ScenePictureSource& picture : now->pictures) {
            recipe->pictures.push_back(sharedPicture(picture, pictures));
        }
        const auto wear = [&](int id, bool seen) {
            SimulationRecipe::Look& look = recipe->looks.emplace_back();
            const EffectInstance* node = seen ? nodeOf(stack_, id) : nullptr;
            if (!node || node->second == EffectStack::Unconnected || !isValid(stack_, node->second)) {
                return;
            }
            GraphCompiler worn(stack_, context_, false);
            worn.viewing_ = true;
            look.scene = worn.sceneOf(node->second);
            for (const ScenePictureSource& picture : look.scene ? look.scene->pictures : std::vector<ScenePictureSource>()) {
                look.pictures.push_back(sharedPicture(picture, pictures));
            }
        };
        for (const SimulationMoment::Rigid::Object& object : now->rigid.objects) {
            wear(object.node, looks.rigid);
        }
        for (const SimulationMoment::Deformer::Object& object : now->deformer.objects) {
            wear(object.node, looks.deformable);
        }
        recipe->now = std::move(now);
        recipe->timeline = std::make_shared<Timeline>(stack_, context_, container.nodeId);
        return recipe;
    }

public:
    // What lies in `container` at this frame.
    SimulationMoment momentOf(const EffectInstance& container) {
        viewing_ = true; // a gap of a tracker holds the pose before it
        SimulationMoment moment;
        std::unordered_map<int, std::int32_t> rows;
        if (const EffectInstance* output = nodeOf(stack_, SimulationGraph::outputNodeOf(stack_, container.nodeId))) {
            addRigid(container, output->mask, &moment, &rows);
            for (const std::int32_t volume : addVolumes(container, output->second, 0, &moment, &rows)) {
                moment.volumes[static_cast<std::size_t>(volume)].shown = true;
            }
            addLiquid(container, output->inputAt(EffectPorts::Liquid), true, &moment, &rows);
            addDeformer(container, output->inputAt(EffectPorts::Deformables), &moment, &rows);
            for (const std::int32_t system : addParticles(container, output->input, {}, 0, &moment, &rows)) {
                moment.systems[static_cast<std::size_t>(system)].shown = true;
            }
        }
        viewing_ = false;
        return moment;
    }

private:
    // Any frame of a container, for as long as somebody simulates it.
    class Timeline final : public SimulationTimeline {
    public:
        Timeline(const EffectStack& stack, const EffectContext& context, int container)
            : stack_(stack), context_(context), container_(container) {}
        SimulationMoment at(std::int64_t sourceFrame) const override {
            EffectContext there = context_;
            there.frame += sourceFrame - context_.sourceFrame;
            there.sourceFrame = sourceFrame;
            const EffectInstance* container = nodeOf(stack_, container_);
            return container ? GraphCompiler(stack_, there, false).momentOf(*container) : SimulationMoment();
        }

    private:
        const EffectStack stack_; // of its own: the clip may be edited meanwhile
        const EffectContext context_;
        const int container_;
    };

    using Rows = std::unordered_map<int, std::int32_t>;

    // What a particle stream has passed on its way down, from the far end on.
    struct Passed {
        std::int32_t row;
        int group; // it acts on, 0 = all
        std::int32_t volume = -1; // whose flow it is
    };
    static int wholeOf(const std::vector<float>& values, int index) { return static_cast<int>(std::lround(values[static_cast<std::size_t>(index)])); }

    // A system of `group` with what of `passed` acts on it; the same one twice is one.
    std::int32_t addSystem(std::int32_t emitter, std::int32_t parent, int group, const std::vector<Passed>& passed, SimulationMoment* moment) const {
        SimulationMoment::System system;
        system.emitter = emitter;
        system.parent = parent;
        system.shown = false;
        for (auto step = passed.rbegin(); step != passed.rend(); ++step) { // from the emitter on
            if (step->group != 0 && step->group != group) {
                continue;
            }
            switch (moment->rows[static_cast<std::size_t>(step->row)].op) {
            case SimulationOp::Collision: system.colliders.push_back(step->row); break;
            case SimulationOp::Age: system.age = step->row; break; // the last one counts
            default:
                system.forces.push_back(step->row);
                system.flows.push_back(step->volume);
                break;
            }
        }
        const auto known = std::find_if(moment->systems.begin(), moment->systems.end(), [&system](const auto& other) { return other.sameAs(system); });
        if (known != moment->systems.end()) {
            return static_cast<std::int32_t>(known - moment->systems.begin());
        }
        moment->systems.push_back(std::move(system));
        return static_cast<std::int32_t>(moment->systems.size() - 1);
    }

    // The systems in the stream at `endpoint`. A bypassed node lets them through, a
    // bypassed emitter sends none. Parents come before their children.
    std::vector<std::int32_t> addParticles(const EffectInstance& container, int endpoint, std::vector<Passed> passed, int depth, SimulationMoment* moment, Rows* rows) {
        const EffectInstance* node = nodeOf(stack_, endpoint);
        const std::optional<SimulationOp> op = SimulationGraph::opOf(stack_, endpoint);
        if (!node || !op || depth > stack_.size() || ((op == SimulationOp::Emitter || op == SimulationOp::RigidDebris || op == SimulationOp::Whitewater || op == SimulationOp::Granular) && !node->enabled)) {
            return {};
        }
        const auto upstream = [&](int source, std::vector<Passed> with) { return addParticles(container, source, std::move(with), depth + 1, moment, rows); };
        const auto rowOf = [&] { return simulationRow(container, *node, moment, rows); };
        const auto pass = [&](int groupValue, std::int32_t volume = -1) {
            const std::int32_t row = rowOf();
            passed.push_back({row, wholeOf(moment->rows[static_cast<std::size_t>(row)].values, groupValue), volume});
        };
        switch (*op) {
        case SimulationOp::Emitter: return {addSystem(rowOf(), -1, 0, passed, moment)};
        case SimulationOp::RigidDebris:
            addRigid(container, node->input, moment, rows);
            return {addSystem(rowOf(), -1, 0, passed, moment)};
        case SimulationOp::Whitewater: // a container has one
            addLiquid(container, node->input, false, moment, rows);
            if (moment->liquid.solver < 0 || std::any_of(moment->systems.begin(), moment->systems.end(), [&](const auto& system) {
                    const SimulationRow& row = moment->rows[static_cast<std::size_t>(system.emitter)];
                    return row.op == SimulationOp::Whitewater && rows->find(node->nodeId) == rows->end();
                })) {
                return {};
            }
            return {addSystem(rowOf(), -1, 0, {}, moment)};
        case SimulationOp::Granular: // a container has one as well
            if (moment->grains.solver >= 0 && rows->find(node->nodeId) == rows->end()) {
                return {};
            }
            if (moment->grains.solver < 0) {
                addMatter(container, *node, moment, rows, &moment->grains);
            }
            return {addSystem(moment->grains.solver, -1, 0, {}, moment)};
        case SimulationOp::Force:
            if (node->enabled) pass(ForceValues::Group, volumeOfField(container, *node, depth, moment, rows));
            return upstream(node->input, std::move(passed));
        case SimulationOp::Collision:
            if (node->enabled) pass(CollisionValues::Group);
            return upstream(node->input, std::move(passed));
        case SimulationOp::Age:
            if (node->enabled) pass(AgeValues::Group);
            return upstream(node->input, std::move(passed));
        case SimulationOp::Advect:
            for (const std::int32_t volume : node->enabled ? addVolumes(container, node->second, depth + 1, moment, rows) : std::vector<std::int32_t>()) {
                pass(AdvectValues::Group, volume);
            }
            return upstream(node->input, std::move(passed));
        case SimulationOp::Merge: {
            std::vector<std::int32_t> systems = upstream(node->input, passed);
            if (node->enabled) {
                const std::vector<std::int32_t> more = upstream(node->second, std::move(passed));
                systems.insert(systems.end(), more.begin(), more.end());
            }
            return systems;
        }
        case SimulationOp::Spawn: {
            if (!node->enabled) {
                return upstream(node->input, std::move(passed));
            }
            const std::int32_t row = rowOf();
            const std::vector<float> values = moment->rows[static_cast<std::size_t>(row)].values;
            const bool keep = values[SpawnValues::KeepParents] > 0.5F;
            const int from = wholeOf(values, SpawnValues::Parents);
            std::vector<std::int32_t> systems = upstream(node->input, keep ? passed : std::vector<Passed>());
            std::vector<std::int32_t> parents;
            std::copy_if(systems.begin(), systems.end(), std::back_inserter(parents), [&](std::int32_t system) { return from == 0 || groupOf(*moment, system) == from; });
            if (!keep) {
                systems.clear();
            }
            const int group = wholeOf(values, SpawnValues::Group);
            for (const std::int32_t parent : parents) {
                systems.push_back(addSystem(row, parent, group, passed, moment));
            }
            return systems;
        }
        default: return {};
        }
    }
    // The volume the FieldExpression on the Field port of a force reads; -1: none.
    std::int32_t volumeOfField(const EffectInstance& container, const EffectInstance& force, int depth, SimulationMoment* moment, Rows* rows) {
        const EffectInstance* field = nodeOf(stack_, force.second);
        if (!field || !field->enabled || SimulationGraph::opOf(stack_, field->nodeId) != SimulationOp::FieldExpression) {
            return -1;
        }
        const std::vector<std::int32_t> volumes = addVolumes(container, field->input, depth + 1, moment, rows);
        return volumes.empty() ? -1 : volumes.front();
    }
    static int groupOf(const SimulationMoment& moment, std::int32_t system) {
        const SimulationRow& row = moment.rows[static_cast<std::size_t>(moment.systems[static_cast<std::size_t>(system)].emitter)];
        return row.op == SimulationOp::Spawn ? wholeOf(row.values, SpawnValues::Group) : 0;
    }

    // The rigid bodies of a container: one solver with the objects above it, and for
    // each what it passes on its way there.
    void addRigid(const EffectInstance& container, int endpoint, SimulationMoment* moment, Rows* rows) {
        const EffectInstance* node = nodeOf(stack_, endpoint);
        if (!node || !node->enabled || moment->rigid.solver >= 0 || SimulationGraph::opOf(stack_, endpoint) != SimulationOp::RigidSolver) {
            return;
        }
        moment->rigid.solver = simulationRow(container, *node, moment, rows);
        std::vector<Passed> passed; // from the solver up
        int above = node->input;
        for (int guard = stack_.size(); guard > 0; --guard) {
            const EffectInstance* part = nodeOf(stack_, above);
            const std::optional<SimulationOp> kind = SimulationGraph::opOf(stack_, above);
            if (!part || (kind != SimulationOp::RigidObject && kind != SimulationOp::RigidFracture && kind != SimulationOp::RigidConstraint && kind != SimulationOp::RigidForce)) {
                break;
            }
            above = part->input;
            if (!part->enabled) {
                continue;
            }
            const std::int32_t row = simulationRow(container, *part, moment, rows);
            const std::vector<float>& values = moment->rows[static_cast<std::size_t>(row)].values;
            if (kind != SimulationOp::RigidObject) {
                passed.push_back({row, wholeOf(values, kind == SimulationOp::RigidFracture     ? FractureValues::Group
                                                       : kind == SimulationOp::RigidConstraint ? RigidConstraintValues::Group
                                                                                               : ForceValues::Group)});
                continue;
            }
            const int group = wholeOf(values, RigidObjectValues::Group);
            SimulationMoment::Rigid::Object object;
            object.row = row;
            object.node = part->nodeId;
            for (auto step = passed.rbegin(); step != passed.rend(); ++step) {
                if (step->group == 0 || step->group == group) {
                    object.steps.push_back(step->row);
                }
            }
            moment->rigid.objects.push_back(std::move(object));
        }
        std::reverse(moment->rigid.objects.begin(), moment->rigid.objects.end());
    }

    // What flows: the solver `node` with the sources, forces and obstacles above it, and the
    // bodies in its way. Gives the first sea among them, or -1.
    std::int32_t addMatter(const EffectInstance& container, const EffectInstance& node, SimulationMoment* moment, Rows* rows, SimulationMoment::Matter* out) {
        out->solver = simulationRow(container, node, moment, rows);
        addRigid(container, node.second, moment, rows);
        out->bodies = node.second != EffectStack::Unconnected && moment->rigid.solver >= 0;
        std::int32_t ocean = -1;
        int above = node.input;
        for (int guard = stack_.size(); guard > 0; --guard) {
            const EffectInstance* part = nodeOf(stack_, above);
            const std::optional<SimulationOp> kind = SimulationGraph::opOf(stack_, above);
            if (!part || (kind != SimulationOp::LiquidSource && kind != SimulationOp::LiquidForce && kind != SimulationOp::LiquidCollision && kind != SimulationOp::Ocean)) {
                break;
            }
            above = part->input;
            if (part->enabled) {
                const std::int32_t row = simulationRow(container, *part, moment, rows);
                if (kind == SimulationOp::Ocean) {
                    ocean = ocean < 0 ? row : ocean;
                    continue;
                }
                (kind == SimulationOp::LiquidSource ? out->sources : kind == SimulationOp::LiquidForce ? out->forces : out->colliders).push_back(row);
            }
        }
        return ocean;
    }

    // The one liquid of a container: a solver with what lies above it. `shown`: also the
    // mesh round it.
    void addLiquid(const EffectInstance& container, int endpoint, bool shown, SimulationMoment* moment, Rows* rows) {
        const EffectInstance* node = nodeOf(stack_, endpoint);
        const EffectInstance* surface = nullptr;
        for (int guard = stack_.size(); guard > 0 && node && SimulationGraph::opOf(stack_, node->nodeId) == SimulationOp::LiquidSurface; --guard) {
            surface = node->enabled && !surface ? node : surface;
            node = nodeOf(stack_, node->input);
        }
        const std::optional<SimulationOp> made = node && node->enabled ? SimulationGraph::opOf(stack_, node->nodeId) : std::nullopt;
        if (made != SimulationOp::LiquidSolver && made != SimulationOp::Ocean) {
            return;
        }
        SimulationMoment::Liquid& liquid = moment->liquid;
        if (made == SimulationOp::Ocean) { // the sea alone
            if (liquid.solver >= 0) {
                return;
            }
            liquid.ocean = simulationRow(container, *node, moment, rows);
        } else if (liquid.solver < 0) {
            liquid.ocean = addMatter(container, *node, moment, rows, &liquid);
        }
        if (shown && liquid.surface < 0) {
            static const EffectInstance usual = EffectStack::instanceOf(QStringLiteral("simulation.liquidSurface"));
            if (surface) {
                liquid.surface = simulationRow(container, *surface, moment, rows);
                return;
            }
            SimulationRow row;
            row.op = SimulationOp::LiquidSurface;
            row.values = usual.valuesAt(0);
            liquid.surface = static_cast<std::int32_t>(moment->rows.size());
            moment->rows.push_back(std::move(row));
        }
    }

    // Cloth, ropes and soft bodies: one solver with the objects and pins above it.
    void addDeformer(const EffectInstance& container, int endpoint, SimulationMoment* moment, Rows* rows) {
        const EffectInstance* node = nodeOf(stack_, endpoint);
        if (!node || !node->enabled || SimulationGraph::opOf(stack_, endpoint) != SimulationOp::DeformerSolver) {
            return;
        }
        SimulationMoment::Deformer& out = moment->deformer;
        out.solver = simulationRow(container, *node, moment, rows);
        addRigid(container, node->second, moment, rows);
        out.bodies = node->second != EffectStack::Unconnected && moment->rigid.solver >= 0;
        out.winds = addVolumes(container, node->mask, 0, moment, rows);
        std::vector<Passed> pins; // from the solver up
        int above = node->input;
        for (int guard = stack_.size(); guard > 0; --guard) {
            const EffectInstance* part = nodeOf(stack_, above);
            const std::optional<SimulationOp> kind = SimulationGraph::opOf(stack_, above);
            if (!part || (kind != SimulationOp::Deformable && kind != SimulationOp::DeformablePin)) {
                break;
            }
            above = part->input;
            if (!part->enabled) {
                continue;
            }
            const std::int32_t row = simulationRow(container, *part, moment, rows);
            const std::vector<float>& values = moment->rows[static_cast<std::size_t>(row)].values;
            if (kind == SimulationOp::DeformablePin) {
                pins.push_back({row, wholeOf(values, DeformablePinValues::Group)});
                continue;
            }
            const int group = wholeOf(values, DeformableValues::Group);
            SimulationMoment::Deformer::Object object;
            object.row = row;
            object.node = part->nodeId;
            for (auto pin = pins.rbegin(); pin != pins.rend(); ++pin) {
                if (pin->group == 0 || pin->group == group) {
                    object.pins.push_back(pin->row);
                }
            }
            out.objects.push_back(std::move(object));
        }
        std::reverse(out.objects.begin(), out.objects.end());
    }

    // The volumes in the stream at `endpoint`, as indices of SimulationMoment::volumes:
    // files, solvers with what lies below them, and finer ones after what guides them.
    std::vector<std::int32_t> addVolumes(const EffectInstance& container, int endpoint, int depth, SimulationMoment* moment, Rows* rows) {
        const EffectInstance* node = nodeOf(stack_, endpoint);
        const std::optional<SimulationOp> op = SimulationGraph::opOf(stack_, endpoint);
        if (!node || !op || depth > stack_.size()) {
            return {};
        }
        if (op == SimulationOp::VolumeMerge) {
            std::vector<std::int32_t> volumes = addVolumes(container, node->input, depth + 1, moment, rows);
            for (const std::int32_t more : node->enabled ? addVolumes(container, node->second, depth + 1, moment, rows) : std::vector<std::int32_t>()) {
                if (std::find(volumes.begin(), volumes.end(), more) == volumes.end()) {
                    volumes.push_back(more);
                }
            }
            return volumes;
        }
        const auto add = [&](std::int32_t guide) {
            const std::int32_t row = simulationRow(container, *node, moment, rows);
            const auto known = std::find_if(moment->volumes.begin(), moment->volumes.end(), [&](const auto& volume) { return volume.solver == row && volume.guide == guide; });
            const auto index = static_cast<std::int32_t>(known - moment->volumes.begin());
            if (known == moment->volumes.end() && moment->volumes.size() < static_cast<std::size_t>(MostSimulationVolumes)) {
                SimulationMoment::Volume& made = moment->volumes.emplace_back();
                made.solver = row;
                made.guide = guide;
                return std::pair(index, true);
            }
            return std::pair(known == moment->volumes.end() ? -1 : index, false);
        };
        if (op == SimulationOp::VolumeUpres) {
            std::vector<std::int32_t> volumes = addVolumes(container, node->input, depth + 1, moment, rows);
            for (std::int32_t& volume : volumes) {
                const SimulationMoment::Volume& coarse = moment->volumes[static_cast<std::size_t>(volume)];
                if (node->enabled && moment->rows[static_cast<std::size_t>(coarse.solver)].op == SimulationOp::VolumeSolver) { // of a file nothing moves between two frames
                    const std::int32_t finer = add(volume).first;
                    volume = finer >= 0 ? finer : volume;
                }
            }
            return volumes;
        }
        if (!node->enabled || (op != SimulationOp::VolumeSolver && op != SimulationOp::VolumeFile)) {
            return {};
        }
        const auto [index, isNew] = add(-1);
        if (index < 0) {
            return {};
        }
        if (isNew && op == SimulationOp::VolumeSolver) {
            addSources(container, *node, static_cast<std::size_t>(index), depth, moment, rows);
        }
        return {index};
    }
    void addSources(const EffectInstance& container, const EffectInstance& solver, std::size_t index, int depth, SimulationMoment* moment, Rows* rows) {
        const auto volume = [&]() -> SimulationMoment::Volume& { return moment->volumes[index]; }; // more may be added meanwhile
        addRigid(container, solver.second, moment, rows);
        volume().bodies = solver.second != EffectStack::Unconnected && moment->rigid.solver >= 0;
        int below = solver.input;
        for (int guard = stack_.size(); guard > 0; --guard) {
            const EffectInstance* part = nodeOf(stack_, below);
            const std::optional<SimulationOp> kind = SimulationGraph::opOf(stack_, below);
            if (!part || (kind != SimulationOp::VolumeSource && kind != SimulationOp::ParticleSource && kind != SimulationOp::VolumeCollision &&
                          kind != SimulationOp::Shockwave && kind != SimulationOp::VolumeForce)) {
                break;
            }
            below = part->input;
            if (!part->enabled) {
                continue;
            }
            const std::int32_t row = simulationRow(container, *part, moment, rows);
            if (kind == SimulationOp::VolumeSource || kind == SimulationOp::Shockwave) {
                volume().sources.push_back(row);
            } else if (kind == SimulationOp::VolumeForce) {
                volume().forces.push_back(row);
            } else if (kind == SimulationOp::VolumeCollision) {
                volume().obstacles.push_back(row);
            } else {
                const int wanted = wholeOf(moment->rows[static_cast<std::size_t>(row)].values, ParticleSourceValues::Group);
                std::vector<std::int32_t> systems = addParticles(container, part->second, {}, depth + 1, moment, rows);
                systems.erase(std::remove_if(systems.begin(), systems.end(), [&](std::int32_t system) { return wanted != 0 && groupOf(*moment, system) != wanted; }), systems.end());
                volume().injections.push_back({row, std::move(systems)});
            }
        }
    }

    std::int32_t simulationRow(const EffectInstance& container, const EffectInstance& node, SimulationMoment* moment,
                               std::unordered_map<int, std::int32_t>* rows) {
        if (const auto known = rows->find(node.nodeId); known != rows->end()) {
            return known->second;
        }
        SimulationRow row;
        row.op = *SimulationGraph::opOf(stack_, node.nodeId);
        row.values = valuesOf(node);
        row.placement = Mat4::identity();
        const auto sceneAt = [&](int endpoint) -> std::shared_ptr<const SceneRecipe> {
            if (endpoint == EffectStack::Unconnected || !isValid(stack_, endpoint)) {
                return nullptr;
            }
            GraphCompiler shapes(stack_, context_, false); // shapes only, no pictures
            shapes.placesOnly_ = true;
            shapes.viewing_ = true;
            return shapes.sceneOf(endpoint);
        };
        const std::vector<EffectPort>& ports = EffectCatalog::instance().find(node.effectId)->inputPorts();
        if (const auto port = std::find_if(ports.begin(), ports.end(), [](const EffectPort& p) { return p.stream == EffectStream::Field; }); port != ports.end()) {
            const EffectInstance* field = nodeOf(stack_, node.inputAt(port->index));
            row.field = field && field->enabled ? simulationRow(container, *field, moment, rows) : -1;
        }
        if (row.op == SimulationOp::Age || row.op == SimulationOp::FieldExpression || row.op == SimulationOp::PaintField) {
            row.text = node.text.toStdString();
        } else if (row.op == SimulationOp::VolumeFile) {
            row.text = node.text.trimmed().toStdString();
        }
        if (row.op == SimulationOp::Emitter || row.op == SimulationOp::Collision || row.op == SimulationOp::VolumeSource || row.op == SimulationOp::VolumeCollision ||
            row.op == SimulationOp::RigidObject || row.op == SimulationOp::LiquidSource || row.op == SimulationOp::LiquidCollision ||
            row.op == SimulationOp::Deformable) {
            row.geometry = sceneAt(node.second);
        }
        if (row.op == SimulationOp::Emitter || row.op == SimulationOp::VolumeSource || row.op == SimulationOp::LiquidSource) {
            const int own = row.op == SimulationOp::Emitter ? EmitterValues::Track : row.op == SimulationOp::VolumeSource ? SourceValues::Track : LiquidSourceValues::Track;
            // Its own tracker, else that of the container.
            row.placement = nodeOf(stack_, node.motion) ? trackedPlacement(node.motion, row.values, own)
                                                        : trackedPlacement(container.motion, valuesOf(container), SubnetValues::Track);
        }
        if (row.op == SimulationOp::Collision) {
            row.camera = sceneAt(node.inputAt(EffectPorts::CameraDock));
        }
        const bool sees = row.op == SimulationOp::Emitter || row.op == SimulationOp::Collision;
        if (sees && node.mask != EffectStack::Unconnected && isValid(stack_, node.mask)) {
            std::vector<ScenePictureSource> picture;
            // Of a render or a file with layers its distance, else the picture as it is.
            branchPicture(node.mask, true, &picture, row.op == SimulationOp::Collision && hasDepth(node.mask) ? QStringLiteral("depth") : QString());
            if (!picture.empty()) {
                row.picture = static_cast<std::int32_t>(moment->pictures.size());
                moment->pictures.push_back(std::move(picture.front()));
            }
        }
        moment->rows.push_back(std::move(row));
        const auto index = static_cast<std::int32_t>(moment->rows.size() - 1);
        rows->emplace(node.nodeId, index);
        return index;
    }

    // Nodes whose picture has a layer depth.Z: renders and files.
    bool hasDepth(int endpoint) const {
        const EffectInstance* node = nodeOf(stack_, endpoint);
        const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
        return definition && (isSceneRender(definition) || definition->usesMedia());
    }

    // What the tracker at `endpoint` does to what follows it (TrackLinkValues at
    // `first` of `values`); identity without a solve.
    Mat4 trackedPlacement(int endpoint, const std::vector<float>& values, int first) const {
        const EffectInstance* tracker = nodeOf(stack_, endpoint);
        if (!tracker || !tracker->enabled || !tracker->cameraTrack || !tracker->cameraTrack->solve.hasSolution()) {
            return Mat4::identity();
        }
        const auto value = [&](int index) { return values[static_cast<std::size_t>(first + index)]; };
        const std::optional<CameraTrackBinding::Placement> motion =
            trackedMotion(*tracker, std::lround(value(TrackLinkValues::Mode)) == TrackLinkValues::Stabilize);
        const CameraTrackBinding::Placement offset{{}, {value(TrackLinkValues::OffsetX), value(TrackLinkValues::OffsetY), value(TrackLinkValues::OffsetZ)}};
        return transformFromValues(CameraTrackBinding::transformValues(motion.value_or(CameraTrackBinding::Placement{}) * offset));
    }

    static std::int32_t sharedPicture(const ScenePictureSource& picture, std::vector<ScenePictureSource>* rows) {
        const auto known = std::find_if(rows->begin(), rows->end(), [&](const ScenePictureSource& row) {
            return row.identity == picture.identity && row.data == picture.data;
        });
        if (known != rows->end()) {
            return static_cast<std::int32_t>(known - rows->begin());
        }
        rows->push_back(picture);
        return static_cast<std::int32_t>(rows->size() - 1);
    }

public:
    // The simulation of a container alone (EffectStack::simulationOf).
    std::shared_ptr<const SceneRecipe> simulationAlone(const EffectInstance& container) {
        auto recipe = std::make_shared<SceneRecipe>();
        recipe->cardAspect = pictureAspect();
        if (addSimulation(container, {true, true, false, true, true}, *recipe) < 0) {
            return nullptr;
        }
        recipe->finalize();
        return recipe;
    }

private:
    static constexpr int MostSimulationSteps = 1'000'000;

    // Where everything a Render 3D node shows is at another frame of the source:
    // the same rows, their pictures only named.
    std::shared_ptr<const SceneRecipe> placesAt(const EffectInstance& node, qint64 sourceFrame) const {
        const EffectContext there = at(sourceFrame);
        GraphCompiler other(stack_, there, false);
        other.placesOnly_ = true;
        other.viewing_ = viewing_;
        bool gap = false;
        return other.renderScene(node, &gap);
    }
    EffectContext at(qint64 sourceFrame) const {
        EffectContext there = context_;
        there.frame += sourceFrame - context_.sourceFrame;
        there.sourceFrame = sourceFrame;
        return there;
    }

    // The lens distortion Render 3D applies: the active camera's (Camera 3D
    // Lens Distortion, from its tracker or by hand) with the slopes of that
    // camera at the picture and the overscan the render needs. Inactive
    // without distortion, without a camera (the default camera is a
    // pinhole) and without a scene host (nothing known about the scene). Only evaluated when a camera row carries a lens at all.
    struct RenderLens {
        bool active = false;
        std::array<float, 4> k{0.0F, 0.0F, 0.0F, 0.0F};
        float slopeRight = 1.0F;
        float slopeTop = 1.0F;
        float overscan = 1.0F;
    };
    RenderLens renderLens(const SceneRecipe& scene) const {
        RenderLens lens;
        const bool any = std::any_of(scene.nodes.begin(), scene.nodes.end(), [](const SceneRecipeNode& row) {
            return row.op == SceneOp::Camera && row.enabled && LensDistortion::fromCoefficients(row.lens).isActive();
        });
        if (!any || !SceneHost::shared()) {
            return lens;
        }
        CameraOptics fallback;
        const SceneEvaluation evaluation = SceneHost::evaluateShared(scene, &fallback);
        const Scene3D& evaluated = *evaluation.scene;
        if (evaluated.activeCamera < 0) {
            return lens;
        }
        const std::int32_t payload = evaluated.payload[static_cast<std::size_t>(evaluated.activeCamera)];
        if (payload < 0 || static_cast<std::size_t>(payload) >= evaluated.cameras.size()) {
            return lens;
        }
        const CameraOptics& optics = evaluated.cameras[static_cast<std::size_t>(payload)];
        if (!optics.distortion.isActive()) {
            return lens;
        }
        constexpr int Height = 1000;
        const int width = std::max(1, static_cast<int>(std::lround(pictureAspect() * Height)));
        const FrustumSlope slope = frustumSlope(optics, width, Height);
        lens.active = true;
        lens.k = optics.distortion.coefficients();
        lens.slopeRight = slope.right;
        lens.slopeTop = slope.top;
        lens.overscan = optics.distortion.overscan(slope.right, slope.top);
        return lens;
    }
    // The LensDistort pass of `lens` (nothing when inactive).
    static bool appendLens(const RenderLens& lens, int filter, EffectChain* chain, bool map = false) {
        return !lens.active ||
               chain->appendLensDistortion(lens.k, lens.slopeRight, lens.slopeTop, lens.overscan, filter, map);
    }

    // EffectContext::lights: of the scene at `endpoint`.
    std::vector<FlareLight> lightsOf(int endpoint) {
        std::vector<FlareLight> lights;
        const std::shared_ptr<const SceneRecipe> recipe = endpoint != EffectStack::Unconnected ? sceneOf(endpoint) : nullptr;
        if (!recipe) {
            return lights;
        }
        CameraOptics optics;
        const SceneEvaluation evaluation = SceneHost::evaluateShared(*recipe, &optics);
        const Scene3D& scene = *evaluation.scene;
        const std::vector<Mat4> world = evaluateWorld(scene);
        Mat4 view = viewMatrix(translation({0.0F, 0.0F, DefaultCameraDistance}));
        if (scene.activeCamera >= 0) {
            const auto camera = static_cast<std::size_t>(scene.activeCamera);
            view = viewMatrix(world[camera]);
            optics = scene.cameras[static_cast<std::size_t>(scene.payload[camera])];
        }
        constexpr int Height = 1000;
        const FrustumSlope slope = frustumSlope(optics, std::max(1, static_cast<int>(std::lround(pictureAspect() * Height))), Height);
        for (std::size_t row = 0; row < scene.nodeCount(); ++row) {
            if (scene.kind[row] != SceneNodeKind::Light) {
                continue;
            }
            const SceneLight& light = scene.lights[static_cast<std::size_t>(scene.payload[row])];
            if (light.kind == LightKind::Environment || light.intensity <= 0.0F) {
                continue;
            }
            // The sun is infinitely far where its light comes from (it shines along -Z).
            const Mat4 seen = view * world[row];
            const Vec3 at = light.kind == LightKind::Directional ? transformVector(seen, {0.0F, 0.0F, 1.0F}) : transformPoint(seen, {});
            if (!(at.z < -1e-4F)) {
                continue;
            }
            double x = -at.x / at.z;
            double y = at.y / at.z; // down
            if (optics.distortion.isActive()) {
                optics.distortion.distort(x, y, &x, &y);
            }
            FlareLight flare;
            flare.at = {0.5F + 0.5F * static_cast<float>(x) / slope.right, 0.5F + 0.5F * static_cast<float>(y) / slope.top};
            const float strength = light.intensity / (1.0F + light.intensity / 6.0F); // as the found ones (flareLights)
            for (std::size_t c = 0; c < 3; ++c) {
                flare.colour[c] = light.color[c] * strength;
            }
            lights.push_back(flare);
        }
        return lights;
    }

    float pictureAspect() const {
        return context_.pictureAspect > 0.0F ? context_.pictureAspect : 16.0F / 9.0F;
    }

    // The 3D subgraph ending at `endpoint` as a recipe (pure data, values at
    // this frame), or null if `endpoint` is no 3D node. Nodes reached twice
    // are added once (a recipe is a DAG); cycles cannot occur (connect()
    // rejects them), a corrupt file is cut off by the `visiting` guard.
    std::shared_ptr<const SceneRecipe> sceneOf(int endpoint) {
        auto recipe = std::make_shared<SceneRecipe>();
        recipe->cardAspect = pictureAspect();
        std::unordered_map<int, std::int32_t> rows;
        std::vector<int> visiting;
        if (addScene(endpoint, *recipe, rows, visiting) < 0) {
            return nullptr;
        }
        recipe->finalize();
        return recipe;
    }

    // What a Render 3D node renders at this frame: the subgraph on its Scene
    // port plus the managers in its docks (bypassed managers are ignored),
    // as one recipe. Managers are resolved here, never in the evaluator
    // (SceneManagers.h): each visible / switched-on slot adds its generator
    // as a plain row with the manager's overrides; meshes and lights are
    // merged in; the active camera slot of a Camera Manager is merged in
    // as the camera that renders (Merge 3D "Second input"), any camera of
    // the scene is then ignored. Only what is rendered enters the recipe,
    // so an unused camera or hidden mesh costs nothing and leaves the hash
    // alone. *gap: a Camera Manager is docked but no slot films this frame
    // (null is returned; the render shows nothing). Null without anything
    // to render.
    std::shared_ptr<const SceneRecipe> renderScene(const EffectInstance& render, bool* gap) {
        *gap = false;
        trackGap_ = false;
        auto recipe = std::make_shared<SceneRecipe>();
        recipe->cardAspect = pictureAspect();
        std::unordered_map<int, std::int32_t> rows;
        std::vector<int> visiting;
        std::int32_t root = addScene(render.input, *recipe, rows, visiting);
        // A tracked camera of the scene without a solve at this frame: a gap,
        // unless a docked Camera Manager decides the camera (then only its
        // active slot counts).
        bool sceneGap = trackGap_;
        for (const auto& [dock, kind] : {std::pair{EffectPorts::MeshDock, SceneOp::MeshManager},
                                         std::pair{EffectPorts::LightDock, SceneOp::LightManager}}) {
            if (const EffectInstance* manager = dockedManager(render, dock, kind)) {
                const std::vector<float> values = managerValues(*manager);
                for (int slot = 0; slot < manager->portCount(); ++slot) {
                    if (managerSlotOn(kind, values, slot)) {
                        root = mergeRows(*recipe, root, generatorRow(*recipe, *manager, kind, values, slot), false);
                    }
                }
            }
        }
        if (const EffectInstance* manager = dockedManager(render, EffectPorts::CameraDock, SceneOp::CameraManager)) {
            const std::vector<float> values = managerValues(*manager);
            std::uint64_t usable = 0;
            for (int slot = 0; slot < std::min(manager->portCount(), SceneValues::ManagerSlots); ++slot) {
                if (enabledGenerator(manager->inputAt(slot), SceneOp::Camera)) {
                    usable |= std::uint64_t{1} << slot;
                }
            }
            const int slot = activeCameraSlot(values, context_.sourceFrame, usable);
            if (slot >= 0) {
                trackGap_ = false;
                const std::int32_t camera = generatorRow(*recipe, *manager, SceneOp::CameraManager, values, slot);
                sceneGap = trackGap_;
                root = root < 0 ? camera : mergeRows(*recipe, root, camera, true);
            } else if (!viewing_) {
                *gap = true;
                return nullptr;
            }
        }
        if (sceneGap) {
            *gap = true;
            return nullptr;
        }
        if (root < 0) {
            return nullptr;
        }
        if (root != static_cast<std::int32_t>(recipe->nodes.size()) - 1) {
            // The root must be the last row (it is unless a shared row came
            // back): an identity Transform 3D on top keeps that true.
            SceneRecipeNode identity;
            identity.op = SceneOp::Transform;
            identity.values = defaultValues(sceneParameters(SceneOp::Transform));
            identity.inputs[0] = root;
            root = recipe->add(std::move(identity));
        }
        if (!placesOnly_) {
            addLocks(render, recipe.get());
        }
        recipe->finalize();
        return recipe;
    }

    // The scene at every frame a projection is locked to (SceneRecipe::locks).
    void addLocks(const EffectInstance& render, SceneRecipe* recipe) const {
        std::vector<std::int64_t> frames;
        for (const SceneRecipeNode& row : recipe->nodes) {
            if (row.projector && holdOf(row) == SceneValues::ProjectionHold::Lock) {
                frames.push_back(heldFrameOf(row));
            }
        }
        std::sort(frames.begin(), frames.end());
        frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
        for (const std::int64_t frame : frames) {
            if (std::shared_ptr<const SceneRecipe> there = placesAt(render, frame)) {
                recipe->locks.push_back({frame, std::move(there)});
            }
        }
    }

    // How the projection of a Mesh 3D or a card is held, and at which frame.
    static float projectionValue(const SceneRecipeNode& row, int offset) {
        const int index = (row.op == SceneOp::Mesh   ? SceneValues::MeshProjectionHold
                           : row.op == SceneOp::Text ? SceneValues::TextProjectionHold
                                                     : SceneValues::CardProjectionHold) + offset;
        return index < static_cast<int>(row.values.size()) ? row.values[static_cast<std::size_t>(index)] : 0.0F;
    }
    static SceneValues::ProjectionHold holdOf(const SceneRecipeNode& row) {
        return static_cast<SceneValues::ProjectionHold>(std::clamp(static_cast<int>(std::lround(projectionValue(row, 0))), 0, 2));
    }
    static std::int64_t heldFrameOf(const SceneRecipeNode& row) { return std::llround(projectionValue(row, 1)); }

    // The enabled manager of `kind` in dock `dock` of `render`, or null.
    const EffectInstance* dockedManager(const EffectInstance& render, int dock, SceneOp kind) const {
        const EffectInstance* manager = nodeOf(stack_, render.inputAt(dock));
        return manager && manager->enabled && sceneOpOf(stack_, manager->nodeId) == kind ? manager : nullptr;
    }

    std::vector<float> valuesOf(const EffectInstance& node) const {
        return buildValues(stack_, node, context_);
    }
    std::vector<float> managerValues(const EffectInstance& manager) const { return valuesOf(manager); }

    // The enabled generator of `op` at `endpoint`, or null.
    const EffectInstance* enabledGenerator(int endpoint, SceneOp op) const {
        const EffectInstance* node = nodeOf(stack_, endpoint);
        return node && node->enabled && sceneOpOf(stack_, endpoint) == op ? node : nullptr;
    }

    // The generator in `slot` of a manager as a new row with the manager's
    // overrides (never shared: the same node elsewhere keeps its own
    // values); -1 if the slot holds no enabled generator.
    std::int32_t generatorRow(SceneRecipe& recipe, const EffectInstance& manager, SceneOp kind,
                              const std::vector<float>& values, int slot) {
        const EffectInstance* node = enabledGenerator(manager.inputAt(slot), managedOp(kind));
        if (!node) {
            return -1;
        }
        SceneRecipeNode row;
        row.op = managedOp(kind);
        row.graphNode = node->nodeId;
        row.values = valuesOf(*node);
        const std::vector<float> own = row.values; // what a track does, before the overrides
        applyManager(kind, values, slot, &row.values);
        bindInputs(*node, recipe, &row);
        if (row.op == SceneOp::Camera) {
            bindCameraTrack(*node, own, &row);
        }
        return addTracked(*node, own, std::move(row), recipe);
    }

    // A Merge 3D row of `a` and `b` (either may be -1: the other is the
    // result); `cameraFromB`: b's camera renders (Merge "Second input").
    static std::int32_t mergeRows(SceneRecipe& recipe, std::int32_t a, std::int32_t b, bool cameraFromB) {
        if (a < 0 || b < 0) {
            return a < 0 ? b : a;
        }
        SceneRecipeNode merge;
        merge.op = SceneOp::Merge;
        merge.values = defaultValues(sceneParameters(SceneOp::Merge));
        merge.values[SceneValues::MergeCamera] = cameraFromB ? 1.0F : 0.0F;
        merge.inputs = {a, b};
        return recipe.add(std::move(merge));
    }

    // A value of a Camera 3D beyond its scene block (Track Mode, lens).
    static float cameraExtra(const std::vector<float>& values, int index, float fallback) {
        return values.size() > static_cast<std::size_t>(index) ? values[static_cast<std::size_t>(index)] : fallback;
    }

    // A Camera 3D row: its Track input and lens distortion applied. `own`
    // holds the node's values (Track Mode and the lens lie after the scene
    // block); they never reach the recipe values, so a camera without a
    // tracker and without distortion renders and hashes exactly as before.
    // With a tracker (enabled, mode Follow or Offset) the solved camera of
    // this frame drives it. Not analysed yet (no solved frame at all): the
    // camera keeps its own values, as if unwired, so wiring never blanks
    // the picture. A solve without a camera at this frame (cut, dropout,
    // outside the range) is a gap (trackGap_): no picture in 2D, no silent
    // fallback; the 3D view (viewing_) holds the nearest solved pose. Baked: the camera's own keys, the
    // input is ignored. The lens (SceneRecipeNode::lens): the tracker's
    // solved one while it drives the camera (Lens Distortion "From track"),
    // the camera's K1..P2 ("Manual"), or none ("Off").
    void bindCameraTrack(const EffectInstance& camera, const std::vector<float>& own, SceneRecipeNode* row) const {
        std::vector<float>* values = &row->values;
        values->resize(static_cast<std::size_t>(SceneValues::CameraFloats));
        row->lens = {0.0F, 0.0F, 0.0F, 0.0F};
        const int trackMode = static_cast<int>(std::lround(cameraExtra(own, SceneValues::CameraFloats, 0.0F)));
        const int lensMode = static_cast<int>(
            std::lround(cameraExtra(own, CameraLensValues::Mode, static_cast<float>(CameraLensValues::FromTrack))));
        if (lensMode == CameraLensValues::Manual) {
            row->lens = {cameraExtra(own, CameraLensValues::K1, 0.0F), cameraExtra(own, CameraLensValues::K2, 0.0F),
                         cameraExtra(own, CameraLensValues::P1, 0.0F), cameraExtra(own, CameraLensValues::P2, 0.0F)};
        }
        if (camera.motion == EffectStack::Unconnected || trackMode == CameraTrackModeValues::Baked) {
            return;
        }
        const EffectInstance* tracker = nodeOf(stack_, camera.motion);
        if (!tracker || !tracker->enabled) {
            return; // a bypassed tracker: as if none were wired
        }
        if (!tracker->cameraTrack || !tracker->cameraTrack->solve.hasSolution()) {
            return; // not analysed (or nothing solved) yet: the camera's own values, a clean picture
        }
        const CameraTrackData& data = tracker->cameraTrack->solve;
        const CameraTrackFrame* frame = data.solvedAt(context_.sourceFrame);
        if (!frame && viewing_) {
            frame = data.nearestSolved(context_.sourceFrame); // the 3D view holds the camera
        }
        if (!frame) {
            trackGap_ = true;
            return;
        }
        *values = CameraTrackBinding::trackedCameraValues(std::move(*values), data, *frame, trackMode, pictureAspect());
        if (lensMode == CameraLensValues::FromTrack) {
            row->lens = CameraTrackBinding::lensDistortion(data);
        }
    }

    // The 3D Track input of a generator and where its values (TrackLinkValues)
    // start; nullopt: it has none.
    struct TrackLink {
        int port = 0;
        int values = 0;
    };
    static std::optional<TrackLink> trackLinkOf(SceneOp op) {
        switch (op) {
        case SceneOp::Mesh: return TrackLink{EffectPorts::Main, SceneValues::MeshTrackLink};
        case SceneOp::Text: return TrackLink{EffectPorts::Main, SceneValues::TextFloats};
        case SceneOp::Card: return TrackLink{EffectPorts::Motion, SceneValues::CardFloats};
        case SceneOp::Light: return TrackLink{EffectPorts::Motion, SceneValues::LightTrackLink};
        default: return std::nullopt;
        }
    }

    // The row of a generator, below a Transform 3D row of its own while a
    // tracker moves it: what it places itself stays in its own values, as the
    // handles in the 3D view edit them. No other pass, no other picture.
    //
    // The tracker is off or has solved nothing yet: as if none were wired. No
    // solve at this frame: the generator does not show (the 3D view holds the
    // nearest one).
    std::int32_t addTracked(const EffectInstance& node, const std::vector<float>& own, SceneRecipeNode row,
                            SceneRecipe& recipe) const {
        const std::optional<TrackLink> link = trackLinkOf(row.op);
        if (!link) {
            return recipe.add(std::move(row));
        }
        // The recipe knows nothing of them: what comes behind closes up.
        const auto first = std::min(static_cast<std::size_t>(link->values), row.values.size());
        const auto last = std::min(first + TrackLinkValues::Count, row.values.size());
        row.values.erase(row.values.begin() + static_cast<std::ptrdiff_t>(first), row.values.begin() + static_cast<std::ptrdiff_t>(last));
        const EffectInstance* tracker = nodeOf(stack_, node.inputAt(link->port));
        if (!tracker || !tracker->enabled || !tracker->cameraTrack || !tracker->cameraTrack->solve.hasSolution()) {
            return recipe.add(std::move(row));
        }
        const auto value = [&](int index) {
            const auto at = static_cast<std::size_t>(link->values + index);
            return at < own.size() ? own[at] : 0.0F;
        };
        const bool stabilize = std::lround(value(TrackLinkValues::Mode)) == TrackLinkValues::Stabilize;
        const std::optional<CameraTrackBinding::Placement> motion = trackedMotion(*tracker, stabilize);
        SceneRecipeNode parent;
        parent.op = SceneOp::Transform;
        parent.values = CameraTrackBinding::transformValues(
            motion.value_or(CameraTrackBinding::Placement{}) *
            CameraTrackBinding::Placement{{},
                                          {value(TrackLinkValues::OffsetX), value(TrackLinkValues::OffsetY),
                                           value(TrackLinkValues::OffsetZ)}});
        row.enabled = row.enabled && motion.has_value();
        parent.inputs[0] = recipe.add(std::move(row));
        return recipe.add(std::move(parent));
    }

    // Where `tracker` puts what follows it at this frame, or (`stabilize`) what
    // takes its motion since the first solved frame back; nullopt: no solve.
    std::optional<CameraTrackBinding::Placement> trackedMotion(const EffectInstance& tracker, bool stabilize) const {
        using CameraTrackBinding::Placement;
        const CameraTrackData& data = tracker.cameraTrack->solve;
        const auto solved = [&](std::int64_t at) {
            const CameraTrackFrame* frame = data.solvedAt(at);
            return frame || !viewing_ ? frame : data.nearestSolved(at);
        };
        const CameraTrackFrame* now = solved(context_.sourceFrame);
        if (!now) {
            return std::nullopt;
        }
        // A camera of the scene that follows the track itself carries its
        // motion: its world holds still already.
        const bool filmed = std::any_of(stack_.instances().begin(), stack_.instances().end(), [&](const EffectInstance& node) {
            return node.enabled && node.motion == tracker.nodeId && sceneOpOf(stack_, node.nodeId) == SceneOp::Camera;
        });
        if (filmed && !stabilize) {
            return Placement{};
        }
        const auto motionAt = [&](const CameraTrackFrame& frame) {
            const Placement back = CameraTrackBinding::placementOf(frame).inverse();
            return filmed ? back : filmingCamera(tracker, frame.frame) * back;
        };
        if (!stabilize) {
            return motionAt(*now);
        }
        const auto first = std::find_if(data.frames.begin(), data.frames.end(),
                                        [](const CameraTrackFrame& frame) { return frame.solved(); });
        return filmed ? motionAt(*now).inverse() * motionAt(*first) : motionAt(*first) * motionAt(*now).inverse();
    }

    // The camera that films what `tracker` follows, at a frame: the Camera 3D on
    // its Camera input, else the one of a scene without a camera.
    CameraTrackBinding::Placement filmingCamera(const EffectInstance& tracker, std::int64_t frame) const {
        const EffectInstance* camera = nodeOf(stack_, tracker.second);
        if (!camera || !camera->enabled || sceneOpOf(stack_, tracker.second) != SceneOp::Camera) {
            return CameraTrackBinding::defaultCameraPlacement();
        }
        const EffectContext there = at(frame);
        GraphCompiler other(stack_, there, false);
        other.viewing_ = true;
        SceneRecipeNode row;
        row.op = SceneOp::Camera;
        row.values = other.valuesOf(*camera);
        const std::vector<float> own = row.values;
        other.bindCameraTrack(*camera, own, &row);
        return CameraTrackBinding::placementOf(row.values);
    }

    // The angles of a Transform 3D with a weight: as that lets them come, not as the keys say.
    void weigh(const EffectInstance& node, std::vector<float>* values) const {
        const auto swing = static_cast<std::size_t>(SceneValues::TransformSwing);
        const auto settle = static_cast<std::size_t>(SceneValues::TransformSettle);
        const double rate = context_.rate.isValid() ? static_cast<double>(context_.rate.num) / static_cast<double>(context_.rate.den) : 0.0;
        const bool still = node.animation.isEmpty() && node.links.isEmpty();
        if (still || values->size() <= settle || (*values)[swing] <= 0.0F || rate <= 0.0) {
            return;
        }
        const Inertia inertia{(*values)[swing], (*values)[settle]};
        const std::int64_t now = context_.sourceFrame;
        const std::int64_t first = now - inertia.memory(rate);
        std::vector<std::array<float, 3>> wanted;
        for (std::int64_t f = first; f <= now; ++f) {
            const std::vector<float> then = buildValues(stack_, node, at(f));
            wanted.push_back({then[SceneValues::RotateX], then[SceneValues::RotateY], then[SceneValues::RotateZ]});
        }
        for (std::size_t axis = 0; axis < 3; ++axis) {
            (*values)[SceneValues::RotateX + axis] =
                static_cast<float>(inertia.at(now, rate, [&](std::int64_t f) { return static_cast<double>(wanted[static_cast<std::size_t>(f - first)][axis]); }));
        }
    }

    std::int32_t addScene(int endpoint, SceneRecipe& recipe, std::unordered_map<int, std::int32_t>& rows,
                          std::vector<int>& visiting) {
        const auto known = rows.find(endpoint);
        if (known != rows.end()) {
            return known->second;
        }
        const EffectInstance* node = nodeOf(stack_, endpoint);
        const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
        if (definition && definition->simulationOp() && std::find(visiting.begin(), visiting.end(), endpoint) == visiting.end()) {
            visiting.push_back(endpoint);
            const std::int32_t row = addSimulated(endpoint, *node, recipe, rows, visiting);
            visiting.pop_back();
            rows.emplace(endpoint, row);
            return row;
        }
        const std::optional<SceneOp> op = definition ? definition->sceneOp() : std::nullopt;
        if (!op || std::find(visiting.begin(), visiting.end(), endpoint) != visiting.end()) {
            return -1;
        }
        visiting.push_back(endpoint);
        SceneRecipeNode recipeNode;
        recipeNode.op = *op;
        recipeNode.graphNode = endpoint;
        recipeNode.enabled = node->enabled;
        recipeNode.values = valuesOf(*node);
        const std::vector<float> own = recipeNode.values;
        if (*op == SceneOp::Transform) {
            weigh(*node, &recipeNode.values);
        }
        if (*op == SceneOp::Camera) {
            bindCameraTrack(*node, own, &recipeNode);
        }
        bindInputs(*node, recipe, &recipeNode);
        if (*op == SceneOp::Transform || *op == SceneOp::Merge) {
            recipeNode.inputs[0] = addScene(node->input, recipe, rows, visiting);
            recipeNode.inputs[1] = addScene(node->second, recipe, rows, visiting);
        }
        visiting.pop_back();
        const std::int32_t row = addTracked(*node, own, std::move(recipeNode), recipe);
        rows.emplace(endpoint, row);
        return row;
    }

    // The scenes simulation nodes put out: that of a container, and inside it the one
    // that is wired to it.
    std::int32_t addSimulated(int endpoint, const EffectInstance& node, SceneRecipe& recipe, std::unordered_map<int, std::int32_t>& rows,
                              std::vector<int>& visiting) {
        const std::optional<SimulationOp> op = SimulationGraph::opOf(stack_, endpoint);
        if (op == SimulationOp::Input) {
            const EffectInstance* container = nodeOf(stack_, node.container);
            return container ? addScene(container->input, recipe, rows, visiting) : -1;
        }
        const auto output = static_cast<SimulationOutput>(EffectStack::outputOfEndpoint(endpoint));
        const bool volume = output == SimulationOutput::Volume;
        const EffectInstance* inside = op == SimulationOp::Subnet && (volume || output == SimulationOutput::Particles) && isValid(stack_, endpoint)
                                           ? nodeOf(stack_, SimulationGraph::outputNodeOf(stack_, node.nodeId))
                                           : nullptr;
        if (!inside) {
            return -1;
        }
        const auto fed = [&](int source) { return !volume && source != EffectStack::Unconnected && isValid(stack_, source); };
        return addSimulation(node, {fed(inside->input), volume, fed(inside->mask), fed(inside->inputAt(EffectPorts::Liquid)), fed(inside->inputAt(EffectPorts::Deformables))}, recipe);
    }

    // What a 3D node takes besides scenes: its files, its pictures and the camera
    // that projects them.
    void bindInputs(const EffectInstance& node, SceneRecipe& recipe, SceneRecipeNode* row) {
        struct Input {
            std::size_t slot; // SceneRecipeNode::pictures
            int port;
            int line; // of the node's text, the file for an open port; -1 = none
            bool data;
        };
        static const std::vector<Input> meshInputs{
            {static_cast<std::size_t>(TextureSlot::BaseColor), EffectPorts::Second, 1, false},
            {static_cast<std::size_t>(TextureSlot::Metallic), EffectPorts::Mask, 2, true},
            {static_cast<std::size_t>(TextureSlot::Roughness), EffectPorts::Motion, 3, true},
            {static_cast<std::size_t>(TextureSlot::Normal), EffectPorts::NormalMap, 4, true},
            {static_cast<std::size_t>(TextureSlot::Emission), EffectPorts::EmissionMap, 5, false}};
        static const std::vector<Input> cardInputs{{0, EffectPorts::Main, -1, false},
                                                   {DepthMapPicture, EffectPorts::Mask, 0, true}};
        static const std::vector<Input> lightInputs{{0, EffectPorts::Main, 0, false}};
        static const std::vector<Input> textInputs{{SceneValues::TextFrontPicture, EffectPorts::Second, -1, false},
                                                   {SceneValues::TextBevelPicture, EffectPorts::Mask, -1, false},
                                                   {SceneValues::TextSidesPicture, EffectPorts::Motion, -1, false},
                                                   {SceneValues::TextNormalPicture, EffectPorts::NormalMap, -1, true},
                                                   {SceneValues::TextEmissionPicture, EffectPorts::EmissionMap, -1, false}};
        const std::vector<Input>* inputs = nullptr;
        int projector = EffectPorts::Second;
        switch (row->op) {
        case SceneOp::Mesh:
            row->text = node.text.section(QLatin1Char('\n'), 0, 0).toStdString();
            row->time = static_cast<double>(context_.sourceFrame) *
                            static_cast<double>(row->values[SceneValues::MeshTimeScale]) +
                        static_cast<double>(row->values[SceneValues::MeshTimeOffset]);
            inputs = &meshInputs;
            projector = EffectPorts::MeshProjector;
            break;
        case SceneOp::Fog:
            row->values.resize(static_cast<std::size_t>(SceneValues::FogFloats));
            for (const int port : {EffectPorts::FogUp, EffectPorts::FogOut}) { // 1 on the ground, 0 at the top; 0 at the camera, 1 far away
                const std::vector<float> curve = falloffOf(node.inputAt(port));
                row->values.push_back(curve.empty() ? 0.0F : 1.0F);
                for (int knot = 0; knot < SceneFog::Knots; ++knot) {
                    const float place = static_cast<float>(knot) / static_cast<float>(SceneFog::Knots - 1);
                    const float density = curve.empty() ? 0.0F : std::max(MathCurve::evaluate(curve.data(), port == EffectPorts::FogOut ? place : 1.0F - place), 0.0F);
                    row->values.push_back(std::isfinite(density) ? density : 0.0F);
                }
            }
            break;
        case SceneOp::Card:
            inputs = &cardInputs;
            break;
        case SceneOp::Text:
            row->shape = shapeOf(node, row->values);
            inputs = &textInputs;
            projector = EffectPorts::MeshProjector;
            break;
        case SceneOp::Light:
            if (std::lround(row->values[SceneValues::LightKindChoice]) == static_cast<long>(LightKind::Environment)) {
                inputs = &lightInputs;
            }
            break;
        default:
            row->text = node.text.toStdString();
            break;
        }
        if (!inputs || !node.enabled) {
            return;
        }
        for (const Input& input : *inputs) {
            const int source = node.inputAt(input.port);
            const QString file = input.line < 0 ? QString() : node.text.section(QLatin1Char('\n'), input.line, input.line).trimmed();
            if (source != EffectStack::Unconnected && isValid(stack_, source)) {
                row->pictures[input.slot] = branchPicture(source, input.data, &recipe.pictures);
            } else if (!file.isEmpty()) {
                row->pictures[input.slot] = filePicture(file, input.data, &recipe.pictures);
            }
        }
        const int camera = row->op == SceneOp::Light ? EffectStack::Unconnected : node.inputAt(projector);
        if (camera != EffectStack::Unconnected && row->pictures[0] >= 0) {
            const EffectContext held = holdOf(*row) == SceneValues::ProjectionHold::Follow ? context_ : at(heldFrameOf(*row));
            GraphCompiler other(stack_, held, false);
            other.placesOnly_ = true;
            row->projector = other.sceneOf(camera);
        }
    }

    static std::shared_ptr<const TextShape> shapeOf(const EffectInstance& node, const std::vector<float>& values) {
        const auto at = [&values](int index) { return values[static_cast<std::size_t>(index)]; };
        TextStyle style;
        style.text = node.text;
        style.family = node.font;
        style.bold = at(SceneValues::TextBold) > 0.5F;
        style.italic = at(SceneValues::TextItalic) > 0.5F;
        style.alignment = static_cast<int>(std::lround(at(SceneValues::TextAlignment)));
        style.tracking = at(SceneValues::TextTracking);
        style.wordSpacing = at(SceneValues::TextWordSpacing);
        style.lineSpacing = at(SceneValues::TextLineSpacing);
        return TextOutlines::of(style);
    }

    // A branch of the 2D graph as a picture of the recipe: a chain of its own that
    // fetches Media In as footage and runs at the size of what it starts from.
    // `inClip`: at the size of the clip, whatever it starts from.
    std::int32_t branchPicture(int endpoint, bool data, std::vector<ScenePictureSource>* pictures, const QString& layer = {}, bool inClip = false,
                               int offset = 0) {
        if (placesOnly_) {
            return 0;
        }
        GraphCompiler branch(stack_, offset == 0 ? context_ : at(shiftedFrame(offset)), false);
        branch.shifted_ = true;
        branch.active_ = active_;
        if (inClip && endpoint != EffectStack::MediaIn && !context_.clip.isEmpty()) {
            branch.clip(); // the first picture of a chain gives its raster
        }
        branch.compile(endpoint, layer);
        complete_ = complete_ && branch.complete();
        return addPicture(branch.take(), data, pictures);
    }
    std::int32_t filePicture(const QString& file, bool data, std::vector<ScenePictureSource>* pictures) const {
        if (placesOnly_) {
            return 0;
        }
        EffectChain chain;
        chain.appendMedia({file, context_.sourceFrame}, MediaFit::InPlace);
        return addPicture(std::move(chain), data, pictures);
    }
    static std::int32_t addPicture(EffectChain chain, bool data, std::vector<ScenePictureSource>* rows) {
        if (data) {
            chain.readAsData();
        }
        ScenePictureSource picture;
        picture.identity = chain.identity();
        picture.data = data;
        std::vector<ScenePictureSource>& pictures = *rows;
        for (std::size_t row = 0; row < pictures.size(); ++row) {
            if (pictures[row].identity == picture.identity && pictures[row].data == data) {
                return static_cast<std::int32_t>(row);
            }
        }
        picture.chain = std::make_shared<const EffectChain>(std::move(chain));
        pictures.push_back(std::move(picture));
        return static_cast<std::int32_t>(pictures.size() - 1);
    }

    // The program of the Math node at `endpoint` (enabled, valid expression),
    // evaluated with its keyframes at this frame; empty = none.
    std::vector<float> falloffOf(int endpoint) const {
        const EffectInstance* node = nodeOf(stack_, endpoint);
        const EffectDefinition* definition =
            node && node->enabled ? EffectCatalog::instance().find(node->effectId) : nullptr;
        if (!definition) {
            return {};
        }
        const std::optional<MathCurve> curve =
            definition->curve(valuesOf(*node), node->text, nullptr, context_.mathFrame());
        return curve ? curve->program() : std::vector<float>{};
    }

    // The tracker at `endpoint` (enabled, Transform output) or null: the port is
    // open or the tracker bypassed.
    const EffectDefinition* trackerAt(int endpoint, const EffectInstance** node) const {
        *node = nodeOf(stack_, endpoint);
        const EffectDefinition* definition =
            *node && (*node)->enabled ? EffectCatalog::instance().find((*node)->effectId) : nullptr;
        return definition && definition->outputStream() == EffectStream::Transform ? definition : nullptr;
    }

    // Its corners if it follows a plane, at the frame of `context`.
    std::optional<std::array<float, 8>> cornersOf(int endpoint, const EffectContext& context) const {
        const EffectInstance* node = nullptr;
        const EffectDefinition* tracker = trackerAt(endpoint, &node);
        return tracker ? tracker->corners(buildValues(stack_, *node, context)) : std::nullopt;
    }

    void source() {
        if (!currentIsSource_) {
            chain_.append({EffectKernel::Source, {}});
            currentIsSource_ = true;
        }
    }
    void push() { chain_.append({EffectKernel::Push, {}}); }
    void append(EffectPass pass) {
        chain_.append(std::move(pass));
        currentIsSource_ = false;
    }

    const EffectStack& stack_;
    const EffectContext& context_;
    EffectChain chain_;
    bool complete_ = true;
    // The chain starts on Media In: no Source pass is needed until a pass
    // has changed the picture.
    bool currentIsSource_ = true;
    // A tracked camera (Camera 3D Track input) without a solved camera at
    // this frame was compiled (bindCameraTrack): the render shows nothing.
    mutable bool trackGap_ = false;
    // Compiling for the 3D view (renderRecipe): gaps hold instead of
    // emptying the scene.
    bool viewing_ = false;
    // Only where things are counts (placesAt, projectors): no pictures.
    bool placesOnly_ = false;
    std::vector<int> active_;
    std::unordered_map<int, int> uses_; // node -> picture inputs it feeds
    using Slots = std::map<std::pair<int, QString>, int>;
    Slots slots_;         // node and layer -> slot its picture is in
    QString layer_;       // what is asked for; empty = the picture itself
    bool routes_ = false; // a node reads layers: one input may be read twice
    bool shifted_ = false; // at another frame than Media In shows
};

} // namespace

int EffectStack::nextNodeId() const {
    int highest = 0;
    for (const EffectInstance& instance : instances_) {
        highest = std::max(highest, instance.nodeId);
    }
    return highest + 1;
}

void EffectStack::assignId(EffectInstance& instance) const {
    if (instance.nodeId <= 0 || indexOfNode(instance.nodeId) >= 0) {
        instance.nodeId = nextNodeId();
    }
}

int EffectStack::indexOfNode(int nodeId) const {
    nodeId = nodeOfEndpoint(nodeId);
    if (nodeId <= 0) {
        return -1;
    }
    for (int index = 0; index < size(); ++index) {
        if (instances_[static_cast<std::size_t>(index)].nodeId == nodeId) {
            return index;
        }
    }
    return -1;
}

void EffectStack::linkAtEnd(EffectInstance& instance) {
    // A broken graph is mended: the new node hangs off Media In.
    instance.input = output_ == Unconnected ? MediaIn : output_;
    output_ = instance.nodeId;
}

EffectInstance EffectStack::instanceOf(const QString& effectId) {
    EffectInstance instance;
    if (const EffectDefinition* definition = EffectCatalog::instance().find(effectId)) {
        instance.effectId = effectId;
        instance.values = definition->defaultValues();
        instance.text = definition->defaultText();
    }
    return instance;
}

bool EffectStack::append(const QString& effectId) {
    EffectInstance instance = instanceOf(effectId);
    if (instance.effectId.isEmpty()) {
        return false;
    }
    append(std::move(instance));
    return true;
}

void EffectStack::append(EffectInstance instance) {
    const EffectDefinition* definition = EffectCatalog::instance().find(instance.effectId);
    if (instance.container != 0 || (definition && definition->simulationOp())) {
        addUnconnected(std::move(instance)); // never on the picture path
        return;
    }
    assignId(instance);
    linkAtEnd(instance);
    instances_.push_back(std::move(instance));
}

void EffectStack::insert(int index, EffectInstance instance) {
    index = std::clamp(index, 0, size());
    const EffectDefinition* definition = EffectCatalog::instance().find(instance.effectId);
    if (instance.container != 0 || (definition && definition->simulationOp())) {
        addUnconnected(std::move(instance)); // never on the picture path
        return;
    }
    assignId(instance);
    if (definition && isDataStream(definition->outputStream())) {
        // A data node (tracker, curve) never goes into the picture path: a
        // tracker taps the picture at this point (its Source), nothing else.
        const bool picture = definition->port(EffectPorts::Main).has_value();
        const int at = index < size() && isRendered(index) ? instances_[static_cast<std::size_t>(index)].input
                                                           : (output_ == Unconnected ? MediaIn : output_);
        instance.input = picture ? at : Unconnected;
        instances_.insert(instances_.begin() + index, std::move(instance));
        return;
    }
    if (definition && definition->port(EffectPorts::Main) && !hasPictureInput(definition)) {
        addUnconnected(std::move(instance)); // takes a scene, not the picture of the path
        std::rotate(instances_.begin() + index, instances_.end() - 1, instances_.end());
        return;
    }
    if (index < size() && isRendered(index)) {
        EffectInstance& successor = instances_[static_cast<std::size_t>(index)];
        instance.input = successor.input;
        successor.input = instance.nodeId;
    } else if (isConnected() || isEmpty()) {
        linkAtEnd(instance);
    } else {
        instance.input = Unconnected;
    }
    instances_.insert(instances_.begin() + index, std::move(instance));
}

int EffectStack::addUnconnected(EffectInstance instance) {
    assignId(instance);
    instance.disconnectAll();
    const int id = instance.nodeId;
    instances_.push_back(std::move(instance));
    const int index = size() - 1;
    if (SimulationGraph::opOf(*this, id) == SimulationOp::Subnet || SubnetGraph::isContainer(*this, id)) {
        fillContainer(id);
    }
    return index;
}

void EffectStack::fillContainer(int nodeId) {
    const bool vfx = SubnetGraph::isContainer(*this, nodeId);
    std::vector<EffectInstance> contents = vfx ? SubnetGraph::contentsOfNew(nodeId) : SimulationGraph::contentsOfNew(nodeId);
    for (EffectInstance& node : contents) {
        assignId(node);
        if (node.effectId == SubnetGraph::OutputId) {
            node.input = instances_.back().nodeId; // straight through
        }
        const std::optional<SimulationOp> op = SimulationGraph::opOf(*this, instances_.back().nodeId);
        if (node.effectId == QLatin1String("simulation.output") && op == SimulationOp::Emitter) {
            node.input = instances_.back().nodeId;
        }
        instances_.push_back(std::move(node));
    }
}

bool EffectStack::hasContainers() const {
    return std::any_of(instances_.begin(), instances_.end(), [](const EffectInstance& node) { return SubnetGraph::isContainer(node); });
}

int EffectStack::sourceThrough(int endpoint) const {
    const EffectInstance* node = nodeOf(*this, endpoint);
    if (!node) {
        return Unconnected;
    }
    const int port = SubnetGraph::portOf(outputOfEndpoint(endpoint));
    if (node->effectId == SubnetGraph::InputId) {
        const EffectInstance* container = nodeOf(*this, node->container);
        return container ? container->inputAt(port) : Unconnected;
    }
    const int output = SubnetGraph::boundaryOf(*this, node->nodeId, SubnetGraph::OutputId);
    return output < 0 ? Unconnected : instances_[static_cast<std::size_t>(output)].inputAt(port);
}

int EffectStack::sourceBehind(int endpoint) const {
    for (int step = 0; step <= 2 * size(); ++step) {
        const EffectInstance* node = nodeOf(*this, endpoint);
        if (!node || (!SubnetGraph::isContainer(*node) && node->effectId != SubnetGraph::InputId)) {
            return endpoint;
        }
        endpoint = sourceThrough(endpoint);
    }
    return Unconnected; // a loop in a damaged file
}

EffectStack EffectStack::flattened(const EffectContext* context) const {
    if (!hasContainers()) {
        return *this;
    }
    std::unordered_map<int, int> baked; // output of a container -> the node with its pictures
    // Where a wire from `endpoint` really begins.
    const auto resolved = [&](int endpoint) {
        for (int step = 0; step <= 2 * size(); ++step) {
            const EffectInstance* node = nodeOf(*this, endpoint);
            if (!node || (!SubnetGraph::isContainer(*node) && node->effectId != SubnetGraph::InputId)) {
                return endpoint;
            }
            if (const auto known = baked.find(endpoint); known != baked.end()) {
                return known->second;
            }
            if (SubnetGraph::isContainer(*node) && !node->enabled) { // its picture goes past it
                const EffectStream stream = streamOf(endpoint);
                if (stream != EffectStream::Image && stream != EffectStream::Mask) {
                    return static_cast<int>(Unconnected);
                }
                if (node->input == Unconnected) {
                    return node->nodeId; // a generator that is switched off
                }
                endpoint = node->input;
            } else {
                endpoint = sourceThrough(endpoint);
            }
        }
        return static_cast<int>(Unconnected);
    };
    const auto rewired = [&] {
        EffectStack flat = *this;
        for (EffectInstance& node : flat.instances_) {
            for (int port = node.portCount() - 1; port >= 0; --port) {
                node.setInputAt(port, resolved(node.inputAt(port)));
            }
            if (SubnetGraph::isContainer(*this, node.container)) {
                node.container = 0;
            }
            if (SubnetGraph::isContainer(node) || SubnetGraph::isBoundary(node)) {
                if (node.effectId != SubnetGraph::OutputId) { // whoever asks finds there what it puts out
                    node.disconnectAll();
                }
                node.effectId = QStringLiteral("composite.background");
                node.values.clear();
                node.text.clear();
                node.enabled = false;
            }
        }
        flat.output_ = resolved(output_);
        return flat;
    };
    EffectStack flat = rewired();
    const ContainerBakes* const store = ContainerBakes::current();
    if (!context || !store) {
        return flat;
    }
    std::vector<EffectInstance> pictures;
    int next = nextNodeId();
    for (const EffectInstance& node : instances_) {
        if (!SubnetGraph::isContainer(node) || !node.enabled) {
            continue;
        }
        const ContainerBake bake = SubnetGraph::bakeOf(node, SubnetGraph::identityOf(*this, flat, node.nodeId, *context), *store);
        for (const ContainerBake::Pictures& output : bake.pictures) {
            const int endpoint = endpointOf(node.nodeId, output.slot);
            EffectInstance shown;
            shown.nodeId = next;
            if (output.deep) {
                if (!bake.shows(context->sourceFrame)) {
                    continue;
                }
                shown = instanceOf(QStringLiteral("deep.read"));
                shown.nodeId = next;
                shown.text = store->pictureAddress(bake, output.slot, context->rate);
            } else {
                shown.effectId = SubnetGraph::BakedId;
                shown.media = store->pictureAddress(bake, output.slot, context->rate);
                shown.values = {static_cast<float>(bake.first), static_cast<float>(bake.first + bake.last)};
                shown.text = output.layers.join(QLatin1Char('\n'));
                shown.input = sourceThrough(endpoint); // the frames it has not
            }
            baked.emplace(endpoint, next++);
            pictures.push_back(std::move(shown));
        }
    }
    if (pictures.empty()) {
        return flat;
    }
    flat = rewired();
    for (EffectInstance& node : pictures) {
        node.input = resolved(node.input);
        flat.instances_.push_back(std::move(node));
    }
    return flat;
}

std::uint64_t EffectStack::containerIdentity(int nodeId, const EffectContext& context) const {
    return SubnetGraph::isContainer(*this, nodeId) ? SubnetGraph::identityOf(*this, flattened(), nodeOfEndpoint(nodeId), context) : 0;
}

namespace {

// What a port made for the wire from `source` is called.
QString nameOfSource(const EffectStack& stack, int source) {
    const EffectInstance* node = nodeOf(stack, source);
    if (!node) {
        return QCoreApplication::translate("Effects", "Media In");
    }
    for (const EffectStack::Output& output : stack.outputsOf(EffectStack::nodeOfEndpoint(source))) {
        if (output.endpoint == source && !output.label.isEmpty()) {
            return output.label;
        }
    }
    const EffectDefinition* definition = EffectCatalog::instance().find(node->effectId);
    return !node->media.isEmpty() ? MediaAddress::displayName(node->media) : definition ? definition->name() : node->effectId;
}

} // namespace

int EffectStack::settledOutput(int source, int target, int port) {
    const int index = indexOfNode(source);
    if (index < 0 || outputOfEndpoint(source) != SubnetGraph::AddSlot || instances_[static_cast<std::size_t>(index)].effectId != SubnetGraph::InputId) {
        return source;
    }
    const std::vector<EffectPort> ports = portsOf(target);
    const auto taken = std::find_if(ports.begin(), ports.end(), [port](const EffectPort& p) { return p.index == port; });
    EffectInstance& input = instances_[static_cast<std::size_t>(index)];
    std::vector<SubnetGraph::Port> own = SubnetGraph::portsOf(input);
    const int slot = SubnetGraph::declare(&own, taken->stream, taken->accepts, taken->label);
    input.text = SubnetGraph::textOf(own);
    return slot < 0 ? Unconnected : endpointOf(input.nodeId, slot);
}

int EffectStack::settledPort(int source, int target, int port) {
    if (port != SubnetGraph::AddPort) {
        return port;
    }
    const EffectStream stream = source == MediaIn ? EffectStream::Image : streamOf(source);
    const std::optional<SceneOp> op = sceneOpOf(*this, sourceBehind(source));
    const int boundary = SubnetGraph::isContainer(*this, target) ? SubnetGraph::boundaryOf(*this, target, SubnetGraph::InputId) : indexOfNode(target);
    if (boundary < 0) {
        return -1;
    }
    const QString name = nameOfSource(*this, source);
    EffectInstance& node = instances_[static_cast<std::size_t>(boundary)];
    std::vector<SubnetGraph::Port> own = SubnetGraph::portsOf(node);
    const int slot = SubnetGraph::declare(&own, stream, op && isSceneManager(*op) ? op : std::nullopt, name);
    node.text = SubnetGraph::textOf(own);
    return slot < 0 ? -1 : SubnetGraph::portOf(slot);
}

void EffectStack::prunePorts(int nodeId) {
    const auto feeds = [this](int endpoint) {
        return output_ == endpoint || std::any_of(instances_.begin(), instances_.end(), [endpoint](const EffectInstance& node) {
                   for (int port = 0; port < node.portCount(); ++port) {
                       if (node.inputAt(port) == endpoint) {
                           return true;
                       }
                   }
                   return false;
               });
    };
    const int container = indexOfNode(nodeId);
    if (container < 0) {
        return;
    }
    for (const QString& id : {SubnetGraph::InputId, SubnetGraph::OutputId}) {
        const int index = SubnetGraph::boundaryOf(*this, nodeId, id);
        if (index < 0) {
            continue;
        }
        EffectInstance& boundary = instances_[static_cast<std::size_t>(index)];
        const bool input = id == SubnetGraph::InputId;
        const EffectInstance& fed = input ? instances_[static_cast<std::size_t>(container)] : boundary;
        const int feeding = input ? boundary.nodeId : nodeId;
        std::vector<SubnetGraph::Port> ports = SubnetGraph::portsOf(boundary);
        ports.erase(std::remove_if(ports.begin(), ports.end(), [&](const SubnetGraph::Port& port) {
            return fed.inputAt(SubnetGraph::portOf(port.slot)) == Unconnected && !feeds(endpointOf(feeding, port.slot));
        }), ports.end());
        boundary.text = SubnetGraph::textOf(ports);
    }
}

int EffectStack::group(const std::vector<int>& nodeIds) {
    std::unordered_set<int> members;
    int parent = -1;
    for (const int id : nodeIds) {
        const EffectInstance* node = id > 0 ? nodeOf(*this, id) : nullptr;
        if (!node || SubnetGraph::isBoundary(*node)) {
            continue; // the pools and the ends of a container stay where they are
        }
        if (parent >= 0 && node->container != parent) {
            return -1;
        }
        parent = node->container;
        members.insert(node->nodeId);
    }
    if (members.empty() || SimulationGraph::opOf(*this, parent) == SimulationOp::Subnet) {
        return -1;
    }
    const auto isMember = [&members](int endpoint) { return endpoint > 0 && members.count(nodeOfEndpoint(endpoint)) > 0; };
    // What stands between two of them would lie in a loop with the container.
    const std::vector<EffectInstance> before = instances_;
    for (const EffectInstance& node : before) {
        for (int port = 0; port < node.portCount() && isMember(node.nodeId); ++port) {
            const int source = node.inputAt(port);
            if (source > 0 && !isMember(source) && std::any_of(members.begin(), members.end(), [&](int member) { return reaches(source, member); })) {
                return -1;
            }
        }
    }

    // The picture on the way to Media Out first: it is the one a bypass lets through.
    std::vector<int> outputs;
    const auto leaves = [&](int source) {
        if (isMember(source) && std::find(outputs.begin(), outputs.end(), source) == outputs.end()) {
            outputs.push_back(source);
        }
    };
    leaves(output_);
    for (const int port : {EffectPorts::Main, -1}) {
        for (const EffectInstance& node : before) {
            for (int each = 0; each < node.portCount() && !isMember(node.nodeId); ++each) {
                if (port < 0 || each == port) {
                    leaves(node.inputAt(each));
                }
            }
        }
    }
    std::vector<int> inputs;
    const auto enters = [&](int source) {
        if (source != Unconnected && !isMember(source) && std::find(inputs.begin(), inputs.end(), source) == inputs.end()) {
            inputs.push_back(source);
        }
    };
    if (!outputs.empty()) {
        int source = outputs.front();
        for (std::size_t step = 0; step <= members.size() && isMember(source); ++step) {
            source = nodeOf(*this, source)->input;
        }
        enters(source);
    }
    for (const EffectInstance& node : before) {
        for (int port = 0; port < node.portCount() && isMember(node.nodeId); ++port) {
            enters(node.inputAt(port));
        }
    }

    EffectInstance container = instanceOf(SubnetGraph::ContainerId);
    container.container = parent;
    container.disconnectAll();
    double x = 0.0;
    double y = 0.0;
    container.placed = true;
    for (const EffectInstance& node : before) {
        if (isMember(node.nodeId)) {
            x += static_cast<double>(node.x) / static_cast<double>(members.size());
            y += static_cast<double>(node.y) / static_cast<double>(members.size());
            container.placed = container.placed && node.placed;
        }
    }
    container.x = static_cast<float>(x);
    container.y = static_cast<float>(y);
    assignId(container);
    EffectInstance input = instanceOf(SubnetGraph::InputId);
    EffectInstance output = instanceOf(SubnetGraph::OutputId);
    input.container = output.container = container.nodeId;
    input.nodeId = container.nodeId + 1;
    output.nodeId = container.nodeId + 2;
    input.disconnectAll();
    output.disconnectAll();

    std::unordered_map<int, int> entering;
    std::unordered_map<int, int> leaving;
    const auto declare = [this](std::vector<SubnetGraph::Port>* ports, int source) {
        const std::optional<SceneOp> op = sceneOpOf(*this, sourceBehind(source));
        return SubnetGraph::declare(ports, source == MediaIn ? EffectStream::Image : streamOf(source), op && isSceneManager(*op) ? op : std::nullopt,
                                    nameOfSource(*this, source));
    };
    std::vector<SubnetGraph::Port> ports;
    for (const int source : inputs) {
        const int slot = declare(&ports, source);
        if (slot < 0) {
            return -1;
        }
        container.setInputAt(SubnetGraph::portOf(slot), source);
        entering.emplace(source, endpointOf(input.nodeId, slot));
    }
    input.text = SubnetGraph::textOf(ports);
    ports.clear();
    for (const int source : outputs) {
        const int slot = declare(&ports, source);
        if (slot < 0) {
            return -1;
        }
        output.setInputAt(SubnetGraph::portOf(slot), source);
        leaving.emplace(source, endpointOf(container.nodeId, slot));
    }
    output.text = SubnetGraph::textOf(ports);

    for (EffectInstance& node : instances_) {
        const bool inside = isMember(node.nodeId);
        const std::unordered_map<int, int>& crossing = inside ? entering : leaving;
        for (int port = node.portCount() - 1; port >= 0; --port) {
            if (const auto found = crossing.find(node.inputAt(port)); found != crossing.end()) {
                node.setInputAt(port, found->second);
            }
        }
        if (inside) {
            node.container = container.nodeId;
        }
    }
    if (const auto found = leaving.find(output_); found != leaving.end()) {
        output_ = found->second;
    }
    instances_.push_back(std::move(container));
    instances_.push_back(std::move(input));
    instances_.push_back(std::move(output));
    return size() - 3;
}

bool EffectStack::ungroup(int index) {
    if (index < 0 || index >= size() || !SubnetGraph::isContainer(instances_[static_cast<std::size_t>(index)])) {
        return false;
    }
    const EffectInstance container = instances_[static_cast<std::size_t>(index)];
    const int input = SubnetGraph::boundaryOf(*this, container.nodeId, SubnetGraph::InputId);
    const int inputId = input < 0 ? 0 : instances_[static_cast<std::size_t>(input)].nodeId;
    const auto beyond = [&](int source) {
        for (int step = 0; step <= size() && source > 0 && (nodeOfEndpoint(source) == container.nodeId || nodeOfEndpoint(source) == inputId); ++step) {
            source = sourceThrough(source);
        }
        return source;
    };
    std::vector<EffectInstance> nodes = instances_;
    double x = 0.0;
    double y = 0.0;
    int inside = 0;
    for (const EffectInstance& node : nodes) {
        if (node.container == container.nodeId && !SubnetGraph::isBoundary(node)) {
            x += static_cast<double>(node.x);
            y += static_cast<double>(node.y);
            ++inside;
        }
    }
    for (EffectInstance& node : nodes) {
        for (int port = node.portCount() - 1; port >= 0; --port) {
            node.setInputAt(port, beyond(node.inputAt(port)));
        }
        if (node.container == container.nodeId && !SubnetGraph::isBoundary(node)) {
            node.container = container.container;
            node.x += container.x - static_cast<float>(x / inside); // round the place of the container
            node.y += container.y - static_cast<float>(y / inside);
            node.placed = node.placed && container.placed;
        }
    }
    const int shown = beyond(output_);
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [&](const EffectInstance& node) {
        return node.nodeId == container.nodeId || node.container == container.nodeId;
    }), nodes.end());
    instances_ = std::move(nodes);
    output_ = shown;
    return true;
}

std::vector<int> EffectStack::nodesIn(int container) const {
    std::vector<int> nodes;
    for (int index = 0; index < size(); ++index) {
        if (instances_[static_cast<std::size_t>(index)].container == nodeOfEndpoint(container)) {
            nodes.push_back(index);
        }
    }
    return nodes;
}

std::vector<EffectStack::Output> EffectStack::outputsOf(int nodeId) const {
    const std::optional<SimulationOp> op = SimulationGraph::opOf(*this, nodeId);
    const EffectInstance* const boundary = nodeOf(*this, nodeId);
    if (op == SimulationOp::Output || (boundary && boundary->effectId == SubnetGraph::OutputId)) {
        return {}; // its wires end here
    }
    if (boundary && (SubnetGraph::isContainer(*boundary) || boundary->effectId == SubnetGraph::InputId)) {
        const bool inside = !SubnetGraph::isContainer(*boundary);
        std::vector<Output> outputs;
        for (const SubnetGraph::Port& port : inside ? SubnetGraph::portsOf(*boundary) : SubnetGraph::outputsOf(*this, nodeId)) {
            outputs.push_back({endpointOf(boundary->nodeId, port.slot), port.name, port.stream});
        }
        if (inside) {
            outputs.push_back({endpointOf(boundary->nodeId, SubnetGraph::AddSlot), QStringLiteral("+"), EffectStream::Image});
        }
        return outputs;
    }
    if (op != SimulationOp::Subnet) {
        return {{nodeId, QString(), streamOf(nodeId)}};
    }
    std::vector<Output> outputs;
    for (const SimulationGraph::Output& output : SimulationGraph::outputsOf(*this, nodeId)) {
        outputs.push_back({endpointOf(nodeOfEndpoint(nodeId), static_cast<int>(output.output)), output.label, output.stream});
    }
    return outputs;
}

std::shared_ptr<const SceneRecipe> EffectStack::simulationOf(int nodeId, const EffectContext& context, std::size_t* node) const {
    if (SimulationGraph::opOf(*this, nodeId) != SimulationOp::Subnet) {
        return nullptr;
    }
    *node = 0;
    if (hasContainers()) {
        return flattened().simulationOf(nodeId, context, node);
    }
    return GraphCompiler(*this, context, false).simulationAlone(*nodeOf(*this, nodeId));
}

bool EffectStack::sameGraph(int source, int target) const {
    const EffectInstance* from = nodeOf(*this, source);
    const EffectInstance* to = nodeOf(*this, target);
    return !from || !to || from->container == to->container;
}

void EffectStack::appendGraph(const EffectStack& other) {
    const int before = output_ == Unconnected ? MediaIn : output_;
    const std::size_t first = instances_.size();
    const int last = addNodes(other);
    for (std::size_t i = 0; i < other.instances_.size(); ++i) {
        for (int port = 0; port < other.instances_[i].portCount(); ++port) {
            if (other.instances_[i].inputAt(port) == MediaIn) {
                instances_[first + i].setInputAt(port, before);
            }
        }
    }
    if (last >= 0) {
        output_ = endpointOf(instances_[static_cast<std::size_t>(last)].nodeId, outputOfEndpoint(other.output_));
    }
}

int EffectStack::addNodes(const EffectStack& other) {
    std::unordered_map<int, int> ids; // there -> here
    const std::size_t first = instances_.size();
    int parts = 0;
    for (const EffectInstance& instance : instances_) {
        parts = std::max(parts, instance.part);
    }
    for (EffectInstance instance : other.instances_) {
        const int id = instance.nodeId;
        instance.nodeId = 0;
        instance.part += instance.part > 0 ? parts : 0;
        assignId(instance);
        ids.emplace(id, instance.nodeId);
        instances_.push_back(std::move(instance));
    }
    const auto here = [&ids](int source) {
        if (source == MediaIn) {
            return MediaIn;
        }
        const auto found = ids.find(nodeOfEndpoint(source));
        return found == ids.end() ? Unconnected : endpointOf(found->second, outputOfEndpoint(source));
    };
    for (std::size_t i = first; i < instances_.size(); ++i) {
        for (int port = 0; port < instances_[i].portCount(); ++port) {
            instances_[i].setInputAt(port, here(instances_[i].inputAt(port)));
        }
        instances_[i].container = std::max(here(instances_[i].container), 0);
        ParameterLinks links;
        for (ParameterLink link : instances_[i].links.all()) {
            link.node = std::max(here(link.node), 0);
            links.set(link);
        }
        instances_[i].links = std::move(links);
    }
    return indexOfNode(here(other.output_));
}

namespace {

// Forces, colliders, sources and bodies: without one, what it got goes on.
bool isSimulationStep(const EffectStack& stack, int nodeId) {
    const std::optional<SimulationOp> op = SimulationGraph::opOf(stack, nodeId);
    return op == SimulationOp::Force || op == SimulationOp::Collision || op == SimulationOp::Merge || op == SimulationOp::VolumeSource ||
           op == SimulationOp::VolumeMerge || op == SimulationOp::VolumeUpres || op == SimulationOp::Shockwave || op == SimulationOp::VolumeForce ||
           op == SimulationOp::RigidObject || op == SimulationOp::RigidFracture || op == SimulationOp::RigidConstraint || op == SimulationOp::RigidForce ||
           op == SimulationOp::LiquidSource || op == SimulationOp::LiquidForce || op == SimulationOp::LiquidCollision || op == SimulationOp::LiquidSurface ||
           op == SimulationOp::Ocean || op == SimulationOp::Deformable || op == SimulationOp::DeformablePin;
}

} // namespace

bool EffectStack::remove(int index) {
    if (index < 0 || index >= size()) {
        return false;
    }
    const EffectInstance removed = instances_[static_cast<std::size_t>(index)];
    if (SubnetGraph::isBoundary(removed)) {
        return false; // the container cannot be without it
    }
    const bool simulated = SimulationGraph::opOf(*this, removed.nodeId).has_value();
    // A data node (curve, transform) has no picture to pass on.
    const bool data = simulated ? !isSimulationStep(*this, removed.nodeId) : isDataStream(streamOf(removed.nodeId));
    instances_.erase(instances_.begin() + index);
    // What lay in it, containers with theirs: it was wired to nothing outside.
    for (std::vector<int> gone{removed.nodeId}; !gone.empty();) {
        const int container = gone.back();
        gone.pop_back();
        for (const EffectInstance& node : instances_) {
            if (node.container == container) {
                gone.push_back(node.nodeId);
            }
        }
        instances_.erase(std::remove_if(instances_.begin(), instances_.end(),
                                        [container](const EffectInstance& node) { return node.container == container; }),
                         instances_.end());
    }
    // Bridge: consumers of the removed node (any port) take its main input, if
    // they can: the scene a Render 3D took is no picture.
    for (EffectInstance& instance : instances_) {
        for (int port = 0; port < instance.portCount(); ++port) {
            if (nodeOfEndpoint(instance.inputAt(port)) == removed.nodeId) {
                instance.setInputAt(port, !data && canConnect(removed.input, instance.nodeId, port) ? removed.input : Unconnected);
            }
        }
        instance.links.removeNode(removed.nodeId);
    }
    if (nodeOfEndpoint(output_) == removed.nodeId) {
        output_ = !(data && simulated) && canConnect(removed.input, MediaOut, EffectPorts::Main) ? removed.input : Unconnected;
    }
    for (const EffectInstance& node : std::vector<EffectInstance>(instances_)) {
        if (SubnetGraph::isContainer(node)) {
            prunePorts(node.nodeId);
        }
    }
    return true;
}

bool EffectStack::isPlainChain() const {
    bool connected = false;
    const std::vector<int> path = renderPath(&connected);
    if (!connected || static_cast<int>(path.size()) != size()) {
        return false;
    }
    for (int i = 0; i < size(); ++i) {
        const EffectInstance& instance = instances_[static_cast<std::size_t>(i)];
        if (path[static_cast<std::size_t>(i)] != i || instance.second != Unconnected ||
            instance.mask != Unconnected || instance.motion != Unconnected ||
            instance.docks != std::array<int, 3>{Unconnected, Unconnected, Unconnected} || !instance.list.empty()) {
            return false;
        }
    }
    return true;
}

void EffectStack::relinkAsChain() {
    int previous = MediaIn;
    for (EffectInstance& instance : instances_) {
        instance.input = previous;
        previous = instance.nodeId;
    }
    output_ = previous;
}

bool EffectStack::move(int from, int to) {
    if (from < 0 || from >= size() || to < 0 || to >= size() || from == to) {
        return false;
    }
    const bool chain = isPlainChain();
    EffectInstance instance = std::move(instances_[static_cast<std::size_t>(from)]);
    instances_.erase(instances_.begin() + from);
    instances_.insert(instances_.begin() + to, std::move(instance));
    if (chain) {
        relinkAsChain();
    }
    return true;
}

int EffectStack::moveAlongPath(int index, int delta) {
    if (index < 0 || index >= size() || (delta != -1 && delta != 1)) {
        return -1;
    }
    const std::vector<int> path = renderPath();
    const auto found = std::find(path.begin(), path.end(), index);
    if (found == path.end()) {
        return -1;
    }
    const auto position = static_cast<int>(found - path.begin());
    const int neighbourPosition = position + delta;
    if (neighbourPosition < 0 || neighbourPosition >= static_cast<int>(path.size())) {
        return -1;
    }
    const bool chain = isPlainChain();
    // a feeds b on the path; afterwards b feeds a.
    const int aIndex = path[static_cast<std::size_t>(std::min(position, neighbourPosition))];
    const int bIndex = path[static_cast<std::size_t>(std::max(position, neighbourPosition))];
    EffectInstance& a = instances_[static_cast<std::size_t>(aIndex)];
    EffectInstance& b = instances_[static_cast<std::size_t>(bIndex)];
    const int aId = a.nodeId;
    const int bId = b.nodeId;
    const EffectDefinition* first = EffectCatalog::instance().find(a.effectId);
    if (first && !hasPictureInput(first)) {
        return -1; // makes its picture itself: nothing goes before it
    }
    for (int port = 0; port < b.portCount(); ++port) {
        const int source = b.inputAt(port);
        if (port == EffectPorts::Main || source == Unconnected) {
            continue;
        }
        if (nodeOfEndpoint(source) == aId) {
            b.setInputAt(port, a.input); // took the same picture twice
        } else if (reaches(source, aId)) {
            return -1; // what lies between them would feed itself
        }
    }
    // Everything fed by b (on and off the path, any port) is now fed by a.
    for (EffectInstance& instance : instances_) {
        if (instance.nodeId == aId) {
            continue;
        }
        for (int port = 0; port < instance.portCount(); ++port) {
            if (instance.inputAt(port) == bId) {
                instance.setInputAt(port, aId);
            }
        }
    }
    if (output_ == bId) {
        output_ = aId;
    }
    b.input = a.input;
    a.input = bId;
    std::swap(a.x, b.x);
    std::swap(a.y, b.y);
    std::swap(a.placed, b.placed);
    if (chain) {
        std::swap(instances_[static_cast<std::size_t>(aIndex)],
                  instances_[static_cast<std::size_t>(bIndex)]);
        return index == aIndex ? bIndex : aIndex;
    }
    return index;
}

bool EffectStack::setEnabled(int index, bool enabled) {
    if (index < 0 || index >= size()) {
        return false;
    }
    instances_[static_cast<std::size_t>(index)].enabled = enabled;
    return true;
}

bool EffectStack::setValues(int index, std::vector<float> values) {
    if (index < 0 || index >= size()) {
        return false;
    }
    instances_[static_cast<std::size_t>(index)].values = std::move(values);
    return true;
}

bool EffectStack::setText(int index, QString text) {
    if (index < 0 || index >= size()) {
        return false;
    }
    instances_[static_cast<std::size_t>(index)].text = std::move(text);
    return true;
}

bool EffectStack::setFont(int index, QString family) {
    if (index < 0 || index >= size()) {
        return false;
    }
    instances_[static_cast<std::size_t>(index)].font = std::move(family);
    return true;
}

bool EffectStack::setMedia(int index, QString media) {
    if (index < 0 || index >= size()) {
        return false;
    }
    instances_[static_cast<std::size_t>(index)].media = std::move(media);
    return true;
}

bool EffectStack::replaceMedia(const QHash<QString, QString>& names) {
    bool any = false;
    for (EffectInstance& node : instances_) {
        if (const auto found = node.media.isEmpty() ? names.cend() : names.constFind(node.media); found != names.cend()) {
            node.media = *found;
            any = true;
        }
    }
    return any;
}

bool EffectStack::setRoto(int index, std::shared_ptr<const RotoDocument> roto) {
    if (index < 0 || index >= size()) {
        return false;
    }
    instances_[static_cast<std::size_t>(index)].roto = std::move(roto);
    return true;
}

bool EffectStack::appendNode(const EffectInstance& node, EffectContext context, EffectChain* chain) {
    const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
    if (!definition) {
        return false;
    }
    context.text = node.text;
    context.font = node.font;
    context.media = node.media;
    context.roto = node.roto;
    context.grid = node.grid;
    EffectChain attempt = *chain;
    if (!definition->build(buildValues({}, node, context), context, &attempt)) {
        return false;
    }
    *chain = std::move(attempt);
    return true;
}

std::optional<MotionMatrix> EffectStack::motionOf(int nodeId, const EffectContext& context) const {
    if (hasContainers()) {
        return flattened().motionOf(sourceBehind(nodeId), context);
    }
    return GraphCompiler(*this, context).motionOf(nodeId, context);
}

std::optional<MotionMatrix> EffectStack::motionInto(int index, const EffectContext& context) const {
    return index < 0 || index >= size() ? std::nullopt : motionOf(instances_[static_cast<std::size_t>(index)].motion, context);
}

bool EffectStack::setGrid(int index, std::shared_ptr<const WarpGrid> grid) {
    if (index < 0 || index >= size()) {
        return false;
    }
    instances_[static_cast<std::size_t>(index)].grid = std::move(grid);
    return true;
}

float EffectStack::overscan(const EffectContext& context) const {
    float most = 0.0F;
    for (const int index : renderedNodes()) {
        const EffectInstance& node = instances_[static_cast<std::size_t>(index)];
        const EffectDefinition* definition = node.enabled ? EffectCatalog::instance().find(node.effectId) : nullptr;
        if (definition) {
            most = std::max(most, definition->overscan(buildValues(*this, node, context), context));
        }
    }
    return most;
}

bool EffectStack::setLink(int index, const ParameterLink& link) {
    if (index < 0 || index >= size()) {
        return false;
    }
    instances_[static_cast<std::size_t>(index)].completeValues();
    if (link.valueIndex < 0 ||
        link.valueIndex >= static_cast<int>(instances_[static_cast<std::size_t>(index)].values.size())) {
        return false;
    }
    if (link.node > 0) {
        if (streamOf(link.node) != EffectStream::Curve || indexOfNode(link.node) < 0) {
            return false;
        }
        // The Math node must not depend on this one through its own links.
        const int target = instances_[static_cast<std::size_t>(index)].nodeId;
        std::unordered_set<int> visited;
        std::vector<int> pending{link.node};
        while (!pending.empty()) {
            const int current = pending.back();
            pending.pop_back();
            if (current == target) {
                return false;
            }
            const EffectInstance* node = nodeOf(*this, current);
            if (node && visited.insert(current).second) {
                for (const ParameterLink& next : node->links.all()) {
                    pending.push_back(next.node);
                }
            }
        }
    }
    instances_[static_cast<std::size_t>(index)].links.set(link);
    return true;
}

std::vector<float> EffectStack::valuesOf(const EffectInstance& node, const EffectContext& context) const {
    std::vector<int> visiting;
    return linkedValues(*this, node, context, visiting);
}

bool EffectStack::setCameraTrack(int index, std::shared_ptr<const CameraTrackAnalysis> analysis) {
    if (index < 0 || index >= size()) {
        return false;
    }
    instances_[static_cast<std::size_t>(index)].cameraTrack = std::move(analysis);
    return true;
}

bool EffectStack::setBakeHistory(int index, std::shared_ptr<const CameraBakeHistory> history) {
    if (index < 0 || index >= size()) {
        return false;
    }
    instances_[static_cast<std::size_t>(index)].bakeHistory = history && !history->isEmpty() ? std::move(history) : nullptr;
    return true;
}

bool EffectStack::setNodeData(int index, std::vector<float> values, EffectAnimation animation,
                              std::shared_ptr<const MotionTrack> track) {
    if (index < 0 || index >= size()) {
        return false;
    }
    EffectInstance& instance = instances_[static_cast<std::size_t>(index)];
    instance.values = std::move(values);
    instance.animation = std::move(animation);
    instance.track = std::move(track);
    return true;
}

int EffectStack::composite(int nodeId, bool behind) {
    const int index = indexOfNode(nodeId);
    if (index < 0 || streamOf(nodeId) != EffectStream::Image || instances_[static_cast<std::size_t>(index)].container != 0) {
        return -1;
    }
    const int shown = output_ == Unconnected ? MediaIn : output_;
    if (shown == nodeId) {
        return -1; // the node already is the output: nothing to combine
    }
    EffectInstance merge = instanceOf(QStringLiteral("composite.merge"));
    if (merge.effectId.isEmpty()) {
        return -1;
    }
    merge.input = behind ? nodeId : shown;
    merge.second = behind ? shown : nodeId;
    assignId(merge);
    const int mergeId = merge.nodeId;
    instances_.push_back(std::move(merge));
    output_ = mergeId;
    return size() - 1;
}

bool EffectStack::swapInputs(int index) {
    if (index < 0 || index >= size()) {
        return false;
    }
    EffectInstance& node = instances_[static_cast<std::size_t>(index)];
    const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
    const auto main = definition ? definition->port(EffectPorts::Main) : std::nullopt;
    const auto second = definition ? definition->port(EffectPorts::Second) : std::nullopt;
    if (!main || !second || main->stream != EffectStream::Image ||
        second->stream != EffectStream::Image) {
        return false;
    }
    std::swap(node.input, node.second);
    return true;
}

void EffectInstance::completeValues() {
    if (const EffectDefinition* definition = EffectCatalog::instance().find(effectId)) {
        values = definition->completedValues(std::move(values));
    }
}

std::vector<float> EffectInstance::valuesAt(std::int64_t frame) const {
    const EffectDefinition* definition = EffectCatalog::instance().find(effectId);
    return animation.apply(definition ? definition->completedValues(values) : values, frame);
}

KeyedEdit EffectInstance::editValue(int index, float value, std::int64_t frame, bool autoKey) {
    completeValues();
    if (index < 0 || index >= static_cast<int>(values.size())) {
        return KeyedEdit::Rejected;
    }
    if (!animation.isAnimated(index)) {
        values[static_cast<std::size_t>(index)] = value;
        return KeyedEdit::Static;
    }
    if (animation.hasKey(index, frame)) {
        animation.setKey(index, frame, value);
        return KeyedEdit::UpdatedKey;
    }
    if (!autoKey) {
        return KeyedEdit::Rejected;
    }
    animation.setKey(index, frame, value);
    return KeyedEdit::AddedKey;
}

bool EffectInstance::toggleKey(int index, std::int64_t frame) {
    completeValues();
    if (index < 0 || index >= static_cast<int>(values.size())) {
        return false;
    }
    if (animation.hasKey(index, frame)) {
        // The value shown there becomes the static one when the last key goes.
        const float shown = valuesAt(frame)[static_cast<std::size_t>(index)];
        animation.removeKey(index, frame);
        if (!animation.isAnimated(index)) {
            values[static_cast<std::size_t>(index)] = shown;
        }
        return false;
    }
    animation.setKey(index, frame, valuesAt(frame)[static_cast<std::size_t>(index)]);
    return true;
}

KeyedEdit EffectStack::editValue(int index, int valueIndex, float value, std::int64_t frame,
                                 bool autoKey) {
    if (index < 0 || index >= size()) {
        return KeyedEdit::Rejected;
    }
    return instances_[static_cast<std::size_t>(index)].editValue(valueIndex, value, frame, autoKey);
}

bool EffectStack::toggleKey(int index, int valueIndex, std::int64_t frame) {
    if (index < 0 || index >= size()) {
        return false;
    }
    return instances_[static_cast<std::size_t>(index)].toggleKey(valueIndex, frame);
}

EffectStack EffectStack::withKeysMoved(const std::function<std::int64_t(std::int64_t)>& place) const {
    EffectStack copy = *this;
    for (EffectInstance& instance : copy.instances_) {
        instance.animation.moveKeys(place);
        if (instance.grid) {
            instance.grid = std::make_shared<const WarpGrid>(instance.grid->withKeysMoved(place));
        }
        if (instance.roto) {
            instance.roto = std::make_shared<const RotoDocument>(instance.roto->withKeysMoved(place));
        }
    }
    return copy;
}

EffectStack EffectStack::rescaled(const FrameRate& from, const FrameRate& to) const {
    EffectStack copy = *this;
    for (EffectInstance& instance : copy.instances_) {
        instance.animation.rescale(from, to);
        if (instance.grid) {
            instance.grid = std::make_shared<const WarpGrid>(
                instance.grid->withKeysMoved([&](std::int64_t frame) { return from.rescaleFrames(frame, to); }));
        }
        if (instance.roto) {
            instance.roto = std::make_shared<const RotoDocument>(
                instance.roto->withKeysMoved([&](std::int64_t frame) { return from.rescaleFrames(frame, to); }));
        }
        if (instance.track) {
            // Moved onto the new frame grid; measured again by the next analysis.
            MotionTrack track = *instance.track;
            track.rescale(from, to);
            instance.track = std::make_shared<const MotionTrack>(std::move(track));
        }
        // A camera track lives on the old frame grid (features and poses
        // per frame): it is dropped and analysed again, never mapped.
        instance.cameraTrack.reset();
        if (instance.bakeHistory) {
            // The undo keeps its keys on the cameras' (new) frame grid.
            CameraBakeHistory history = *instance.bakeHistory;
            history.rescale(from, to);
            instance.bakeHistory = std::make_shared<const CameraBakeHistory>(std::move(history));
        }
        if (const EffectDefinition* definition = EffectCatalog::instance().find(instance.effectId);
            definition && definition->usesMedia()) {
            // The time offset of a media node is a frame count as well.
            const std::vector<EffectParameter> parameters = definition->parameters();
            int valueIndex = 0;
            for (const EffectParameter& parameter : parameters) {
                if (parameter.id == QLatin1String("offset") &&
                    valueIndex < static_cast<int>(instance.values.size())) {
                    float& offset = instance.values[static_cast<std::size_t>(valueIndex)];
                    offset = static_cast<float>(
                        from.rescaleFrames(static_cast<std::int64_t>(std::lround(offset)), to));
                }
                valueIndex += parameter.floatCount();
            }
        }
    }
    return copy;
}

bool EffectStack::isAnimated() const {
    return std::any_of(instances_.begin(), instances_.end(),
                       [](const EffectInstance& instance) {
                           return !instance.animation.isEmpty() || (instance.grid && instance.grid->isAnimated()) ||
                                  (instance.roto && instance.roto->isAnimated());
                       });
}

bool EffectStack::setPosition(int index, float x, float y) {
    if (index < 0 || index >= size()) {
        return false;
    }
    EffectInstance& instance = instances_[static_cast<std::size_t>(index)];
    instance.x = x;
    instance.y = y;
    instance.placed = true;
    return true;
}

void EffectStack::setMediaInPosition(float x, float y) {
    mediaIn_ = {x, y, true};
}

void EffectStack::setMediaOutPosition(float x, float y) {
    mediaOut_ = {x, y, true};
}

std::vector<EffectPort> EffectStack::portsOf(int target) const {
    if (target == MediaOut) {
        return mainOnly();
    }
    const EffectInstance* node = nodeOf(*this, target);
    if (!node) {
        return {};
    }
    if (SubnetGraph::isContainer(*node) || SubnetGraph::isBoundary(*node)) {
        std::vector<EffectPort> ports;
        if (node->effectId == SubnetGraph::InputId) {
            return ports;
        }
        for (const SubnetGraph::Port& port : SubnetGraph::isContainer(*node) ? SubnetGraph::inputsOf(*this, node->nodeId) : SubnetGraph::portsOf(*node)) {
            EffectPort shown{SubnetGraph::portOf(port.slot), port.name, port.stream, false};
            shown.accepts = port.accepts;
            ports.push_back(std::move(shown));
        }
        ports.push_back({SubnetGraph::AddPort, QStringLiteral("+"), EffectStream::Image, false});
        return ports;
    }
    const EffectDefinition* definition = EffectCatalog::instance().find(node->effectId);
    std::vector<EffectPort> ports = definition ? definition->inputPorts() : mainOnly();
    for (int slot = definition ? definition->inputList().shown : 0, shown = slotsOf(node->nodeId); slot < shown; ++slot) {
        ports.push_back(definition->inputList().at(slot));
    }
    return ports;
}

int EffectStack::slotsOf(int nodeId) const {
    const EffectInstance* node = nodeOf(*this, nodeId);
    const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
    if (!definition || definition->inputList().most == 0 || SubnetGraph::isContainer(*node) || SubnetGraph::isBoundary(*node)) {
        return 0;
    }
    const EffectDefinition::InputList& list = definition->inputList();
    int used = node->portCount();
    while (used > 0 && node->inputAt(used - 1) == Unconnected) {
        --used;
    }
    // Behind ports with a meaning the list begins once the one before it is fed.
    const bool begun = list.first == 0 || node->second != Unconnected || !definition->hasPort(EffectPorts::Second);
    return std::clamp(std::max(0, used - list.first) + (begun ? 1 : 0), list.shown, list.most);
}

EffectStream EffectStack::streamOf(int endpoint) const {
    if (SimulationGraph::opOf(*this, endpoint) == SimulationOp::Subnet) {
        const int output = std::min(outputOfEndpoint(endpoint), SimulationOutputCount - 1);
        return SimulationGraph::outputInfo(static_cast<SimulationOutput>(output)).stream;
    }
    const EffectInstance* node = nodeOf(*this, endpoint);
    if (node && (SubnetGraph::isContainer(*node) || SubnetGraph::isBoundary(*node))) {
        for (const SubnetGraph::Port& port : SubnetGraph::isContainer(*node) ? SubnetGraph::outputsOf(*this, node->nodeId) : SubnetGraph::portsOf(*node)) {
            if (port.slot == outputOfEndpoint(endpoint)) {
                return port.stream;
            }
        }
        return EffectStream::Image;
    }
    const EffectDefinition* definition =
        node ? EffectCatalog::instance().find(node->effectId) : nullptr;
    return definition ? definition->outputStream() : EffectStream::Image;
}

int EffectStack::sourceOf(int target, int port) const {
    if (target == MediaOut) {
        return port == EffectPorts::Main ? output_ : Unconnected;
    }
    const EffectInstance* node = nodeOf(*this, target);
    return node ? node->inputAt(port) : Unconnected;
}

bool EffectStack::reaches(int start, int node) const {
    std::unordered_set<int> visited;
    std::vector<int> pending{start};
    while (!pending.empty()) {
        const int current = nodeOfEndpoint(pending.back());
        pending.pop_back();
        if (current <= 0 || !visited.insert(current).second) {
            continue;
        }
        if (current == nodeOfEndpoint(node)) {
            return true;
        }
        const EffectInstance* instance = nodeOf(*this, current);
        if (!instance) {
            continue;
        }
        const std::vector<EffectPort> ports = portsOf(current);
        for (int port = 0; port < instance->portCount(); ++port) {
            if (std::none_of(ports.begin(), ports.end(), [port](const EffectPort& known) { return known.index == port && known.delayed; })) {
                pending.push_back(instance->inputAt(port));
            }
        }
    }
    return false;
}

bool EffectStack::canConnect(int source, int target, int port) const {
    if (source != MediaIn && indexOfNode(source) < 0) {
        return false;
    }
    if (!sameGraph(source, target)) {
        return false;
    }
    const EffectInstance* const from = nodeOf(*this, source);
    if (from && (SimulationGraph::opOf(*this, source) || SubnetGraph::isContainer(*from) || SubnetGraph::isBoundary(*from))) {
        const std::vector<Output> outputs = outputsOf(nodeOfEndpoint(source));
        if (std::none_of(outputs.begin(), outputs.end(), [source](const Output& output) { return output.endpoint == source; })) {
            return false; // it has no such output now
        }
    }
    const std::vector<EffectPort> ports = portsOf(target);
    const auto found = std::find_if(ports.begin(), ports.end(),
                                    [port](const EffectPort& candidate) { return candidate.index == port; });
    if (found == ports.end()) {
        return false;
    }
    // Pictures and data (curves, transforms) never mix, and data streams only
    // go into ports of their own kind (images and masks do mix: a mask is a
    // picture).
    const EffectStream sourceStream = source == MediaIn ? EffectStream::Image : streamOf(source);
    // A "+" takes the kind of the other end; two of them have none.
    const bool addsPort = port == SubnetGraph::AddPort;
    const bool addsOutput = from && from->effectId == SubnetGraph::InputId && outputOfEndpoint(source) == SubnetGraph::AddSlot;
    if (addsPort && addsOutput) {
        return false;
    }
    if (addsOutput) {
        return !found->delayed && nodeOfEndpoint(source) != target;
    }
    if (!addsPort && (isDataStream(sourceStream) || isDataStream(found->stream))) {
        if (sourceStream != found->stream) {
            return false;
        }
    }
    // Typed Scene ports: a dock takes only its manager, a manager slot only
    // its generator; managers go nowhere but into their dock.
    const std::optional<SceneOp> sourceOp = sceneOpOf(*this, sourceBehind(source));
    if (!addsPort && ((found->accepts && sourceOp != found->accepts) ||
        (sourceOp && isSceneManager(*sourceOp) && found->accepts != sourceOp))) {
        return false;
    }
    if (target == MediaOut) {
        return true;
    }
    if (nodeOfEndpoint(source) == target) {
        return false;
    }
    // A cycle would form if the target already feeds the source.
    return found->delayed || !reaches(source, target);
}

int EffectStack::bestPort(int source, int target) const {
    const std::vector<EffectPort> ports = portsOf(target);
    const EffectStream stream = source == MediaIn ? EffectStream::Image : streamOf(source);
    const auto usable = [&](const EffectPort& port) { return canConnect(source, target, port.index); };
    const auto open = [&](const EffectPort& port) {
        return sourceOf(target, port.index) == Unconnected;
    };
    // 1. A free port of the same stream (main first: ports are ordered).
    for (const EffectPort& port : ports) {
        if (port.stream == stream && open(port) && usable(port)) {
            return port.index;
        }
    }
    // 2. A mask replaces the mask; an image goes into a free image port of
    //    another kind of use, else replaces the main input.
    for (const EffectPort& port : ports) {
        if (port.stream == stream && usable(port)) {
            return port.index;
        }
    }
    for (const EffectPort& port : ports) {
        if (open(port) && usable(port)) {
            return port.index;
        }
    }
    for (const EffectPort& port : ports) {
        if (usable(port)) {
            return port.index;
        }
    }
    return -1;
}

bool EffectStack::connect(int source, int target, int port) {
    if (!canConnect(source, target, port)) {
        return false;
    }
    source = settledOutput(source, target, port);
    port = settledPort(source, target, port);
    if (source == Unconnected || port < 0) {
        return false; // no room for another port
    }
    if (target == MediaOut) {
        output_ = source;
    } else {
        instances_[static_cast<std::size_t>(indexOfNode(target))].setInputAt(port, source);
    }
    return true;
}

bool EffectStack::disconnect(int target, int port) {
    if (target == MediaOut) {
        if (port != EffectPorts::Main || output_ == Unconnected) {
            return false;
        }
        output_ = Unconnected;
        return true;
    }
    const int index = indexOfNode(target);
    if (index < 0 || instances_[static_cast<std::size_t>(index)].inputAt(port) == Unconnected) {
        return false;
    }
    const int source = instances_[static_cast<std::size_t>(index)].inputAt(port);
    instances_[static_cast<std::size_t>(index)].setInputAt(port, Unconnected);
    const EffectInstance node = instances_[static_cast<std::size_t>(index)];
    if (SubnetGraph::isContainer(node)) {
        prunePorts(node.nodeId);
    } else if (const EffectInstance* from = nodeOf(*this, source); SubnetGraph::isBoundary(node) || (from && SubnetGraph::isBoundary(*from))) {
        prunePorts(node.container);
    }
    return true;
}

std::vector<int> EffectStack::renderPath(bool* connected) const {
    std::vector<int> path;
    std::unordered_set<int> visited;
    int current = output_;
    while (current != MediaIn) {
        const int index = indexOfNode(current);
        if (index < 0 || !visited.insert(current).second) {
            break; // unconnected, dangling or a cycle (corrupt file)
        }
        path.push_back(index);
        const EffectInstance& node = instances_[static_cast<std::size_t>(index)];
        const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
        if (definition && !hasPictureInput(definition)) {
            break; // a generator starts the path
        }
        current = node.input;
    }
    std::reverse(path.begin(), path.end());
    if (connected) {
        *connected = isConnected();
    }
    return path;
}

bool EffectStack::isConnected() const {
    if (hasContainers()) {
        return flattened().isConnected();
    }
    return output_ != Unconnected && isValid(*this, output_);
}

std::vector<int> EffectStack::renderedNodes() const {
    std::vector<int> rendered;
    if (hasContainers()) {
        rendered = flattened().renderedNodes();
        // A container is rendered with anything in it, its two ends with it.
        std::unordered_set<int> live;
        for (const int index : rendered) {
            for (int inside = instances_[static_cast<std::size_t>(index)].container; inside != 0;) {
                live.insert(inside);
                const EffectInstance* container = nodeOf(*this, inside);
                inside = container ? container->container : 0;
            }
        }
        // And one a wire goes straight through.
        std::unordered_set<int> visited;
        std::vector<int> pending{output_};
        for (const int index : rendered) {
            const EffectInstance& node = instances_[static_cast<std::size_t>(index)];
            for (int port = 0; port < node.portCount(); ++port) {
                pending.push_back(node.inputAt(port));
            }
        }
        while (!pending.empty()) {
            const int endpoint = pending.back();
            pending.pop_back();
            if (endpoint <= 0 || !visited.insert(endpoint).second) {
                continue;
            }
            const EffectInstance* node = nodeOf(*this, endpoint);
            if (node && (SubnetGraph::isContainer(*node) || node->effectId == SubnetGraph::InputId)) {
                live.insert(SubnetGraph::isContainer(*node) ? node->nodeId : node->container);
                pending.push_back(sourceThrough(endpoint));
            }
        }
        for (int index = 0; index < size(); ++index) {
            const EffectInstance& node = instances_[static_cast<std::size_t>(index)];
            if (live.count(SubnetGraph::isBoundary(node) ? node.container : SubnetGraph::isContainer(node) ? node.nodeId : 0) > 0) {
                rendered.push_back(index);
            }
        }
        std::sort(rendered.begin(), rendered.end());
        rendered.erase(std::unique(rendered.begin(), rendered.end()), rendered.end());
        return rendered;
    }
    if (!isConnected()) {
        return rendered;
    }
    std::unordered_set<int> visited;
    std::vector<int> pending{output_};
    while (!pending.empty()) {
        const int endpoint = pending.back();
        pending.pop_back();
        const int index = indexOfNode(endpoint);
        if (index < 0 || !visited.insert(nodeOfEndpoint(endpoint)).second) {
            continue;
        }
        rendered.push_back(index);
        const EffectInstance& node = instances_[static_cast<std::size_t>(index)];
        if (SimulationGraph::opOf(*this, endpoint) == SimulationOp::Subnet) {
            pending.push_back(SimulationGraph::outputNodeOf(*this, endpoint));
        }
        for (const EffectPort& port : portsOf(endpoint)) {
            const int source = node.inputAt(port.index);
            // Optional ports only count when they deliver a picture.
            if (deliversInto(*this, port, source)) {
                pending.push_back(source);
            }
        }
    }
    std::sort(rendered.begin(), rendered.end());
    return rendered;
}

bool EffectStack::isRendered(int index) const {
    const std::vector<int> rendered = renderedNodes();
    return std::binary_search(rendered.begin(), rendered.end(), index);
}

bool EffectStack::isTimeDependent() const {
    if (hasContainers()) {
        return flattened().isTimeDependent();
    }
    for (const int index : renderedNodes()) {
        const EffectInstance& instance = instances_[static_cast<std::size_t>(index)];
        const EffectDefinition* definition = EffectCatalog::instance().find(instance.effectId);
        std::vector<int> visiting;
        if (instance.enabled && definition &&
            (definition->timeDependent() || readsFootage(instance, *definition) ||
             changesOverTime(*this, instance, visiting))) {
            return true;
        }
    }
    return false;
}

EffectChain EffectStack::chain(const EffectContext& context, bool* complete) const {
    if (hasContainers()) {
        return flattened(&context).chain(context, complete);
    }
    bool everythingFits = true;
    EffectChain chain;
    if (isConnected()) {
        GraphCompiler compiler(*this, context);
        compiler.compile(output_);
        everythingFits = compiler.complete();
        chain = compiler.take();
    } else if (!isEmpty()) {
        // An open graph shows nothing, deterministically: neither the
        // unprocessed clip nor a cached older result slips through.
        chain = EffectChain::blank();
    }
    if (complete) {
        *complete = everythingFits;
    }
    return chain;
}

std::shared_ptr<const DeepRecipe> EffectStack::deepAtOutput(const EffectContext& context) const {
    if (hasContainers()) {
        return flattened(&context).deepAtOutput(context);
    }
    const EffectInstance* node = isConnected() ? nodeOf(*this, output_) : nullptr;
    const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
    const bool simulated = definition && definition->simulationOp() == SimulationOp::Subnet && !isDataStream(streamOf(output_));
    if (!definition || !(simulated || GraphCompiler::readsSamples(*definition) || GraphCompiler::isSceneRender(definition))) {
        return nullptr; // a picture: what was deep in it is not any more
    }
    return GraphCompiler(*this, context, false).deepAt(output_);
}

std::shared_ptr<const SceneRecipe> EffectStack::sceneAtOutput(const EffectContext& context,
                                                             int* renderNode) const {
    if (hasContainers()) {
        return flattened().sceneAtOutput(context, renderNode);
    }
    if (renderNode) {
        *renderNode = Unconnected;
    }
    if (!isConnected()) {
        return nullptr;
    }
    // Breadth-first from Media Out over the rendered ports: the Render 3D
    // nearest to Media Out wins (renderedNodes() is sorted by index).
    std::unordered_set<int> visited;
    std::vector<int> queue{output_};
    for (std::size_t next = 0; next < queue.size(); ++next) {
        const int endpoint = queue[next];
        const int index = indexOfNode(endpoint);
        if (index < 0 || !visited.insert(endpoint).second) {
            continue;
        }
        const EffectInstance& node = instances_[static_cast<std::size_t>(index)];
        for (const EffectPort& port : portsOf(endpoint)) {
            const int source = node.inputAt(port.index);
            if (deliversInto(*this, port, source)) {
                queue.push_back(source);
            }
        }
        const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
        if (!node.enabled || !definition || !GraphCompiler::isSceneRender(definition)) {
            continue;
        }
        GraphCompiler compiler(*this, context);
        std::shared_ptr<const SceneRecipe> recipe = compiler.renderRecipe(node);
        if (recipe) {
            if (renderNode) {
                *renderNode = node.nodeId;
            }
            return recipe;
        }
    }
    return nullptr;
}

EffectStack::OutputState EffectStack::outputState(int* openNode) const {
    if (hasContainers()) {
        return output_ == Unconnected ? OutputState::MediaOutOpen : flattened().outputState(openNode);
    }
    if (openNode) {
        *openNode = -1;
    }
    if (output_ == Unconnected) {
        return OutputState::MediaOutOpen;
    }
    if (isConnected()) {
        return OutputState::Connected;
    }
    // The first node (from Media Out upstream) with an open required port.
    std::unordered_set<int> visited;
    std::vector<int> pending{output_};
    while (!pending.empty()) {
        const int endpoint = pending.back();
        pending.pop_back();
        const int index = indexOfNode(endpoint);
        if (index < 0 || !visited.insert(endpoint).second) {
            continue;
        }
        const EffectInstance& node = instances_[static_cast<std::size_t>(index)];
        for (const EffectPort& port : portsOf(endpoint)) {
            const int source = node.inputAt(port.index);
            if (port.required && source == Unconnected &&
                (port.alternative < 0 || node.inputAt(port.alternative) == Unconnected)) {
                if (openNode) {
                    *openNode = endpoint;
                }
                return OutputState::InputOpen;
            }
            if (source != Unconnected) {
                pending.push_back(source);
            }
        }
    }
    return OutputState::InputOpen;
}

QJsonArray EffectStack::toJson() const {
    QJsonArray array;
    for (const EffectInstance& instance : instances_) {
        QJsonArray values;
        for (float value : instance.values) {
            values.append(static_cast<double>(value));
        }
        QJsonObject object{{QStringLiteral("id"), instance.effectId},
                           {QStringLiteral("enabled"), instance.enabled},
                           {QStringLiteral("values"), values},
                           {QStringLiteral("node"), instance.nodeId},
                           {QStringLiteral("input"), instance.input}};
        if (instance.container != 0) {
            object.insert(QStringLiteral("container"), instance.container);
        }
        if (instance.part != 0) {
            object.insert(QStringLiteral("part"), instance.part);
        }
        if (instance.second != Unconnected) {
            object.insert(QStringLiteral("second"), instance.second);
        }
        if (instance.motion != Unconnected) {
            object.insert(QStringLiteral("motion"), instance.motion);
        }
        if (instance.mask != Unconnected) {
            object.insert(QStringLiteral("mask"), instance.mask);
        }
        if (std::any_of(instance.docks.begin(), instance.docks.end(),
                        [](int source) { return source != Unconnected; })) {
            // Render 3D docks [Mesh, Light, Camera Manager]; older versions skip it.
            object.insert(QStringLiteral("docks"),
                          QJsonArray{instance.docks[0], instance.docks[1], instance.docks[2]});
        }
        if (!instance.list.empty()) {
            QJsonArray inputs;
            for (const int source : instance.list) {
                inputs.append(source);
            }
            object.insert(QStringLiteral("slots"), inputs);
        }
        if (instance.placed) {
            object.insert(QStringLiteral("x"), static_cast<double>(instance.x));
            object.insert(QStringLiteral("y"), static_cast<double>(instance.y));
        }
        if (!instance.media.isEmpty()) {
            object.insert(QStringLiteral("media"), instance.media);
        }
        if (!instance.text.isEmpty()) {
            object.insert(QStringLiteral("text"), instance.text);
        }
        if (!instance.font.isEmpty()) {
            object.insert(QStringLiteral("font"), instance.font);
        }
        if (!instance.animation.isEmpty()) {
            object.insert(QStringLiteral("animation"), instance.animation.toJson());
        }
        if (!instance.links.isEmpty()) {
            object.insert(QStringLiteral("links"), instance.links.toJson());
        }
        if (instance.roto) {
            object.insert(QStringLiteral("roto"), instance.roto->toJson());
        }
        if (instance.grid) {
            object.insert(QStringLiteral("grid"), instance.grid->toJson());
        }
        if (instance.track) {
            object.insert(QStringLiteral("track"), instance.track->toJson());
        }
        if (instance.cameraTrack) {
            object.insert(QStringLiteral("cameraTrack"), instance.cameraTrack->toJson());
        }
        if (instance.bakeHistory && !instance.bakeHistory->isEmpty()) {
            object.insert(QStringLiteral("bakeHistory"), instance.bakeHistory->toJson());
        }
        array.append(object);
    }
    QJsonObject graph{{QStringLiteral("output"), output_}};
    const auto point = [&graph](const char* key, const EffectGraphPoint& position) {
        if (position.placed) {
            graph.insert(QLatin1String(key), QJsonArray{static_cast<double>(position.x),
                                                        static_cast<double>(position.y)});
        }
    };
    point("mediaIn", mediaIn_);
    point("mediaOut", mediaOut_);
    if (mediaInAlpha_ != AlphaSetting::Auto) {
        graph.insert(QStringLiteral("mediaInAlpha"), static_cast<int>(mediaInAlpha_));
    }
    array.append(QJsonObject{{GraphKey, graph}});
    return array;
}

EffectStack EffectStack::fromJson(const QJsonArray& array) {
    EffectStack stack;
    QJsonObject graph;
    bool hasGraph = false;
    bool idsValid = true;
    std::unordered_set<int> ids;
    for (const QJsonValue& entry : array) {
        const QJsonObject object = entry.toObject();
        if (object.contains(GraphKey)) {
            graph = object.value(GraphKey).toObject();
            hasGraph = true;
            continue;
        }
        EffectInstance instance;
        instance.effectId = object.value(QStringLiteral("id")).toString();
        if (instance.effectId.isEmpty()) {
            continue;
        }
        // Until the samples became a stream of their own; its values said which layers held them.
        const bool isFormerMerge = instance.effectId == QLatin1String("composite.deepmerge");
        instance.effectId = isFormerMerge ? QStringLiteral("deep.merge") : instance.effectId;
        instance.enabled = object.value(QStringLiteral("enabled")).toBool(true);
        for (const QJsonValue& value : isFormerMerge ? QJsonArray() : object.value(QStringLiteral("values")).toArray()) {
            instance.values.push_back(static_cast<float>(value.toDouble()));
        }
        instance.links = ParameterLinks::fromJson(object.value(QStringLiteral("links")).toArray());
        if (object.contains(QStringLiteral("roto"))) {
            instance.roto = RotoDocument::fromJson(object.value(QStringLiteral("roto")).toObject());
        } else if (object.contains(QStringLiteral("path"))) { // a mask of an older project: shapes without time
            instance.roto = std::make_shared<const RotoDocument>(
                RotoDocument::ofPath(BezierPath::fromJson(object.value(QStringLiteral("path")).toArray())));
        }
        if (object.contains(QStringLiteral("grid"))) {
            instance.grid = WarpGrid::fromJson(object.value(QStringLiteral("grid")).toObject());
        }
        instance.nodeId = object.value(QStringLiteral("node")).toInt(0);
        instance.container = object.value(QStringLiteral("container")).toInt(0);
        instance.part = std::max(0, object.value(QStringLiteral("part")).toInt(0));
        instance.input = object.value(QStringLiteral("input")).toInt(Unconnected);
        instance.second = object.value(QStringLiteral("second")).toInt(Unconnected);
        instance.mask = object.value(QStringLiteral("mask")).toInt(Unconnected);
        instance.motion = object.value(QStringLiteral("motion")).toInt(Unconnected);
        const QJsonArray docks = object.value(QStringLiteral("docks")).toArray();
        for (qsizetype i = 0; i < docks.size() && i < static_cast<qsizetype>(instance.docks.size()); ++i) {
            instance.docks[static_cast<std::size_t>(i)] = docks[i].toInt(Unconnected);
        }
        const EffectDefinition* definition = EffectCatalog::instance().find(instance.effectId);
        const int most = definition ? definition->inputList().first + definition->inputList().most : 0;
        const QJsonArray inputs = object.value(QStringLiteral("slots")).toArray();
        for (int i = 0; i < inputs.size() && EffectPorts::Count + i < most; ++i) {
            instance.setInputAt(EffectPorts::Count + i, inputs[i].toInt(Unconnected));
        }
        if (object.contains(QStringLiteral("x")) && object.contains(QStringLiteral("y"))) {
            instance.x = static_cast<float>(object.value(QStringLiteral("x")).toDouble());
            instance.y = static_cast<float>(object.value(QStringLiteral("y")).toDouble());
            instance.placed = true;
        }
        instance.media = object.value(QStringLiteral("media")).toString();
        instance.text = object.value(QStringLiteral("text")).toString();
        instance.font = object.value(QStringLiteral("font")).toString();
        instance.animation =
            EffectAnimation::fromJson(object.value(QStringLiteral("animation")).toArray());
        if (object.contains(QStringLiteral("track"))) {
            instance.track = std::make_shared<const MotionTrack>(
                MotionTrack::fromJson(object.value(QStringLiteral("track")).toObject()));
        }
        if (object.contains(QStringLiteral("cameraTrack"))) {
            instance.cameraTrack = std::make_shared<const CameraTrackAnalysis>(
                CameraTrackAnalysis::fromJson(object.value(QStringLiteral("cameraTrack")).toObject()));
        }
        if (object.contains(QStringLiteral("bakeHistory"))) {
            CameraBakeHistory history =
                CameraBakeHistory::fromJson(object.value(QStringLiteral("bakeHistory")).toArray());
            if (!history.isEmpty()) {
                instance.bakeHistory = std::make_shared<const CameraBakeHistory>(std::move(history));
            }
        }
        idsValid = idsValid && instance.nodeId > 0 && ids.insert(instance.nodeId).second;
        stack.instances_.push_back(std::move(instance));
    }
    if (!hasGraph || !idsValid) {
        // Older projects: a chain in array order.
        int next = 1;
        for (EffectInstance& instance : stack.instances_) {
            instance.nodeId = next++;
            instance.container = 0;
            instance.disconnectAll();
        }
        stack.relinkAsChain();
        return stack;
    }
    // Links to nodes that are gone become open inputs.
    const auto valid = [&stack](int source) {
        return source == MediaIn || stack.indexOfNode(source) >= 0 ? source : Unconnected;
    };
    // A container that is gone or none, that lies in itself or in a simulation: its nodes
    // are lost.
    stack.instances_.erase(std::remove_if(stack.instances_.begin(), stack.instances_.end(), [copy = stack](const EffectInstance& instance) {
        int depth = 0;
        for (int inside = instance.container; inside != 0;) {
            const EffectInstance* container = nodeOf(copy, inside);
            const bool simulation = container && SimulationGraph::opOf(copy, inside) == SimulationOp::Subnet;
            if (!container || (!simulation && !SubnetGraph::isContainer(*container)) || (simulation && depth > 0) || ++depth > copy.size()) {
                return true;
            }
            inside = container->container;
        }
        return false;
    }), stack.instances_.end());
    for (EffectInstance& instance : stack.instances_) {
        for (int port = instance.portCount() - 1; port >= 0; --port) { // from the end: the list may get shorter
            instance.setInputAt(port, valid(instance.inputAt(port)));
        }
    }
    stack.output_ = valid(graph.value(QStringLiteral("output")).toInt(Unconnected));
    const auto point = [&graph](const char* key, EffectGraphPoint& position) {
        const QJsonArray values = graph.value(QLatin1String(key)).toArray();
        if (values.size() == 2) {
            position = {static_cast<float>(values[0].toDouble()),
                        static_cast<float>(values[1].toDouble()), true};
        }
    };
    point("mediaIn", stack.mediaIn_);
    point("mediaOut", stack.mediaOut_);
    stack.mediaInAlpha_ = alphaSettingOf(graph.value(QStringLiteral("mediaInAlpha")).toInt());
    return stack;
}

std::shared_ptr<const SceneRecipe> EffectStack::sceneOfNode(const EffectContext& context, int endpoint) const {
    if (hasContainers()) {
        return flattened().sceneOfNode(context, sourceBehind(endpoint));
    }
    const EffectInstance* node = nodeOf(*this, endpoint);
    const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
    if (!definition || streamOf(endpoint) != EffectStream::Scene) {
        return nullptr;
    }
    GraphCompiler compiler(*this, context);
    return compiler.viewedScene(endpoint);
}
