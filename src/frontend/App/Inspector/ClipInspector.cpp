#include "ClipInspector.h"

#include "App/Effects/EffectParameterEditor.h"
#include "App/Effects/KeyframeCurvePanel.h"
#include "App/Timeline/MarkerDialog.h"
#include "backend/Effects/Catalog/ClipLook.h"
#include "backend/Effects/Catalog/TextValues.h"
#include "backend/Effects/Catalog/Library/EffectLibrary.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

using namespace EffectLibrary;
using KeyState = EffectParameterEditor::KeyState;

QString text(const char* source) { return ClipInspector::tr(source); }

// Groups that are no nodes: only the editor reads these definitions.
std::unique_ptr<const EffectDefinition> group(const char* id, std::vector<EffectParameter> parameters) {
    return std::make_unique<DefinedEffect>(QLatin1String(id), QString(), EffectCategory::Transform, std::move(parameters),
                                           [](const std::vector<float>&, const EffectContext&, EffectChain*) { return true; });
}

EffectParameter plain(EffectParameter parameter, int decimals = -1) {
    parameter.keyed = false;
    parameter.decimals = decimals;
    return parameter;
}

enum RetimeValue : int { Speed, Reverse, Sampling };
const EffectDefinition* retimeGroup() {
    static const auto definition = group(
        "inspector.retime",
        inSection(text("Retime"),
                  {plain(stepped(number(QStringLiteral("speed"), text("Speed"), ClipRetime::Slowest / 10.0F,
                                        ClipRetime::Fastest / 10.0F, 100.0F, QStringLiteral("%")),
                                 1.0F, 1.0F, 400.0F),
                         1),
                   toggle(QStringLiteral("reverse"), text("Reverse")),
                   choice(QStringLiteral("sampling"), text("Interpolation"),
                          {text("As the timeline"), text("Hold"), text("Nearest"), text("Blend")})}));
    return definition.get();
}

const EffectDefinition* fadeGroup() {
    const auto fade = [](const char* id, const QString& label) {
        return plain(stepped(number(QLatin1String(id), label, 0.0F, 1e6F, 0.0F, text("f")), 1.0F, 0.0F, 120.0F), 0);
    };
    static const auto definition =
        group("inspector.fades", inSection(text("Fades"), {fade("clipFadeIn", text("Fade In")), fade("clipFadeOut", text("Fade Out"))}));
    return definition.get();
}

enum TrackValue : int { Mode, Pan, RoomX, RoomY, RoomZ, Radius, LfeSend, Routing };
// Without LFE on the bus there is no send, without more than two channels
// nothing to route: such rows are not shown.
const EffectDefinition* trackGroup(bool hasLfe, bool multichannel) {
    static std::array<std::unique_ptr<const EffectDefinition>, 4> definitions;
    auto& definition = definitions[(hasLfe ? 1U : 0U) + (multichannel ? 2U : 0U)];
    if (!definition) {
        const QString mode = QStringLiteral("mode");
        const auto room = [&mode](const char* id, const QString& label, float low, float value) {
            return visibleIf(stepped(number(QLatin1String(id), label, low, 1.0F, value), 0.05F), mode, {1});
        };
        EffectParameter send = stepped(number(QStringLiteral("lfeSend"), text("LFE Send"), LevelAutomation::MinimumDb,
                                              LevelAutomation::MaximumDb, LevelAutomation::MinimumDb, QStringLiteral("dB")),
                                       0.5F);
        EffectParameter routing = choice(QStringLiteral("routing"), text("Routing"),
                                         {text("Automatic"), text("Bed (speakers)"), text("Ambisonics (AmbiX)"), text("3D Object (downmix and pan)")});
        definition = group(
            "inspector.track",
            inSection(text("Track"),
                      {choice(mode, text("Panner"), {text("Stereo"), text("Surround"), text("Direct")}),
                       visibleIf(plain(stepped(number(QStringLiteral("pan"), text("Pan"), -100.0F, 100.0F, 0.0F), 5.0F), 0),
                                 mode, {0}),
                       room("roomX", text("X (left / right)"), -1.0F, 0.0F), room("roomY", text("Y (back / front)"), -1.0F, 1.0F),
                       room("roomZ", text("Z (height)"), 0.0F, 0.0F), room("radius", text("Radius"), 0.0F, 0.0F),
                       hasLfe ? send : visibleIf(std::move(send), mode, {}),
                       multichannel ? routing : visibleIf(std::move(routing), mode, {})}));
    }
    return definition.get();
}

KeyState stateOf(bool keyed, bool animated) {
    return keyed ? KeyState::Keyed : animated ? KeyState::Animated : KeyState::Static;
}

// How the editor shows the keys of `node` at `frame`.
std::vector<KeyState> keyStates(const EffectInstance& node, std::size_t values, std::int64_t frame) {
    std::vector<KeyState> states(values);
    for (std::size_t index = 0; index < values; ++index) {
        const int value = static_cast<int>(index);
        states[index] = stateOf(node.animation.hasKey(value, frame), node.animation.isAnimated(value));
    }
    return states;
}

// Notes the values of another thing where they differ from those shown.
void markMixed(const std::vector<float>& shown, const std::vector<float>& other, std::vector<char>& mixed) {
    mixed.resize(shown.size(), 0);
    for (std::size_t index = 0; index < std::min(shown.size(), other.size()); ++index) {
        mixed[index] = mixed[index] || shown[index] != other[index];
    }
}

// Which values an edit of `editor` set: they changed, or stopped to differ.
std::vector<char> edited(const EffectParameterEditor& editor, const std::vector<float>& before, const std::vector<char>& mixedBefore) {
    std::vector<char> set(editor.values().size(), 0);
    for (std::size_t index = 0; index < set.size(); ++index) {
        set[index] = editor.values()[index] != before[index] || (index < mixedBefore.size() && mixedBefore[index] && !editor.isMixed(static_cast<int>(index)));
    }
    return set;
}

std::vector<float> valuesOf(const ClipRetime& retime) {
    return {static_cast<float>(retime.speedPermille) / 10.0F, retime.reverse ? 1.0F : 0.0F,
            retime.sampling ? static_cast<float>(*retime.sampling) + 1.0F : 0.0F};
}

std::vector<float> valuesOf(const AudioTrackMix& strip, int frame) {
    const SpatialPosition place = strip.spatial.at(frame);
    return {static_cast<float>(strip.mode), strip.pan * 100.0F, place.x, place.y,
            place.z, place.radius, strip.lfeSend.at(frame), static_cast<float>(strip.multichannel)};
}

QString milliseconds(int frames, const FrameRate& rate) {
    return frames > 0 ? text("%1 ms").arg(rate.timeOfFrame(frames).toMicroseconds() / 1000) : QString();
}

} // namespace

ClipInspector::ClipInspector(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("clipInspector"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    title_ = new QLabel(this);
    title_->setObjectName(QStringLiteral("clipInspectorTitle"));
    title_->setWordWrap(true);
    layout->addWidget(title_);
    auto* colourLine = new QHBoxLayout;
    colourLine->addWidget(new QLabel(tr("Clip Color"), this));
    colour_ = new QComboBox(this);
    colour_->setObjectName(QStringLiteral("clipColour"));
    colour_->setPlaceholderText(tr("— Mixed"));
    colour_->addItem(tr("By Kind"));
    for (const TimelinePaint& paint : timelinePaints()) {
        colour_->addItem(paint.icon(), QObject::tr(paint.name));
    }
    colourLine->addWidget(colour_, 1);
    layout->addLayout(colourLine);
    connect(colour_, &QComboBox::currentIndexChanged, this, [this](int colour) {
        if (colour >= 0 && handlers_.colour) {
            handlers_.colour(colour);
        }
    });
    const auto editor = [this, layout](const char* name) {
        auto* widget = new EffectParameterEditor(this);
        widget->setObjectName(QLatin1String(name));
        layout->addWidget(widget);
        return widget;
    };
    titleNodes_ = new QComboBox(this);
    titleNodes_->setObjectName(QStringLiteral("clipTitleNode"));
    titleNodes_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    layout->addWidget(titleNodes_);
    titleEditor_ = editor("clipTitleEditor");
    lookEditor_ = editor("clipLookEditor");
    curves_ = new KeyframeCurvePanel(this);
    curves_->setObjectName(QStringLiteral("clipCurves"));
    layout->addWidget(curves_);
    retimeEditor_ = editor("clipRetimeEditor");
    fadeEditor_ = editor("clipFadeEditor");
    trackEditor_ = editor("clipTrackEditor");

    matrix_ = new QWidget(this);
    matrix_->setObjectName(QStringLiteral("clipChannelMatrix"));
    auto* grid = new QGridLayout(matrix_);
    grid->setContentsMargins(4, 4, 4, 4);
    matrixTitle_ = new QLabel(matrix_);
    matrixTitle_->setObjectName(QStringLiteral("panelTitle"));
    grid->addWidget(matrixTitle_, 0, 0, 1, 3);
    for (std::size_t index = 0; index < channels_.size(); ++index) {
        ChannelRow& row = channels_[index];
        row.label = new QLabel(matrix_);
        row.mute = new QCheckBox(tr("Mute"), matrix_);
        row.mute->setObjectName(QStringLiteral("clipChannelMute%1").arg(index));
        row.solo = new QCheckBox(tr("Solo"), matrix_);
        row.solo->setObjectName(QStringLiteral("clipChannelSolo%1").arg(index));
        const int line = static_cast<int>(index) + 1;
        grid->addWidget(row.label, line, 0);
        grid->addWidget(row.mute, line, 1);
        grid->addWidget(row.solo, line, 2);
        const auto connectMask = [this, index](QCheckBox* box, std::uint16_t AudioTrackMix::*mask) {
            connect(box, &QCheckBox::toggled, this, [this, index, mask](bool on) {
                forEachStrip([bit = 1U << index, mask, on](AudioTrackMix& strip) {
                    strip.*mask = static_cast<std::uint16_t>(on ? strip.*mask | bit : strip.*mask & ~bit);
                });
            });
        };
        connectMask(row.mute, &AudioTrackMix::channelMutes);
        connectMask(row.solo, &AudioTrackMix::channelSolos);
    }
    grid->setColumnStretch(0, 1);
    layout->addWidget(matrix_);

    facts_ = new QWidget(this);
    facts_->setObjectName(QStringLiteral("clipFacts"));
    auto* table = new QGridLayout(facts_);
    table->setContentsMargins(4, 4, 4, 4);
    auto* source = new QLabel(tr("Source"), facts_);
    source->setObjectName(QStringLiteral("panelTitle"));
    table->addWidget(source, 0, 0, 1, 2);
    const std::array<QString, 8> names{tr("Resolution"), tr("Codec"), tr("Color space"), tr("Frame rate"),
                                       tr("Length"), tr("Sound"), tr("Layers"), tr("Missing")};
    for (std::size_t row = 0; row < factRows_.size(); ++row) {
        factRows_[row] = {new QLabel(names[row], facts_), new QLabel(facts_)};
        factRows_[row].second->setObjectName(QStringLiteral("clipFact%1").arg(row));
        factRows_[row].second->setTextInteractionFlags(Qt::TextSelectableByMouse);
        factRows_[row].second->setWordWrap(true);
        table->addWidget(factRows_[row].first, static_cast<int>(row) + 1, 0);
        table->addWidget(factRows_[row].second, static_cast<int>(row) + 1, 1);
    }
    table->setColumnStretch(1, 1);
    layout->addWidget(facts_);

    connect(titleNodes_, &QComboBox::currentIndexChanged, this, [this](int entry) {
        titleNode_ = titleNodes_->itemData(entry).toInt();
        showTitle();
    });
    titleEditor_->setTextHandler([this](const QString& words) {
        editTitle([&words](EffectStack& stack, int index) { stack.setText(index, words); });
    });
    titleEditor_->setFontHandler([this](const QString& family) {
        editTitle([&family](EffectStack& stack, int index) { stack.setFont(index, family); });
    });
    titleEditor_->setKeyHandler([this](int first, int count) {
        editTitle([this, first, count](EffectStack& stack, int index) {
            for (int value = first; value < first + count; ++value) {
                stack.toggleKey(index, value, time());
            }
        });
    });
    titleEditor_->setChangedHandler([this](const std::vector<float>& shown) {
        editTitle([this, &shown](EffectStack& stack, int index) {
            const EffectInstance node = stack.instances()[static_cast<std::size_t>(index)];
            const std::vector<float> before = titleEditor_->effect()->normalizedValues(node.valuesAt(time()));
            for (std::size_t value = 0; value < shown.size(); ++value) {
                if (shown[value] != before[value]) {
                    stack.editValue(index, static_cast<int>(value), shown[value], time(), true);
                }
            }
        });
    });
    lookEditor_->setChangedHandler([this](const std::vector<float>& values) { editLook(values); });
    lookEditor_->setKeyHandler([this](int index, int) {
        // Where the primary has a key all lose theirs, else all have one.
        const bool wanted = !lookOf(clip_).animation.hasKey(index, time());
        editLooks([this, index, wanted](EffectInstance& node, const Values& clip) {
            if (node.animation.hasKey(index, clip.timeAt(playhead_)) != wanted) {
                node.toggleKey(index, clip.timeAt(playhead_));
            }
        });
    });
    curves_->setChangedHandler([this](int index, const KeyframeTrack& track) {
        editLooks([this, index, &track](EffectInstance& node, const Values& clip) {
            if (clip.id == clip_.id) { // the curve is that of one clip
                node.animation.setTrack(index, track);
            }
        });
    });
    retimeEditor_->setChangedHandler([this](const std::vector<float>& values) { editRetime(values); });
    fadeEditor_->setChangedHandler([this](const std::vector<float>& values) { editFades(values); });
    trackEditor_->setChangedHandler([this](const std::vector<float>& values) { editTrack(values); });
    trackEditor_->setKeyHandler([this](int index, int) {
        if (!track_) {
            return;
        }
        const int frame = playhead_;
        const bool level = index == LfeSend;
        const bool wanted = !(level ? track_->strip.lfeSend.hasKey(frame) : track_->strip.spatial.hasKey(frame));
        forEachStrip([frame, level, wanted](AudioTrackMix& strip) {
            if (level && strip.lfeSend.hasKey(frame) != wanted) {
                strip.lfeSend.toggleKey(frame);
            } else if (!level && wanted) {
                strip.spatial.addKey(frame);
            } else if (!level) {
                strip.spatial.removeKey(frame);
            }
        });
    });
    setClip(std::nullopt, std::nullopt, 0, std::nullopt);
}

EffectInstance ClipInspector::lookOf(const Values& clip) const {
    return clip.look ? *clip.look : ClipLook::blank(clip_.picture);
}

template<typename Function>
void ClipInspector::forEachClip(const Function& function) const {
    function(static_cast<const Values&>(clip_));
    for (const Values& each : others_) {
        function(each);
    }
}

template<typename Function>
void ClipInspector::forEachStrip(const Function& function) {
    if (!track_ || !handlers_.strips) {
        return;
    }
    std::vector<std::pair<int, AudioTrackMix>> strips = track_->others;
    strips.insert(strips.begin(), {track_->id, track_->strip});
    for (auto& [id, strip] : strips) {
        function(strip);
    }
    handlers_.strips(strips);
}

void ClipInspector::editLooks(const std::function<void(EffectInstance&, const Values&)>& edit) {
    if (clip_.id < 0 || !handlers_.looks) {
        return;
    }
    PerClip<std::shared_ptr<const EffectInstance>> looks;
    looks.reserve(others_.size() + 1);
    // Many clips that look alike go on sharing one look.
    std::shared_ptr<const EffectInstance> lastBefore;
    std::shared_ptr<const EffectInstance> lastAfter;
    forEachClip([&](const Values& clip) {
        const bool keyed = clip.look && !clip.look->animation.isEmpty();
        if (!lastAfter || keyed || clip.look != lastBefore) {
            EffectInstance node = lookOf(clip);
            edit(node, clip);
            lastBefore = clip.look;
            lastAfter = std::make_shared<const EffectInstance>(std::move(node));
            if (keyed || !lastAfter->animation.isEmpty()) {
                looks.emplace_back(clip.id, std::exchange(lastAfter, nullptr)); // keys are at a time of its own
                return;
            }
        }
        looks.emplace_back(clip.id, lastAfter);
    });
    handlers_.looks(looks);
}

void ClipInspector::editTitle(const std::function<void(EffectStack&, int)>& edit) {
    const int index = clip_.effects ? clip_.effects->indexOfNode(titleNode_) : -1;
    if (index < 0 || !handlers_.effects) {
        return;
    }
    EffectStack stack = *clip_.effects;
    edit(stack, index);
    handlers_.effects(clip_.id, stack);
}

void ClipInspector::showTitle() {
    const QSignalBlocker blocker(titleNodes_);
    int count = 0;
    if (clip_.picture && clip_.effects) {
        for (const EffectInstance& node : clip_.effects->instances()) {
            if (!TextValues::isTitle(node.effectId)) {
                continue;
            }
            // Only what differs: a slider of the title comes through here.
            const QString name = node.text.simplified();
            if (count == titleNodes_->count()) {
                titleNodes_->addItem(name, node.nodeId);
            } else if (titleNodes_->itemText(count) != name || titleNodes_->itemData(count) != node.nodeId) {
                titleNodes_->setItemText(count, name);
                titleNodes_->setItemData(count, node.nodeId);
            }
            ++count;
        }
    }
    while (titleNodes_->count() > count) {
        titleNodes_->removeItem(count);
    }
    titleNodes_->setVisible(titleNodes_->count() > 1);
    titleEditor_->setVisible(titleNodes_->count() > 0);
    if (titleNodes_->count() == 0) {
        return;
    }
    titleNodes_->setCurrentIndex(std::max(0, titleNodes_->findData(titleNode_)));
    titleNode_ = titleNodes_->currentData().toInt();
    const EffectInstance& node = clip_.effects->instances()[static_cast<std::size_t>(clip_.effects->indexOfNode(titleNode_))];
    const std::vector<float> values = node.valuesAt(time());
    titleEditor_->setEffect(EffectCatalog::instance().find(node.effectId),
                            {values, node.text, node.font, keyStates(node, values.size(), time()), {}, {}});
}

void ClipInspector::editLook(const std::vector<float>& shown) {
    const std::vector<char> set = edited(*lookEditor_, lookEditor_->effect()->normalizedValues(lookOf(clip_).valuesAt(time())), lookMixed_);
    editLooks([&](EffectInstance& node, const Values& clip) {
        for (std::size_t index = 0; index < shown.size(); ++index) {
            if (set[index]) { // an animated value gets a key here
                node.editValue(static_cast<int>(index), shown[index], clip.timeAt(playhead_), true);
            }
        }
    });
}

void ClipInspector::editRetime(const std::vector<float>& shown) {
    if (!handlers_.retimes) {
        return;
    }
    const std::vector<char> set = edited(*retimeEditor_, valuesOf(clip_.retime), retimeMixed_);
    PerClip<ClipRetime> retimes;
    forEachClip([&](const Values& clip) {
        if (!clip.canRetime) {
            return;
        }
        ClipRetime retime = clip.retime;
        if (set[Speed]) {
            retime.speedPermille = static_cast<int>(std::lround(shown[Speed] * 10.0F));
        }
        if (set[Reverse]) {
            retime.reverse = shown[Reverse] > 0.5F;
        }
        if (set[Sampling]) {
            retime.sampling = shown[Sampling] > 0.5F ? std::optional(static_cast<FrameRateConversion>(static_cast<int>(shown[Sampling]) - 1)) : std::nullopt;
        }
        retimes.emplace_back(clip.id, retime);
    });
    handlers_.retimes(retimes);
}

void ClipInspector::editFades(const std::vector<float>& shown) {
    if (!handlers_.fades) {
        return;
    }
    const std::vector<char> set = edited(*fadeEditor_, {static_cast<float>(clip_.fadeInFrames), static_cast<float>(clip_.fadeOutFrames)}, fadeMixed_);
    PerClip<std::pair<int, int>> fades;
    forEachClip([&](const Values& clip) {
        fades.emplace_back(clip.id, std::pair(set[0] ? static_cast<int>(std::lround(shown[0])) : clip.fadeInFrames,
                                              set[1] ? static_cast<int>(std::lround(shown[1])) : clip.fadeOutFrames));
    });
    handlers_.fades(fades);
}

void ClipInspector::editTrack(const std::vector<float>& values) {
    if (!track_) {
        return;
    }
    const int frame = playhead_;
    const std::vector<char> set = edited(*trackEditor_, trackEditor_->effect()->normalizedValues(valuesOf(track_->strip, frame)), trackMixed_);
    forEachStrip([&](AudioTrackMix& strip) {
        if (set[Mode]) {
            strip.setMode(static_cast<AudioTrackMode>(std::lround(values[Mode])), track_->bus);
        }
        if (set[Pan]) {
            strip.pan = values[Pan] / 100.0F;
        }
        SpatialPosition place = strip.spatial.at(frame);
        const SpatialPosition before = place;
        for (const auto& [index, part] : {std::pair(RoomX, &place.x), std::pair(RoomY, &place.y), std::pair(RoomZ, &place.z), std::pair(Radius, &place.radius)}) {
            if (set[index]) {
                *part = values[index];
            }
        }
        if (place != before) {
            strip.spatial.edit(frame, place, false);
        }
        if (set[LfeSend]) {
            strip.lfeSend.edit(frame, values[LfeSend]);
        }
        if (set[Routing]) {
            strip.multichannel = static_cast<MultichannelKind>(static_cast<int>(values[Routing]));
        }
    });
}

void ClipInspector::setClip(const std::optional<Clip>& clip, const std::optional<Track>& track, int playhead, std::optional<std::vector<Values>> others) {
    clip_ = clip.value_or(Clip());
    std::vector<std::pair<int, AudioTrackMix>> strips = track_ ? std::move(track_->others) : decltype(track_->others)();
    track_ = clip && !clip->picture ? track : std::nullopt;
    playhead_ = playhead;
    compares_ = others.has_value();
    if (compares_) {
        others_ = std::move(*others);
    } else if (track_) {
        track_->others = std::move(strips);
    }
    setVisible(clip.has_value());
    if (!clip) {
        return;
    }
    title_->setText(others_.empty() ? clip_.name : tr("%n clip(s) · %1", nullptr, static_cast<int>(others_.size()) + 1).arg(clip_.name));
    {
        const QSignalBlocker blocker(colour_);
        const bool same = std::all_of(others_.begin(), others_.end(), [this](const Values& each) { return each.colour == clip_.colour; });
        colour_->setCurrentIndex(same && clip_.colour < colour_->count() ? clip_.colour : -1);
    }
    showTitle();
    showLook();
    showTime();
    showTrack();
    showFacts();
}

void ClipInspector::showTime() {
    retimeEditor_->setVisible(clip_.picture && clip_.canRetime);
    if (clip_.picture && clip_.canRetime) {
        EffectParameterEditor::State state;
        state.values = valuesOf(clip_.retime);
        if (compares_) {
            retimeMixed_.clear();
            for (const Values& each : others_) {
                if (each.canRetime) {
                    markMixed(state.values, valuesOf(each.retime), retimeMixed_);
                }
            }
        }
        state.mixed = retimeMixed_;
        retimeEditor_->setEffect(retimeGroup(), std::move(state));
    }
    fadeEditor_->setVisible(!clip_.picture);
    if (!clip_.picture) {
        EffectParameterEditor::State state;
        state.values = {static_cast<float>(clip_.fadeInFrames), static_cast<float>(clip_.fadeOutFrames)};
        if (compares_) {
            fadeMixed_.clear();
            for (const Values& each : others_) {
                markMixed(state.values, {static_cast<float>(each.fadeInFrames), static_cast<float>(each.fadeOutFrames)}, fadeMixed_);
            }
        }
        state.mixed = fadeMixed_;
        state.notes = {milliseconds(clip_.fadeInFrames, clip_.rate), milliseconds(clip_.fadeOutFrames, clip_.rate)};
        fadeEditor_->setEffect(fadeGroup(), std::move(state));
    }
}

void ClipInspector::compareLooks(const std::vector<float>& shown) {
    lookMixed_.clear();
    const std::vector<float> blank = ClipLook::blank(clip_.picture).valuesAt(0);
    const EffectInstance* same = clip_.look && clip_.look->animation.isEmpty() ? clip_.look.get() : nullptr;
    bool blankSeen = !clip_.look;
    for (const Values& each : others_) {
        // Many clips share one look: each object once.
        if (each.look ? each.look.get() == same : blankSeen) {
            continue;
        }
        markMixed(shown, each.look ? each.look->valuesAt(each.timeAt(playhead_)) : blank, lookMixed_);
        if (!each.look) {
            blankSeen = true;
        } else if (each.look->animation.isEmpty()) {
            same = each.look.get();
        }
    }
}

void ClipInspector::showLook() {
    const EffectInstance node = lookOf(clip_);
    EffectParameterEditor::State state;
    state.values = node.valuesAt(time());
    const std::vector<float>& values = state.values;
    state.keys = keyStates(node, values.size(), time());
    if (compares_) {
        compareLooks(values);
    }
    state.mixed = lookMixed_;
    if (clip_.picture && !clip_.timelineSize.isEmpty()) {
        // The position as a share of the picture beside its pixels.
        state.notes.resize(values.size());
        state.notes[ClipLook::PositionX] = locale().toString(values[ClipLook::PositionX] / static_cast<float>(clip_.timelineSize.width()), 'f', 3);
        state.notes[ClipLook::PositionY] = locale().toString(values[ClipLook::PositionY] / static_cast<float>(clip_.timelineSize.height()), 'f', 3);
    }
    lookEditor_->setEffect(ClipLook::find(node.effectId), std::move(state));
    curves_->setVisible(!node.animation.isEmpty());
    if (!node.animation.isEmpty()) {
        curves_->setNode(&node);
        curves_->editor()->setRange(clip_.firstFrame, clip_.durationFrames);
        curves_->editor()->setPlayhead(time());
    }
}

void ClipInspector::showTrack() {
    trackEditor_->setVisible(track_.has_value());
    const int count = track_ ? track_->channels.count : 0;
    matrix_->setVisible(count > 1);
    if (!track_) {
        return;
    }
    const AudioTrackMix& strip = track_->strip;
    const int frame = playhead_;
    const KeyState room = stateOf(strip.spatial.hasKey(frame), strip.spatial.isAnimated());
    EffectParameterEditor::State state;
    state.values = valuesOf(strip, frame);
    if (compares_) {
        trackMixed_.clear();
        for (const auto& [id, other] : track_->others) {
            markMixed(state.values, valuesOf(other, frame), trackMixed_);
        }
    }
    state.mixed = trackMixed_;
    state.keys = {KeyState::Static, KeyState::Static, room, room, room, room,
                  stateOf(strip.lfeSend.hasKey(frame), strip.lfeSend.isAnimated()), KeyState::Static};
    trackEditor_->setEffect(trackGroup(hasLowFrequency(track_->bus), count > 2), std::move(state));
    matrixTitle_->setText(tr("Channels · %1 · %2").arg(track_->channels.name(), track_->name));
    for (int index = 0; index < MaxSourceChannels; ++index) {
        const ChannelRow& row = channels_[static_cast<std::size_t>(index)];
        const bool used = index < count;
        row.label->setVisible(used);
        row.mute->setVisible(used);
        row.solo->setVisible(used);
        if (used) {
            const QSignalBlocker mute(row.mute);
            const QSignalBlocker solo(row.solo);
            row.label->setText(QString::fromLatin1(track_->channels.label(index)));
            row.mute->setChecked((strip.channelMutes >> index & 1U) != 0);
            row.solo->setChecked((strip.channelSolos >> index & 1U) != 0);
        }
    }
}

void ClipInspector::showFacts() {
    const MediaFacts& facts = clip_.facts;
    const QSize& size = facts.picture.size;
    const bool moves = facts.rate.isValid();
    QStringList layers = facts.layers;
    layers.removeAll(QString());
    const std::array<QString, 8> values{
        !size.isEmpty() && facts.picture.pixelAspect != 1.0
            ? tr("%1 × %2, pixel aspect %3").arg(size.width()).arg(size.height()).arg(facts.picture.pixelAspect, 0, 'g', 4)
            : size.isEmpty() ? QString() : tr("%1 × %2").arg(size.width()).arg(size.height()),
        facts.codec,
        size.isEmpty() ? QString() : facts.colour.isEmpty() ? tr("not stated") : facts.colour,
        moves ? tr("%1 fps").arg(facts.rate.framesPerSecond(), 0, 'f', facts.rate.den == 1 ? 0 : 3) : QString(),
        moves && facts.frameCount > 0 ? tr("%1 frames").arg(facts.frameCount) : QString(),
        facts.channels > 0 ? facts.sampleRate > 0 ? tr("%1 channels, %2 Hz").arg(facts.channels).arg(facts.sampleRate)
                                                  : tr("%1 channels").arg(facts.channels)
                           : QString(),
        layers.join(QStringLiteral(", ")),
        facts.missingFrames > 0 ? tr("%1 frames").arg(facts.missingFrames) : QString()};
    bool any = false;
    for (std::size_t row = 0; row < values.size(); ++row) {
        factRows_[row].first->setVisible(!values[row].isEmpty());
        factRows_[row].second->setVisible(!values[row].isEmpty());
        factRows_[row].second->setText(values[row]);
        any = any || !values[row].isEmpty();
    }
    facts_->setVisible(any);
}
