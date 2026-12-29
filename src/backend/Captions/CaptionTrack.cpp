#include "CaptionTrack.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <limits>

int CaptionTrack::at(std::int64_t frame) const noexcept {
    const auto next = std::upper_bound(captions.begin(), captions.end(), frame, [](std::int64_t value, const Caption& caption) { return value < caption.start; });
    return next != captions.begin() && frame < (next - 1)->end ? static_cast<int>(next - captions.begin()) - 1 : -1;
}

void CaptionTrack::settle() {
    std::stable_sort(captions.begin(), captions.end(), [](const Caption& a, const Caption& b) { return a.start < b.start; });
    for (std::size_t i = 0; i < captions.size(); ++i) {
        captions[i].start = std::max<std::int64_t>(0, captions[i].start);
        if (i + 1 < captions.size()) {
            captions[i].end = std::min(captions[i].end, std::max(captions[i].start, captions[i + 1].start));
        }
    }
    captions.erase(std::remove_if(captions.begin(), captions.end(), [](const Caption& c) { return c.end <= c.start; }), captions.end());
}

void CaptionTrack::rescale(const FrameRate& from, const FrameRate& to) {
    for (Caption& caption : captions) {
        caption.start = from.rescaleFrames(caption.start, to);
        caption.end = std::max(caption.start + 1, from.rescaleFrames(caption.end, to));
    }
    settle();
}

void CaptionTrack::take(const TimedTexts& texts, const FrameRate& rate, double offset) {
    captions.clear();
    captions.reserve(texts.size());
    const double perSecond = static_cast<double>(rate.num) / static_cast<double>(rate.den);
    const auto frameOf = [&](double seconds) {
        return static_cast<std::int64_t>(std::llround(std::clamp((seconds - offset) * perSecond, 0.0, static_cast<double>(std::numeric_limits<int>::max()))));
    };
    for (const TimedText& text : texts) {
        const std::int64_t start = frameOf(text.start);
        if (text.end > offset) {
            captions.push_back({start, std::max(start + 1, frameOf(text.end)), text.text});
        }
    }
    settle();
}

TimedTexts CaptionTrack::texts(const FrameRate& rate, std::int64_t frames) const {
    TimedTexts result;
    const double frame = static_cast<double>(rate.den) / static_cast<double>(rate.num);
    for (const Caption& caption : captions) {
        if (caption.start < frames && !caption.text.trimmed().isEmpty()) {
            result.push_back({static_cast<double>(caption.start) * frame, static_cast<double>(std::min(caption.end, frames)) * frame, caption.text});
        }
    }
    return result;
}

QJsonObject CaptionTrack::toJson() const {
    QJsonArray list;
    for (const Caption& caption : captions) {
        list.append(QJsonArray{static_cast<double>(caption.start), static_cast<double>(caption.end), caption.text});
    }
    const QJsonObject look{{QStringLiteral("font"), style.font},           {QStringLiteral("size"), style.size},
                           {QStringLiteral("bold"), style.bold},           {QStringLiteral("italic"), style.italic},
                           {QStringLiteral("alignment"), style.alignment}, {QStringLiteral("place"), static_cast<int>(style.place)},
                           {QStringLiteral("margin"), style.margin},       {QStringLiteral("colour"), QJsonArray{style.colour[0], style.colour[1], style.colour[2]}},
                           {QStringLiteral("outline"), style.outline},     {QStringLiteral("shadow"), style.shadow},
                           {QStringLiteral("box"), style.box},             {QStringLiteral("lineLength"), style.lineLength}};
    return {{QStringLiteral("captions"), list}, {QStringLiteral("style"), look}, {QStringLiteral("language"), language}, {QStringLiteral("shown"), shown}};
}

CaptionTrack CaptionTrack::fromJson(const QJsonObject& json) {
    CaptionTrack track;
    for (const QJsonValue& value : json.value(QStringLiteral("captions")).toArray()) {
        const QJsonArray entry = value.toArray();
        constexpr double Last = std::numeric_limits<int>::max();
        track.captions.push_back({static_cast<std::int64_t>(std::clamp(entry.at(0).toDouble(), 0.0, Last)),
                                  static_cast<std::int64_t>(std::clamp(entry.at(1).toDouble(), 0.0, Last)), entry.at(2).toString()});
    }
    track.settle();
    const QJsonObject look = json.value(QStringLiteral("style")).toObject();
    CaptionStyle& style = track.style;
    const auto number = [&look](const char* name, float fallback, float lowest, float highest) {
        return std::clamp(static_cast<float>(look.value(QLatin1String(name)).toDouble(fallback)), lowest, highest);
    };
    style.font = look.value(QStringLiteral("font")).toString();
    style.size = number("size", style.size, 10.0F, 400.0F);
    style.bold = look.value(QStringLiteral("bold")).toBool(style.bold);
    style.italic = look.value(QStringLiteral("italic")).toBool(style.italic);
    style.alignment = std::clamp(look.value(QStringLiteral("alignment")).toInt(style.alignment), 0, 2);
    style.place = static_cast<CaptionStyle::Place>(std::clamp(look.value(QStringLiteral("place")).toInt(0), 0, 2));
    style.margin = number("margin", style.margin, 0.0F, 500.0F);
    const QJsonArray colour = look.value(QStringLiteral("colour")).toArray();
    for (int i = 0; i < 3 && colour.size() == 3; ++i) {
        style.colour[static_cast<std::size_t>(i)] = std::clamp(static_cast<float>(colour.at(i).toDouble()), 0.0F, 100.0F);
    }
    style.outline = number("outline", style.outline, 0.0F, 40.0F);
    style.shadow = number("shadow", style.shadow, 0.0F, 1.0F);
    style.box = number("box", style.box, 0.0F, 1.0F);
    style.lineLength = std::clamp(look.value(QStringLiteral("lineLength")).toInt(style.lineLength), 10, 200);
    track.language = json.value(QStringLiteral("language")).toString(track.language);
    track.shown = json.value(QStringLiteral("shown")).toBool(track.shown);
    return track;
}
