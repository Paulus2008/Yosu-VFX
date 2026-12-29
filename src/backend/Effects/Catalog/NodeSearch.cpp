#include "NodeSearch.h"

#include "EffectCatalog.h"

#include "backend/Search/WordMatch.h"

#include <QStringList>

#include <algorithm>
#include <cmath>
#include <utility>

using WordMatch::initialsOf;
using WordMatch::lettersInOrder;
using WordMatch::normalized;
using WordMatch::wordStart;

namespace {

// Classes of a match; the use of a node adds at most UsageLimit, less than
// the distance between two classes.
constexpr int ExactScore = 1000;
constexpr int NamePrefix = 850;
constexpr int WordPrefix = 700;
constexpr int InitialsPrefix = 600;
constexpr int TagPrefix = 500;
constexpr int CategoryPrefix = 350;
constexpr int NameLetters = 200;
constexpr int TagLetters = 50;
constexpr int UsageLimit = 90;

} // namespace

const std::vector<std::pair<QString, QString>>& NodeSearch::tags() {
    static const std::vector<std::pair<QString, QString>> table = [] {
        const std::pair<const char*, const char*> entries[] = {
            {"blur.gaussian", "blur blr soften defocus"},
            {"blur.sharpen", "shp unsharp detail"},
            {"color.blackWhite", "bw mono monochrome saturation"},
            {"composite.background", "bg constant solid color colour"},
            {"deep.colorcorrect", "dcc grade gain gamma saturation ocio"},
            {"deep.crop", "dc near far clip slice"},
            {"deep.fromimage", "dfi depth samples convert"},
            {"deep.merge", "dm zmerge depth holdout samples over"},
            {"deep.read", "dr exr samples file import"},
            {"deep.recolor", "drc grade 2d"},
            {"deep.toimage", "dti flatten samples"},
            {"deep.transform", "dt move offset z"},
            {"composite.math", "pm expression formula"},
            {"composite.merge", "mrg over plus add multiply screen comp blend multi inputs layers"},
            {"composite.switch", "sw choose select multi input which"},
            {"composite.dissolve", "dis crossfade blend multi input which"},
            {"composite.contactsheet", "cs grid layout multi input overview wedge"},
            {"composite.premultiply", "premult alpha"},
            {"composite.unpremultiply", "unpremult alpha straight"},
            {"key.additive", "adk hair detail plus fringe"},
            {"key.despill", "dsp spill green blue suppress"},
            {"key.edge", "eex bleed extend edges fringe"},
            {"composite.channelcopy", "cc copy channel aov layer exr depth"},
            {"composite.shuffle", "sh shf channel swizzle aov layer exr pass"},
            {"key.edgeblur", "eb soften edges fringe feather"},
            {"key.lightwrap", "lw wrap light bleed rim spill background integrate"},
            {"key.ibk", "ibk ibkcolour greenscreen bluescreen screen keylight difference"},
            {"key.plate", "cp plate greenscreen screen ibkcolour"},
            {"key.refine", "gf guided filter trimap hair edge matting"},
            {"key.unmix", "cu foreground reconstruction estimate decontaminate"},
            {"key.ai", "ai ml roto matting neural segmentation portrait"},
            {"motion.flow", "of vectors velocity motion estimation"},
            {"motion.framehold", "fh freeze still clean plate time"},
            {"motion.timeoffset", "to shift frames previous next delay"},
            {"motion.retime", "ofr slow motion speed ramp twixtor kronos frame rate conversion time"},
            {"motion.vectorblur", "vb motion blur velocity vectors shutter rsmb"},
            {"mask.bezier", "roto rotopaint shape spline pen"},
            {"mask.choker", "erode dilate shrink grow matte choker sdf distance expand"},
            {"mask.chroma", "ck greenscreen bluescreen hue color colour"},
            {"mask.ellipse", "circle radial shape"},
            {"mask.gradient", "ramp graduated horizon sky linear"},
            {"composite.subnet", "vfx subnet group container nest precomp bake cache"},
            {"composite.subnet.input", "vfx subnet in"},
            {"composite.subnet.output", "vfx subnet out"},
            {"mask.invert", "inv"},
            {"mask.luma", "lk luminance brightness"},
            {"mask.math", "curve expression falloff"},
            {"mask.rectangle", "box square crop shape"},
            {"mask.spline", "shape"},
            {"mask.transform", "tm move position"},
            {"overlay.color", "tint wash"},
            {"stylize.filmGrain", "noise"},
            {"stylize.lensflare", "lf flare anamorphic streak ghosts starburst optical hotspot sun light dirt halo"},
            {"stylize.glow", "glw bloom halation"},
            {"stylize.vignette", "vig corners"},
            {"transform.cornerpin", "cp pin perspective four point screen replacement homography"},
            {"transform.displace", "dsp vector distort idistort refraction heat haze glass water uv stmap"},
            {"transform.gridwarp", "gw mesh morph bend warp bezier"},
            {"mask.bezier", "roto rotoscope bezier spline shape matte mask garbage feather"},
            {"composite.rotopaint", "rp paint brush clone reveal erase stroke retouch wire removal"},
            {"blur.zdefocus", "zd bokeh dof depth of field lens iris focus defocus"},
            {"transform.lensdistort", "ld undistort redistort stmap barrel anamorphic overscan"},
            {"transform.planartracker", "pt plane surface corner homography screen replacement matchmove"},
            {"transform.tracker", "trk track stabilize matchmove"},
            {"transform.transform", "tr xform move scale rotate position stabilize"},
            {"scene3d.camera", "cam"},
            {"scene3d.cameraTracker", "ct solve matchmove track"},
            {"scene3d.objectTracker", "ot object 6dof matchmove rigid track"},
            {"scene3d.card", "plane projection"},
            {"scene3d.render", "r3d scanline renderer"},
            {"scene3d.text", "t3d extrude bevel title letters type 3d"},
            {"scene3d.mesh", "geo obj usd model import"},
            {"simulation.input", "si scene geometry"},
            {"simulation.liquidCollision", "lc water obstacle collide"},
            {"simulation.liquidForce", "lf gravity wind turbulence vortex attractor"},
            {"simulation.liquidSolver", "ls flip apic water fluid ocean viscous honey lava"},
            {"simulation.liquidSource", "lsrc water fluid emit fill pour nozzle"},
            {"simulation.liquidSurface", "lm water mesh mesher surface refraction"},
            {"simulation.deformable", "cloth fabric textile rope wire cable soft body jelly rubber flag"},
            {"simulation.deformablePin", "pin attach hold constraint fix"},
            {"simulation.deformerSolver", "xpbd vellum cloth solver soft body rope wire neo hookean"},
            {"simulation.granularSolver", "sand snow grains mpm material point dune avalanche mud"},
            {"simulation.whitewater", "ww spray foam bubbles splash"},
            {"simulation.output", "so out layers"},
            {"simulation.particleCollision", "pc bounce floor collide"},
            {"simulation.particleEmitter", "pe emit birth particles pop"},
            {"simulation.particleForce", "pf gravity wind turbulence vortex drag attractor"},
            {"simulation.particleMerge", "pm join"},
            {"simulation.subnet", "sim dop container particles smoke fire pyro bake"},
            {"simulation.fieldExpression", "fx vex wrangle formula math custom force curl noise vector field expression"},
            {"simulation.paintField", "brush paint 3d density temperature wind strength mask field"},
            {"simulation.volumeForce", "vf wind turbulence vortex attractor drag field smoke"},
            {"simulation.volumeMerge", "vm join several explosion shockwave dust"},
            {"simulation.volumeUpres", "vu wavelet turbulence detail upsample upscale resolution"},
            {"simulation.volumeSolver", "vs smoke fire pyro fluid grid solver"},
            {"simulation.volumeSource", "vsrc smoke fire fuel density"},
        };
        std::vector<std::pair<QString, QString>> result;
        for (const auto& [id, words] : entries) {
            result.emplace_back(QString::fromLatin1(id), QString::fromLatin1(words));
        }
        return result;
    }();
    return table;
}

const NodeSearch& NodeSearch::instance() {
    static NodeSearch search;
    if (search.revision_ != EffectCatalog::revision()) {
        search = NodeSearch();
    }
    return search;
}

NodeSearch::NodeSearch() : revision_(EffectCatalog::revision()) {
    for (const EffectCategory category : effectCategories()) {
        if (category == EffectCategory::Transition) {
            continue; // Edit page only
        }
        for (const EffectDefinition* effect : EffectCatalog::instance().inCategory(category)) {
            if (effect->usesMedia()) {
                continue; // from the Media Bin
            }
            Entry entry;
            entry.effect = effect;
            entry.name = normalized(effect->name());
            entry.initials = initialsOf(entry.name);
            entry.category = normalized(effectCategoryName(category) + QLatin1Char(' ') + effect->group());
            for (const auto& [id, words] : tags()) {
                if (id == effect->id()) {
                    entry.tags = words;
                }
            }
            entries_.push_back(std::move(entry));
        }
    }
}

// 0 = no match.
int NodeSearch::score(const Entry& entry, const QString& word) {
    bool whole = false;
    if (entry.name == word || (wordStart(entry.tags, word, &whole) == 0 && whole)) {
        return ExactScore; // the name or its abbreviation (first tag)
    }
    if (const qsizetype at = wordStart(entry.name, word, &whole); at >= 0) {
        // Shorter names first: "Glow" before "Glow Something".
        return (at == 0 ? NamePrefix : WordPrefix) - static_cast<int>(std::min<qsizetype>(entry.name.size(), 40)) / 2;
    }
    if (word.size() > 1 && entry.initials.startsWith(word)) {
        return InitialsPrefix;
    }
    if (wordStart(entry.tags, word, &whole) >= 0) {
        return TagPrefix + (whole ? 20 : 0);
    }
    if (wordStart(entry.category, word, &whole) >= 0) {
        return CategoryPrefix;
    }
    if (const int letters = lettersInOrder(entry.name, word); letters >= 0) {
        return NameLetters + letters;
    }
    const int letters = word.size() > 2 ? lettersInOrder(entry.tags, word) : -1;
    return letters >= 60 ? TagLetters + letters : 0;
}

// The same order of tests as score().
NodeSearch::Reason NodeSearch::reason(const EffectDefinition& effect, const QString& query) const {
    std::vector<int> positions;
    const QString name = normalized(effect.name(), &positions);
    const auto entry = std::find_if(entries_.begin(), entries_.end(),
                                    [&effect](const Entry& e) { return e.effect == &effect; });
    Reason result;
    const auto mark = [&](qsizetype at) { result.letters.push_back(positions[static_cast<std::size_t>(at)]); };
    const QStringList words = normalized(query).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (const QString& word : words) {
        bool whole = false;
        const auto tagOf = [&]() -> QString {
            const qsizetype at = entry == entries_.end() ? -1 : wordStart(entry->tags, word, &whole);
            return at < 0 ? QString() : entry->tags.mid(at).section(QLatin1Char(' '), 0, 0);
        };
        if (const qsizetype at = wordStart(name, word, &whole); at >= 0) {
            for (qsizetype i = 0; i < word.size(); ++i) {
                mark(at + i);
            }
        } else if (word.size() > 1 && initialsOf(name).startsWith(word)) {
            qsizetype start = 0;
            for (qsizetype i = 0; i < word.size(); ++i) {
                mark(start);
                start = name.indexOf(QLatin1Char(' '), start) + 1;
            }
        } else if (const QString tag = tagOf(); !tag.isEmpty()) {
            result.word = tag;
        } else if (entry != entries_.end() && wordStart(entry->category, word, &whole) >= 0) {
            continue; // its group says it
        } else if (lettersInOrder(name, word) >= 0) {
            qsizetype at = -1;
            for (const QChar c : word) {
                at = name.indexOf(c, at + 1);
                mark(at);
            }
        }
    }
    std::sort(result.letters.begin(), result.letters.end());
    result.letters.erase(std::unique(result.letters.begin(), result.letters.end()), result.letters.end());
    return result;
}

std::vector<NodeSearch::Match> NodeSearch::find(const QString& query, const Usage& usage, int limit) const {
    const QStringList words = normalized(query).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    std::vector<Match> matches;
    matches.reserve(entries_.size());
    for (const Entry& entry : entries_) {
        int total = 0;
        bool all = true;
        bool loose = false;
        for (const QString& word : words) {
            const int points = score(entry, word);
            all = all && points > 0;
            loose = loose || points < CategoryPrefix;
            total += points;
        }
        if (!all) {
            continue;
        }
        const int used = std::max(usage.value(entry.effect->id()), 0);
        const int lift = std::min(UsageLimit, static_cast<int>(std::lround(20.0 * std::log2(1.0 + used))));
        matches.push_back({entry.effect, (words.isEmpty() ? 1 : total / static_cast<int>(words.size())) + lift, loose});
    }
    std::stable_sort(matches.begin(), matches.end(),
                     [](const Match& a, const Match& b) { return a.score > b.score; });
    if (static_cast<int>(matches.size()) > limit) {
        matches.resize(static_cast<std::size_t>(std::max(limit, 0)));
    }
    return matches;
}
