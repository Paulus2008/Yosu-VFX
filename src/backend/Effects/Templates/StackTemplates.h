#pragma once

#include "backend/Effects/Stack/EffectStack.h"

#include <QSize>
#include <QString>

#include <vector>

// The titles and motion templates of the effects library: ready graphs of
// ordinary nodes, some with keys. Dropped on a video track one is the stack of a
// composition clip, dropped into a node graph its nodes are added there; what
// it shows is then changed like any other node.
namespace StackTemplates {

enum class Group { Title, Credits, Documentary, Thriller, Blockbuster, SciFi, MusicVideo, HeroShot, Water, Showcase, LowerThird, Callout, SplitScreen, SafeZone, Frame };
// Those that write something: the Title page of the library, the others are templates.
constexpr bool isTitle(Group group) { return group == Group::Title || group == Group::Credits; }

struct Entry {
    QString id;
    Group group = Group::Title;
    QString name;
    QString note;
    bool look = false; // changes the picture of a clip: nothing by itself
};
// Group after group.
const std::vector<Entry>& all();
QString groupName(Group group);

// The template on top of what `clip` already shows: it gets the picture of that graph.
// One that writes something takes the place of the title there is, two never lie on
// each other (TitleSection). `clip` itself if the id is unknown. `start`: the frame of its source it begins at.
EffectStack applied(const EffectStack& clip, const QString& id, const QSize& size, const FrameRate& rate, qint64 start = 0);

// `size`: of the picture (lengths are laid out for 1080 lines), `rate`: of the
// timeline, the grid of the keys. Empty for an unknown id.
EffectStack stack(const QString& id, const QSize& size, const FrameRate& rate, qint64 start = 0);

} // namespace StackTemplates
