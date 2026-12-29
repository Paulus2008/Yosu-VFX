#include "ColorGrade.h"

#include "backend/Effects/Catalog/EffectCatalog.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>

void GradeLut::append(EffectChain* chain) const {
    if (!isActive()) {
        return;
    }
    const CubeLut& t = *table;
    chain->appendTable(EffectKernel::Lut, t.identity(), t.table(),
                       {0.0F, t.isCurves() ? 0.0F : static_cast<float>(t.size()), static_cast<float>(t.columns()),
                        static_cast<float>(code), amount, static_cast<float>(t.size()), t.low()[0], t.low()[1], t.low()[2],
                        t.high()[0], t.high()[1], t.high()[2]});
}

LutCode GradeLut::codeFor(const CubeLut& table, bool linear) {
    return !linear                                                             ? LutCode::Working
           : table.comment().contains(QLatin1String("ACEScct"), Qt::CaseInsensitive) ? LutCode::AcesCct
                                                                                     : LutCode::Gamma24;
}

void GradeStage::appendChange(EffectChain* chain, bool linear) const {
    if (!correction.isIdentity()) {
        // The catalog builder of "color.correction": one ColorOps pass, the same
        // as the node of the Effects page.
        EffectStack::appendNode(correction.toInstance(), {}, chain);
    }
    if (!curves.isIdentity()) {
        chain->append({EffectKernel::GradeCurves, curves.program(linear)});
    }
    lut.append(chain);
}

void GradeStage::appendKey(EffectChain* chain, const GradeFrame& frame) const {
    const bool keyed = qualifier.isActive();
    if (keyed) {
        qualifier.append(chain, frame.linear, frame.context.pixelScale);
    }
    if (window.isActive()) {
        if (keyed) {
            chain->append({EffectKernel::Push, {}});
        }
        window.append(chain, frame);
        if (keyed) {
            chain->append({EffectKernel::MaskApply, {}}); // both
        }
    }
}

void GradeStage::append(EffectChain* chain, const GradeFrame& frame) const {
    if (!isActive()) {
        return;
    }
    if (!isKeyed()) {
        appendChange(chain, frame.linear);
        return;
    }
    chain->append({EffectKernel::Push, {}}); // what comes in
    appendChange(chain, frame.linear);
    chain->append({EffectKernel::Push, {}}); // graded
    chain->recall(1);
    appendKey(chain, frame);
    chain->append({EffectKernel::MaskMix, {}});
}

bool GradeStage::hasKeys() const {
    return std::any_of(keys.begin(), keys.end(), [](const GradeKeys& each) { return !each.isEmpty(); });
}

std::vector<float> GradeStage::numbers(GradePart part) const {
    switch (part) {
    case GradePart::Correction: return correction.values();
    case GradePart::Curves: return curves.values();
    case GradePart::Lut: return {lut.amount};
    case GradePart::Qualifier: return qualifier.values();
    case GradePart::Window: break;
    }
    return {};
}

void GradeStage::setNumbers(GradePart part, const std::vector<float>& numbers) {
    switch (part) {
    case GradePart::Correction: correction = ColorCorrection::fromValues(numbers); break;
    case GradePart::Curves: curves = GradeCurves::fromValues(numbers); break;
    case GradePart::Lut: lut.amount = numbers.empty() ? 1.0F : std::clamp(numbers.front(), 0.0F, 1.0F); break;
    case GradePart::Qualifier: qualifier.setValues(numbers); break;
    case GradePart::Window: break;
    }
}

GradeStage GradeStage::at(std::int64_t frame) const {
    GradeStage result;
    result.name = name;
    result.enabled = enabled;
    result.parallel = parallel;
    result.correction = correction;
    result.curves = curves;
    result.lut = lut;
    result.window = window;
    result.qualifier = qualifier;
    std::vector<float> numbers;
    for (int index = 0; index < GradeKeyedParts; ++index) {
        const GradeKeys& own = keys[static_cast<std::size_t>(index)];
        const auto part = static_cast<GradePart>(index);
        if (own.isEmpty()) {
            continue;
        }
        if (const GradeKeys::Key* key = own.holding(frame)) {
            result.setNumbers(part, key->values);
            continue;
        }
        const GradeKeys::Span span = own.around(frame);
        const GradeKeys::Key& a = span.keys[span.at];
        const GradeKeys::Key& b = span.keys[span.at + 1];
        if (part == GradePart::Curves) {
            // One share for the whole shape, on its way without a stop at a key.
            GradeKeys::Key ways[4];
            for (std::size_t key = 0; key < span.count; ++key) {
                ways[key] = {span.keys[key].frame, span.keys[key].interpolation, {static_cast<float>(key)}};
            }
            const float share = GradeKeys::Span{ways, span.count, span.at}.value(0, frame) - static_cast<float>(span.at);
            result.curves = GradeCurves::between(GradeCurves::fromValues(a.values), GradeCurves::fromValues(b.values), share);
            continue;
        }
        numbers.resize(std::min(a.values.size(), b.values.size()));
        for (std::size_t number = 0; number < numbers.size(); ++number) {
            numbers[number] = span.value(number, frame, part == GradePart::Qualifier && number == 0);
        }
        result.setNumbers(part, numbers);
    }
    return result;
}

void GradeStage::edit(const GradeStage& next, std::int64_t frame) {
    const GradeStage shown = at(frame);
    std::array<GradeKeys, GradeKeyedParts> kept = std::move(keys);
    for (int index = 0; index < GradeKeyedParts; ++index) {
        const auto part = static_cast<GradePart>(index);
        GradeKeys& own = kept[static_cast<std::size_t>(index)];
        if (std::vector<float> numbers = next.numbers(part); !own.isEmpty() && numbers != shown.numbers(part)) {
            own.set(frame, std::move(numbers));
        }
    }
    *this = next;
    keys = std::move(kept);
}

std::vector<std::int64_t> GradeStage::keyFrames(GradePart part) const {
    if (part == GradePart::Window) {
        return window.keyFrames();
    }
    std::vector<std::int64_t> frames;
    for (const GradeKeys::Key& key : keys[static_cast<std::size_t>(part)].keys()) {
        frames.push_back(key.frame);
    }
    return frames;
}

bool GradeStage::hasKey(GradePart part, std::int64_t frame) const {
    return part == GradePart::Window ? window.hasKey(frame) : keys[static_cast<std::size_t>(part)].at(frame) != nullptr;
}

void GradeStage::toggleKey(GradePart part, std::int64_t frame) {
    if (part == GradePart::Window) {
        window.toggleKey(frame);
        return;
    }
    GradeKeys& own = keys[static_cast<std::size_t>(part)];
    std::vector<float> shown = at(frame).numbers(part);
    if (!own.remove(frame)) {
        own.set(frame, std::move(shown));
    } else if (own.isEmpty()) {
        setNumbers(part, shown);
    }
}

void GradeStage::moveKey(GradePart part, std::int64_t from, std::int64_t to) {
    const std::vector<std::int64_t> frames = keyFrames(part);
    const auto key = std::lower_bound(frames.begin(), frames.end(), from);
    if (key == frames.end() || *key != from) {
        return;
    }
    to = std::max(to, key == frames.begin() ? to : *std::prev(key) + 1);
    to = std::min(to, std::next(key) == frames.end() ? to : *std::next(key) - 1);
    const auto place = [from, to](std::int64_t frame) { return frame == from ? to : frame; };
    if (part == GradePart::Window) {
        window.shape = window.shape.withKeysMoved(place);
    } else {
        keys[static_cast<std::size_t>(part)].moved([from, to](KeyframeTrack& track) { track.move(from, to); });
    }
}

KeyframeInterpolation GradeStage::interpolationAt(GradePart part, std::int64_t frame) const {
    if (part == GradePart::Window) {
        return window.interpolationAt(frame);
    }
    const GradeKeys::Key* key = keys[static_cast<std::size_t>(part)].at(frame);
    return key ? key->interpolation : KeyframeInterpolation::Bezier;
}

void GradeStage::setInterpolation(GradePart part, std::int64_t frame, KeyframeInterpolation interpolation) {
    if (part == GradePart::Window) {
        window.setInterpolation(frame, interpolation);
    } else {
        keys[static_cast<std::size_t>(part)].setInterpolation(frame, interpolation);
    }
}

void GradeStage::moveKeys(const std::function<void(KeyframeTrack&)>& change) {
    for (GradeKeys& own : keys) {
        if (!own.isEmpty()) {
            own.moved(change);
        }
    }
}

namespace {

constexpr const char* PartIds[GradeKeyedParts] = {"correction", "curves", "lut", "qualifier"};

} // namespace

QJsonObject GradeStage::toJson() const {
    QJsonArray values;
    for (const float value : correction.values()) {
        values.append(static_cast<double>(value));
    }
    QJsonObject object{{QStringLiteral("values"), values}, {QStringLiteral("enabled"), enabled}};
    if (!name.isEmpty()) {
        object.insert(QStringLiteral("name"), name);
    }
    if (parallel) {
        object.insert(QStringLiteral("parallel"), true);
    }
    if (const QJsonObject drawn = curves.toJson(); !drawn.isEmpty()) {
        object.insert(QStringLiteral("curves"), drawn);
    }
    if (lut.table) {
        object.insert(QStringLiteral("lut"), QJsonObject{{QStringLiteral("table"), lut.table->toJson()},
                                                         {QStringLiteral("code"), static_cast<int>(lut.code)},
                                                         {QStringLiteral("amount"), static_cast<double>(lut.amount)}});
    }
    if (window.isActive()) {
        object.insert(QStringLiteral("window"), window.toJson());
    }
    if (qualifier != GradeQualifier()) {
        object.insert(QStringLiteral("qualifier"), qualifier.toJson());
    }
    if (hasKeys()) {
        QJsonObject keyed;
        for (int part = 0; part < GradeKeyedParts; ++part) {
            if (const GradeKeys& own = keys[static_cast<std::size_t>(part)]; !own.isEmpty()) {
                keyed.insert(QLatin1String(PartIds[part]), own.toJson());
            }
        }
        object.insert(QStringLiteral("keys"), keyed);
    }
    return object;
}

GradeStage GradeStage::fromJson(const QJsonObject& object) {
    std::vector<float> values;
    for (const QJsonValue& value : object.value(QStringLiteral("values")).toArray()) {
        values.push_back(static_cast<float>(value.toDouble()));
    }
    GradeStage stage;
    stage.correction = ColorCorrection::fromValues(values);
    stage.enabled = object.value(QStringLiteral("enabled")).toBool(true);
    stage.name = object.value(QStringLiteral("name")).toString();
    stage.parallel = object.value(QStringLiteral("parallel")).toBool();
    stage.curves = GradeCurves::fromJson(object.value(QStringLiteral("curves")).toObject());
    const QJsonObject lut = object.value(QStringLiteral("lut")).toObject();
    stage.lut.table = lut.isEmpty() ? nullptr : CubeLut::fromJson(lut.value(QStringLiteral("table")).toObject());
    if (stage.lut.table) {
        stage.lut.code = static_cast<LutCode>(std::clamp(lut.value(QStringLiteral("code")).toInt(), 0, 2));
        stage.lut.amount = std::clamp(static_cast<float>(lut.value(QStringLiteral("amount")).toDouble(1.0)), 0.0F, 1.0F);
    }
    stage.window = GradeWindow::fromJson(object.value(QStringLiteral("window")).toObject());
    stage.qualifier = GradeQualifier::fromJson(object.value(QStringLiteral("qualifier")).toObject());
    const QJsonObject keyed = object.value(QStringLiteral("keys")).toObject();
    for (int part = 0; part < GradeKeyedParts; ++part) {
        stage.keys[static_cast<std::size_t>(part)] = GradeKeys::fromJson(keyed.value(QLatin1String(PartIds[part])).toArray());
    }
    return stage;
}

bool ColorGrade::isActive() const {
    return enabled && std::any_of(stages.begin(), stages.end(), [](const GradeStage& stage) { return stage.isActive(); });
}

bool ColorGrade::isTimeDependent() const {
    return enabled && std::any_of(stages.begin(), stages.end(),
                                  [](const GradeStage& stage) { return stage.isActive() && (stage.hasKeys() || stage.window.isTimeDependent()); });
}

bool ColorGrade::isAnimated() const {
    return std::any_of(stages.begin(), stages.end(), [](const GradeStage& stage) { return stage.hasKeys() || stage.window.shape.isAnimated(); });
}

ColorGrade ColorGrade::at(std::int64_t frame) const {
    ColorGrade result;
    result.enabled = enabled;
    result.stages.clear();
    result.stages.reserve(stages.size());
    for (const GradeStage& stage : stages) {
        result.stages.push_back(stage.hasKeys() ? stage.at(frame) : stage);
    }
    return result;
}

EffectChain ColorGrade::chain(const GradeFrame& frame) const {
    if (std::any_of(stages.begin(), stages.end(), [](const GradeStage& stage) { return stage.hasKeys(); })) {
        return at(frame.context.sourceFrame).chain(frame);
    }
    EffectChain result;
    const bool key = frame.keyOf >= 0 && frame.keyOf < static_cast<int>(stages.size());
    if (!key && !isActive()) {
        return result;
    }
    for (std::size_t first = 0; first < stages.size();) {
        std::size_t end = first + 1;
        while (end < stages.size() && stages[end].parallel) {
            ++end;
        }
        if (key && static_cast<std::size_t>(frame.keyOf) < end) {
            const GradeStage& stage = stages[static_cast<std::size_t>(frame.keyOf)];
            if (!stage.isKeyed()) {
                result.append({EffectKernel::Fill, {1.0F, 1.0F, 1.0F, 1.0F}}); // everything
                return result;
            }
            stage.appendKey(&result, frame);
            result.append({EffectKernel::Push, {}});
            result.append({EffectKernel::Shuffle, {3.0F, 3.0F, 3.0F, 9.0F}}); // the mask as a grey picture
            return result;
        }
        std::vector<const GradeStage*> run;
        for (std::size_t i = first; enabled && i < end; ++i) {
            if (stages[i].isActive()) {
                run.push_back(&stages[i]);
            }
        }
        if (run.size() == 1) {
            run.front()->append(&result, frame);
        } else if (run.size() > 1) {
            const int input = result.slotCount();
            result.store(input);
            run.front()->append(&result, frame);
            for (std::size_t i = 1; i < run.size(); ++i) {
                result.append({EffectKernel::Push, {}}); // the sum so far
                result.load(input);
                result.append({EffectKernel::Push, {}});
                run[i]->append(&result, frame);
                result.append({EffectKernel::GradeSum, {}});
            }
        }
        first = end;
    }
    return result;
}

CubeLut::Handle ColorGrade::baked(const QString& name, int points, bool linear) const {
    ColorGrade everywhere = *this;
    for (GradeStage& stage : everywhere.stages) {
        stage.window = {};
        stage.qualifier.denoise = 0.0F; // no neighbours in a table
        stage.qualifier.blur = 0.0F;
    }
    QImage lattice = CubeLut::lattice(std::clamp(points, 2, CubeLut::MaximumPoints));
    const auto through = [linear, &lattice](float (*convert)(float, int)) {
        if (!linear) {
            return;
        }
        for (int y = 0; y < lattice.height(); ++y) {
            auto* row = reinterpret_cast<float*>(lattice.scanLine(y));
            for (int x = 0; x < lattice.width(); ++x) {
                for (int c = 0; c < 3; ++c) {
                    row[x * 4 + c] = convert(row[x * 4 + c], 1);
                }
            }
        }
    };
    through(&EffectKernels::gradeDecode);
    GradeFrame frame;
    frame.linear = linear;
    const EffectChain chain = everywhere.chain(frame);
    std::vector<QImage> tables;
    lattice = chain.applyReference(std::move(lattice), tables);
    through(&EffectKernels::gradeEncode);
    return CubeLut::fromLattice(name, std::clamp(points, 2, CubeLut::MaximumPoints), lattice,
                                linear ? QStringLiteral("Input and output: ACEScct curve, primaries of the working color space")
                                       : QStringLiteral("Input and output: the working color space"));
}

ColorGrade ColorGrade::before(int stage) const {
    auto count = static_cast<std::size_t>(std::clamp(stage, 0, static_cast<int>(stages.size()) - 1));
    while (count > 0 && stages[count].parallel) {
        --count;
    }
    ColorGrade result;
    result.enabled = enabled;
    if (count > 0) {
        result.stages.assign(stages.begin(), stages.begin() + static_cast<std::ptrdiff_t>(count));
    }
    return result;
}

ColorGrade ColorGrade::rescaled(const FrameRate& from, const FrameRate& to) const {
    ColorGrade result = *this;
    for (GradeStage& stage : result.stages) {
        stage.window.shape = stage.window.shape.rescaled(from, to);
        stage.moveKeys([&](KeyframeTrack& track) { track.rescale(from, to); });
    }
    return result;
}

ColorGrade ColorGrade::withKeysMoved(const std::function<std::int64_t(std::int64_t)>& place) const {
    ColorGrade result = *this;
    for (GradeStage& stage : result.stages) {
        stage.window.shape = stage.window.shape.withKeysMoved(place);
        stage.moveKeys([&](KeyframeTrack& track) { track.place(place); });
    }
    return result;
}

bool ColorGrade::isGrade(const QJsonObject& object) {
    return object.value(QStringLiteral("stages")).isArray() || object.value(QStringLiteral("values")).isArray();
}

QJsonObject ColorGrade::toJson() const {
    QJsonArray list;
    for (const GradeStage& stage : stages) {
        list.append(stage.toJson());
    }
    return {{QStringLiteral("stages"), list}, {QStringLiteral("enabled"), enabled}};
}

ColorGrade ColorGrade::fromJson(const QJsonObject& object) {
    ColorGrade grade;
    const QJsonArray list = object.value(QStringLiteral("stages")).toArray();
    grade.stages.clear();
    for (const QJsonValue& entry : list) {
        if (static_cast<int>(grade.stages.size()) < MaximumStages) {
            grade.stages.push_back(GradeStage::fromJson(entry.toObject()));
        }
    }
    if (grade.stages.empty()) {
        GradeStage stage = GradeStage::fromJson(object);
        stage.enabled = true; // there it was the switch of the grade
        grade.stages.push_back(std::move(stage));
    }
    grade.stages.front().parallel = false;
    grade.enabled = object.value(QStringLiteral("enabled")).toBool(true);
    return grade;
}
