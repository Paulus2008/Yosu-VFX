#include "TimelineLayers.h"

#include "App/Project/TimelineComposer.h"
#include "backend/Effects/Kernels/OpticalFlow.h"
#include "backend/Effects/Channels/ChannelRouting.h"
#include "backend/Effects/Channels/LayerTap.h"
#include "backend/ImageIO/ExrFile.h"
#include "backend/ImageIO/ImageSequence.h"
#include "backend/ImageIO/MediaAddress.h"
#include "backend/Scene3D/Graph/SceneLayers.h"

#include <QHash>

#include <algorithm>

namespace {

// Of the EXR files, each opened once.
class Headers final {
public:
    const std::vector<ExrLayer>& of(const QString& address) {
        const QString source = MediaAddress::sourceOf(address);
        const auto known = known_.constFind(source);
        return known != known_.constEnd() ? *known : *known_.insert(source, read(MediaAddress::parse(source)));
    }
    const ExrLayer* find(const QString& address, const QString& name) {
        const std::vector<ExrLayer>& layers = of(address);
        const auto found = std::find_if(layers.begin(), layers.end(), [text = name.toStdString()](const ExrLayer& layer) { return layer.name == text; });
        return found == layers.end() ? nullptr : &*found;
    }

private:
    static std::vector<ExrLayer> read(const MediaAddress& address) {
        QString file = address.path;
        if (!file.endsWith(QLatin1String(".exr"), Qt::CaseInsensitive)) {
            return {};
        }
        if (ImageSequence::isPattern(file)) {
            const ImageSequence sequence = ImageSequence::find(file);
            file = sequence.fileOf(sequence.first());
        }
        ExrInfo info;
        return ExrFile::info(file.toStdString(), &info, nullptr) ? info.layers : std::vector<ExrLayer>();
    }

    QHash<QString, std::vector<ExrLayer>> known_;
};

ExportLayer layerOf(const QString& name, const ExrLayer* stored) {
    ExportLayer layer;
    layer.name = name;
    if (stored) {
        // As the file has it: the last part of each name.
        std::transform(stored->channels.begin(), stored->channels.end(), layer.channels.begin(),
                       [](const std::string& channel) { return channel.substr(channel.rfind('.') + 1); });
        layer.data = stored->isData;
        return layer;
    }
    // Made by the graph: a 3D render, or a Shuffle that names one.
    layer.data = ExrLayer::namesData(name.toStdString());
    if (const SceneLayerInfo* known = sceneLayerNamed(name.section(QLatin1Char('.'), -1).toStdString())) {
        std::copy(known->channels.begin(), known->channels.end(), layer.channels.begin());
    }
    return layer;
}

// Every name that something in the graph of `clip` could answer to.
std::vector<ExportLayer> candidates(const TimelineClip& clip, const EffectStack& graph, Headers* headers) {
    std::vector<ExportLayer> found;
    const auto add = [&found](const QString& name, const ExrLayer* stored) {
        if (!name.isEmpty() && name != ChannelRouting::Rgba && name != ChannelRouting::Nothing &&
            std::none_of(found.begin(), found.end(), [&name](const ExportLayer& layer) { return layer.name == name; })) {
            found.push_back(layerOf(name, stored));
        }
    };
    const auto addFile = [&](const QString& address) {
        for (const ExrLayer& layer : headers->of(address)) {
            add(QString::fromStdString(layer.name), &layer);
        }
    };
    addFile(QString::fromStdString(clip.sourcePath));
    for (const int index : graph.renderedNodes()) {
        const EffectInstance& node = graph.instances()[static_cast<std::size_t>(index)];
        if (!node.media.isEmpty()) {
            addFile(node.media);
        }
        const EffectDefinition* effect = EffectCatalog::instance().find(node.effectId);
        if (effect && (effect->id() == QLatin1String("scene3d.render") || effect->simulationOp() == SimulationOp::Subnet)) {
            for (const SceneLayerInfo& layer : SceneLayers) {
                add(QLatin1String(layer.name), nullptr);
            }
        }
        if (effect && effect->outputStream() == EffectStream::Deep) {
            add(QStringLiteral("depth"), nullptr);
        }
        if (effect && effect->channelRole() == ChannelRole::Flow) {
            for (const char* made : OpticalFlow::LayerNames) {
                add(QLatin1String(made), nullptr);
            }
        }
        if (effect && effect->channelRole() == ChannelRole::Shuffle) {
            for (const QString& made : ChannelRouting::Shuffle::parse(node.text).out) {
                add(made, nullptr);
            }
        }
    }
    return found;
}

// Whether the layer reaches Media Out: what the graph reads for it is there.
bool delivers(const EffectStack& tapped, const EffectContext& context, Headers* headers) {
    const EffectChain chain = tapped.chain(context);
    return chain != EffectChain::blank() &&
           std::all_of(chain.media().begin(), chain.media().end(), [&](const EffectMediaRequest& request) {
               const QString layer = request.isRendered() || request.isTable() || request.isAnalysis()
                   ? QString() : MediaAddress::parse(request.media).layer;
               return layer.isEmpty() || headers->find(request.media, layer);
           });
}

} // namespace

TimelineLayers::TimelineLayers(const TimelineModel& timeline, const FrameRate& rate) {
    static const EffectStack None;
    Headers headers;
    for (const TimelineClip& clip : timeline.clips()) {
        if (clip.disabled || !timeline.isVideoClip(clip)) {
            continue;
        }
        const EffectStack& graph = clip.effects ? *clip.effects : None;
        const int output = graph.sourceOf(EffectStack::MediaOut);
        if (!graph.isConnected()) {
            continue;
        }
        const EffectContext context = TimelineComposer::clipContext(clip, clip.startFrame, QSize(1920, 1080), rate);
        std::vector<std::shared_ptr<const EffectStack>>& graphs = graphs_[clip.id];
        for (ExportLayer& layer : candidates(clip, graph, &headers)) {
            std::optional<EffectStack> tapped = layerTap(graph, output, layer.name);
            if (!tapped || !delivers(*tapped, context, &headers)) {
                continue;
            }
            const auto known = std::find_if(layers_.begin(), layers_.end(), [&layer](const ExportLayer& other) { return other.name == layer.name; });
            const auto index = static_cast<std::size_t>(known - layers_.begin());
            if (known == layers_.end()) {
                layers_.push_back(std::move(layer));
            } else {
                // Clips may store it differently: what any of them has.
                for (std::size_t channel = 0; channel < layer.channels.size(); ++channel) {
                    if (known->channels[channel].empty()) {
                        known->channels[channel] = layer.channels[channel];
                    }
                }
            }
            graphs.resize(std::max(graphs.size(), index + 1));
            graphs[index] = std::make_shared<const EffectStack>(std::move(*tapped));
        }
    }
}

const EffectStack* TimelineLayers::graphOf(int clipId, std::size_t layer) const {
    const auto clip = graphs_.find(clipId);
    return clip != graphs_.end() && layer < clip->second.size() ? clip->second[layer].get() : nullptr;
}
