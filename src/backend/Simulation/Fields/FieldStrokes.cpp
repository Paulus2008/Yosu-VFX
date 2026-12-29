#include "FieldStrokes.h"

#include "backend/Concurrency/Parallel.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>

namespace {

// Numbers one after the other; false: there is none.
class Numbers final {
public:
    explicit Numbers(std::string_view text) : at_(text.data()), end_(text.data() + text.size()) {}
    bool next(float* out) {
        while (at_ != end_ && *at_ == ' ') {
            ++at_;
        }
        const auto [end, state] = std::from_chars(at_, end_, *out);
        at_ = end;
        return state == std::errc() && std::isfinite(*out);
    }

private:
    const char* at_;
    const char* end_;
};

template <typename Each>
void split(std::string_view text, char by, Each&& each) {
    while (!text.empty()) {
        const std::size_t end = std::min(text.find(by), text.size());
        each(text.substr(0, end));
        text.remove_prefix(std::min(end + 1, text.size()));
    }
}

void write(std::string& out, float value) {
    char text[24];
    const int length = std::snprintf(text, sizeof text, "%.5g", static_cast<double>(value));
    out.append(text, static_cast<std::size_t>(std::max(length, 0)));
}

struct Box {
    Vec3 low{1e30F, 1e30F, 1e30F};
    Vec3 high{-1e30F, -1e30F, -1e30F};
    void add(const Vec3& p, float radius) {
        low = {std::min(low.x, p.x - radius), std::min(low.y, p.y - radius), std::min(low.z, p.z - radius)};
        high = {std::max(high.x, p.x + radius), std::max(high.y, p.y + radius), std::max(high.z, p.z + radius)};
    }
    void cut(const Vec3& a, const Vec3& b) {
        low = {std::max(low.x, a.x), std::max(low.y, a.y), std::max(low.z, a.z)};
        high = {std::min(high.x, b.x), std::min(high.y, b.y), std::min(high.z, b.z)};
    }
    bool isEmpty() const { return !(low.x < high.x && low.y < high.y && low.z < high.z); }
};
float axisOf(const Vec3& v, int axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }

} // namespace

FieldStrokes FieldStrokes::parse(const std::string& text) {
    FieldStrokes made;
    split(text, ';', [&](std::string_view part) {
        const std::size_t bar = part.find('|');
        if (bar == std::string_view::npos) {
            return;
        }
        FieldStroke stroke;
        float erases = 0.0F;
        Numbers head(part.substr(0, bar));
        if (!head.next(&stroke.radius) || !head.next(&stroke.strength) || !head.next(&stroke.softness) || !head.next(&erases) || !(stroke.radius > 0.0F)) {
            return;
        }
        stroke.softness = std::clamp(stroke.softness, 0.0F, 1.0F);
        stroke.erases = erases != 0.0F;
        split(part.substr(bar + 1), ',', [&stroke](std::string_view place) {
            Numbers numbers(place);
            Vec3 p;
            if (stroke.points.size() < FieldStroke::MostPoints && numbers.next(&p.x) && numbers.next(&p.y) && numbers.next(&p.z)) {
                stroke.points.push_back(p);
            }
        });
        if (!stroke.points.empty()) {
            made.strokes.push_back(std::move(stroke));
        }
    });
    return made;
}

std::string FieldStrokes::text() const {
    std::string out;
    for (const FieldStroke& stroke : strokes) {
        for (const float value : {stroke.radius, stroke.strength, stroke.softness}) {
            write(out, value);
            out += ' ';
        }
        out += stroke.erases ? "1|" : "0|";
        for (std::size_t i = 0; i < stroke.points.size(); ++i) {
            out += i > 0 ? "," : "";
            write(out, stroke.points[i].x);
            out += ' ';
            write(out, stroke.points[i].y);
            out += ' ';
            write(out, stroke.points[i].z);
        }
        out += ';';
    }
    return out;
}

PaintedField FieldStrokes::painted(const Vec3& low, const Vec3& high, float cell, bool vectors) const {
    PaintedField field;
    Box all;
    for (const FieldStroke& stroke : strokes) {
        for (const Vec3& p : stroke.points) {
            if (!stroke.erases) {
                all.add(p, stroke.radius);
            }
        }
    }
    all.cut(low, high);
    if (all.isEmpty() || !(cell > 0.0F)) {
        return field;
    }
    const auto samples = [&](float edge) {
        std::int64_t count = 1;
        for (int axis = 0; axis < 3; ++axis) {
            field.size[static_cast<std::size_t>(axis)] = static_cast<std::int32_t>(std::ceil((axisOf(all.high, axis) - axisOf(all.low, axis)) / edge - 1e-3F)) + 1;
            field.size[static_cast<std::size_t>(axis)] = std::max(field.size[static_cast<std::size_t>(axis)], 2);
            count *= field.size[static_cast<std::size_t>(axis)];
        }
        return count;
    };
    while (samples(cell) * (vectors ? 3 : 1) > MostSamples) {
        cell *= 1.25F;
    }
    field.origin = all.low;
    field.cell = cell;
    field.parts = vectors ? 3 : 1;
    const auto rowLength = static_cast<std::size_t>(field.size[0]);
    const std::size_t slice = rowLength * static_cast<std::size_t>(field.size[1]);
    const std::size_t whole = slice * static_cast<std::size_t>(field.size[2]);
    field.values.assign(whole * static_cast<std::size_t>(field.parts), 0.0F);

    parallelFor(field.size[2], [&](int from, int to) {
        std::vector<float> share(slice);  // of the stroke, in a slice
        std::vector<Vec3> toward(vectors ? slice : 0);
        for (int z = from; z < to; ++z) {
            for (const FieldStroke& stroke : strokes) {
                const float inner = stroke.radius * (1.0F - stroke.softness);
                const float rim = std::max(stroke.radius - inner, 1e-6F);
                int firstRow = field.size[1];
                int lastRow = -1;
                for (std::size_t s = 0; s < std::max<std::size_t>(stroke.points.size() - 1, 1); ++s) {
                    const Vec3 a = stroke.points[s];
                    const Vec3 way = stroke.points[std::min(s + 1, stroke.points.size() - 1)] - a;
                    const float squared = dot(way, way);
                    const Vec3 along = squared > 1e-12F ? way * (1.0F / std::sqrt(squared)) : Vec3{};
                    Box near;
                    near.add(a, stroke.radius);
                    near.add(a + way, stroke.radius);
                    const float height = field.origin.z + static_cast<float>(z) * cell;
                    if (height < near.low.z || height > near.high.z) {
                        continue;
                    }
                    const auto firstOf = [&](float edge, float start) { return std::max(static_cast<int>(std::ceil((edge - start) / cell)), 0); };
                    const int x0 = firstOf(near.low.x, field.origin.x);
                    const int y0 = firstOf(near.low.y, field.origin.y);
                    const int x1 = std::min(static_cast<int>(std::floor((near.high.x - field.origin.x) / cell)), field.size[0] - 1);
                    const int y1 = std::min(static_cast<int>(std::floor((near.high.y - field.origin.y) / cell)), field.size[1] - 1);
                    if (x0 > x1 || y0 > y1) {
                        continue;
                    }
                    for (int y = std::min(y0, firstRow); y <= std::max(y1, lastRow); ++y) { // rows it has not touched yet
                        if (y < firstRow || y > lastRow) {
                            std::fill_n(share.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * rowLength), rowLength, 0.0F);
                        }
                    }
                    firstRow = std::min(firstRow, y0);
                    lastRow = std::max(lastRow, y1);
                    for (int y = y0; y <= y1; ++y) {
                        for (int x = x0; x <= x1; ++x) {
                            const Vec3 p = field.origin + Vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)} * cell;
                            const float t = squared > 1e-12F ? std::clamp(dot(p - a, way) / squared, 0.0F, 1.0F) : 0.0F;
                            const float fade = std::clamp((stroke.radius - length(p - a - way * t)) / rim, 0.0F, 1.0F);
                            const float own = fade * fade * (3.0F - 2.0F * fade);
                            const std::size_t at = static_cast<std::size_t>(y) * rowLength + static_cast<std::size_t>(x);
                            if (own > share[at]) {
                                share[at] = own;
                                if (vectors) {
                                    toward[at] = along;
                                }
                            }
                        }
                    }
                }
                const float strength = stroke.erases ? 0.0F : stroke.strength;
                for (int y = firstRow; y <= lastRow; ++y) {
                    for (std::size_t x = 0; x < rowLength; ++x) {
                        const std::size_t at = static_cast<std::size_t>(y) * rowLength + x;
                        if (!(share[at] > 0.0F)) {
                            continue;
                        }
                        const std::size_t cellAt = static_cast<std::size_t>(z) * slice + at;
                        for (int part = 0; part < field.parts; ++part) {
                            float& value = field.values[static_cast<std::size_t>(part) * whole + cellAt];
                            const float wanted = vectors ? strength * axisOf(toward[at], part) : strength;
                            value += (wanted - value) * share[at];
                        }
                    }
                }
            }
        }
    });
    return field;
}

Vec3 PaintedField::at(const float* values, const Vec3& origin, float cell, const std::int32_t size[3], bool vectors, const Vec3& point) {
    const Vec3 local = (point - origin) * (1.0F / cell);
    int base[3];
    float t[3];
    for (int axis = 0; axis < 3; ++axis) {
        const float place = axisOf(local, axis);
        if (!(place >= 0.0F) || place > static_cast<float>(size[axis] - 1)) {
            return {};
        }
        base[axis] = static_cast<int>(place);
        t[axis] = place - static_cast<float>(base[axis]);
    }
    const auto partAt = [&](int part) {
        const std::size_t first = static_cast<std::size_t>(part) * static_cast<std::size_t>(size[0]) * static_cast<std::size_t>(size[1]) * static_cast<std::size_t>(size[2]);
        float sum = 0.0F;
        for (int i = 0; i < 8; ++i) {
            const int o[3] = {i & 1, (i >> 1) & 1, i >> 2};
            float weight = 1.0F;
            int p[3];
            for (int axis = 0; axis < 3; ++axis) {
                weight *= o[axis] ? t[axis] : 1.0F - t[axis];
                p[axis] = std::min(base[axis] + o[axis], size[axis] - 1);
            }
            sum += weight * values[first + static_cast<std::size_t>(p[0]) + static_cast<std::size_t>(size[0]) * (static_cast<std::size_t>(p[1]) + static_cast<std::size_t>(size[1]) * static_cast<std::size_t>(p[2]))];
        }
        return sum;
    };
    const float x = partAt(0);
    return vectors ? Vec3{x, partAt(1), partAt(2)} : Vec3{x, x, x};
}
