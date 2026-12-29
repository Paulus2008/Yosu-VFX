#include "StackTemplates.h"

#include "TemplateGraphs.h"
#include "TitleSection.h"

#include "backend/Effects/Catalog/TextValues.h"

#include <algorithm>

namespace {

using TemplateGraphs::Template;

const std::vector<Template>& graphsOf(StackTemplates::Group group) {
    using Group = StackTemplates::Group;
    switch (group) {
    case Group::Title: return TemplateGraphs::titles();
    case Group::Credits: return TemplateGraphs::credits();
    case Group::Documentary: return TemplateGraphs::documentary();
    case Group::Thriller: return TemplateGraphs::thriller();
    case Group::Blockbuster: return TemplateGraphs::blockbuster();
    case Group::SciFi: return TemplateGraphs::sciFi();
    case Group::MusicVideo: return TemplateGraphs::music();
    case Group::HeroShot: return TemplateGraphs::heroShots();
    case Group::Water: return TemplateGraphs::water();
    case Group::Showcase: return TemplateGraphs::showcases();
    case Group::LowerThird: return TemplateGraphs::lowerThirds();
    case Group::Callout: return TemplateGraphs::callouts();
    case Group::SplitScreen: return TemplateGraphs::splitScreens();
    case Group::SafeZone: return TemplateGraphs::safeZones();
    case Group::Frame: break;
    }
    return TemplateGraphs::frames();
}

constexpr StackTemplates::Group Groups[] = {StackTemplates::Group::Title,       StackTemplates::Group::Credits,  StackTemplates::Group::Documentary, StackTemplates::Group::Thriller,
                                            StackTemplates::Group::Blockbuster, StackTemplates::Group::SciFi,    StackTemplates::Group::MusicVideo,  StackTemplates::Group::HeroShot, StackTemplates::Group::Water,       StackTemplates::Group::Showcase,
                                            StackTemplates::Group::LowerThird,  StackTemplates::Group::Callout,  StackTemplates::Group::SplitScreen, StackTemplates::Group::SafeZone, StackTemplates::Group::Frame};

} // namespace

const std::vector<StackTemplates::Entry>& StackTemplates::all() {
    static const std::vector<Entry> entries = [] {
        std::vector<Entry> list;
        for (const Group group : Groups) {
            for (const Template& each : graphsOf(group)) {
                list.push_back({QLatin1String(each.id), group, TemplateGraphs::tr(each.name), TemplateGraphs::tr(each.note), each.look});
            }
        }
        return list;
    }();
    return entries;
}

QString StackTemplates::groupName(Group group) {
    switch (group) {
    case Group::Title: return TemplateGraphs::tr("Titles");
    case Group::Credits: return TemplateGraphs::tr("Credits");
    case Group::Documentary: return TemplateGraphs::tr("Documentary");
    case Group::Thriller: return TemplateGraphs::tr("Thriller & Neo-Noir");
    case Group::Blockbuster: return TemplateGraphs::tr("Blockbuster & Epic");
    case Group::SciFi: return TemplateGraphs::tr("Science Fiction");
    case Group::MusicVideo: return TemplateGraphs::tr("Music Video");
    case Group::HeroShot: return TemplateGraphs::tr("Hero Shots");
    case Group::Water: return TemplateGraphs::tr("Water Simulations");
    case Group::Showcase: return TemplateGraphs::tr("Coupled Simulations");
    case Group::LowerThird: return TemplateGraphs::tr("Lower Thirds");
    case Group::Callout: return TemplateGraphs::tr("Callouts");
    case Group::SplitScreen: return TemplateGraphs::tr("Split Screens");
    case Group::SafeZone: return TemplateGraphs::tr("Safe Zones");
    case Group::Frame: break;
    }
    return TemplateGraphs::tr("Frames");
}

EffectStack StackTemplates::applied(const EffectStack& clip, const QString& id, const QSize& size, const FrameRate& rate, qint64 start) {
    const EffectStack added = stack(id, size, rate, start);
    if (added.isEmpty()) {
        return clip;
    }
    const bool writes = std::any_of(added.instances().begin(), added.instances().end(),
                                    [](const EffectInstance& node) { return TextValues::isTitle(node.effectId); });
    EffectStack result = writes ? TitleSection::removedFrom(clip) : clip;
    result.appendGraph(added);
    return result;
}

EffectStack StackTemplates::stack(const QString& id, const QSize& size, const FrameRate& rate, qint64 start) {
    for (const Group group : Groups) {
        for (const Template& each : graphsOf(group)) {
            if (id == QLatin1String(each.id)) {
                GraphWriter writer(size, rate, start);
                const int output = each.write(writer);
                EffectStack made = writer.take(output);
                if (each.contained) {
                    std::vector<int> nodes;
                    for (const EffectInstance& node : made.instances()) {
                        if (node.container == 0) {
                            nodes.push_back(node.nodeId);
                        }
                    }
                    made.group(nodes);
                }
                return made;
            }
        }
    }
    return {};
}
