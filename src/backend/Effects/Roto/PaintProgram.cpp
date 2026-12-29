#include "PaintProgram.h"

#include <algorithm>
#include <cmath>

namespace PaintProgram {

namespace {

constexpr double Pi = 3.14159265358979323846;

int sourceOf(const RotoStroke& stroke) {
    return stroke.tool == RotoStroke::Tool::Paint ? 0 : stroke.effectiveSource() == RotoStroke::Source::Painting ? 2 : 1;
}

// From a place of the stroke to that of its source, in heights of the format.
std::array<float, 6> matrixOf(const RotoStroke& stroke, double aspect) {
    if (stroke.tool != RotoStroke::Tool::Clone) {
        return {1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F};
    }
    const double angle = stroke.rotation * Pi / 180.0;
    const double scale = 1.0 / std::max(static_cast<double>(stroke.scale), 0.01);
    const double c = std::cos(angle) * scale;
    const double s = std::sin(angle) * scale;
    // Turned back and unscaled about the first point, then moved.
    const double x = stroke.points.front().x * aspect;
    const double y = stroke.points.front().y;
    return {static_cast<float>(c),  static_cast<float>(s), static_cast<float>(x - c * x - s * y + stroke.offsetX * aspect),
            static_cast<float>(-s), static_cast<float>(c), static_cast<float>(y + s * x - c * y + stroke.offsetY)};
}

bool isIdentity(const std::array<float, 6>& m) { return m == std::array<float, 6>{1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F}; }

struct Piece {
    int stroke = 0;
    std::size_t vertex = 0;
    std::size_t edges = 0;
    float x0 = 0.0F, y0 = 0.0F, x1 = 0.0F, y1 = 0.0F; // with the brush
};

} // namespace

std::vector<Pass> passesOf(const std::vector<RotoStroke>& strokes) {
    std::vector<Pass> passes;
    for (const RotoStroke& stroke : strokes) {
        const int from = sourceOf(stroke);
        const bool follow = stroke.follow && stroke.effectiveOffset() != 0;
        // What copies the painting needs all before it done.
        bool joins = !passes.empty() && from != 2;
        if (joins && from == 1) {
            const Pass& last = passes.back();
            joins = last.source == RotoStroke::Source::Painting ||
                    (last.source == stroke.effectiveSource() && last.frameOffset == stroke.effectiveOffset() && last.follow == follow);
        }
        if (!joins) {
            passes.emplace_back();
        }
        if (from == 1) {
            passes.back().source = stroke.effectiveSource();
            passes.back().frameOffset = stroke.effectiveOffset();
            passes.back().follow = follow;
        }
        passes.back().strokes.push_back(stroke);
    }
    return passes;
}

std::vector<float> build(const std::vector<RotoStroke>& strokes, double aspect) {
    std::vector<Piece> pieces;
    std::vector<float> vertices;
    float left = 1e30F, top = 1e30F, right = -1e30F, bottom = -1e30F;
    const auto a = static_cast<float>(aspect);
    for (std::size_t s = 0; s < strokes.size(); ++s) {
        const std::vector<RotoStroke::Point>& points = strokes[s].points;
        const std::size_t edges = std::max<std::size_t>(points.size(), 2) - 1; // a dot is an edge without length
        const std::size_t base = vertices.size();
        for (std::size_t i = 0; i <= edges; ++i) {
            const RotoStroke::Point& p = points[std::min(i, points.size() - 1)];
            vertices.insert(vertices.end(), {p.x, p.y, p.pressure});
        }
        for (std::size_t first = 0; first < edges; first += EdgesPerPiece) {
            Piece piece{static_cast<int>(s), base + first * 3, std::min<std::size_t>(EdgesPerPiece, edges - first), 1e30F, 1e30F, -1e30F, -1e30F};
            for (std::size_t i = first; i <= first + piece.edges; ++i) {
                const float* v = &vertices[base + i * 3];
                // A pixel more for the soft edge, at 100 lines and up.
                const float reach = 0.5F * strokes[s].size * v[2] + 0.01F;
                piece.x0 = std::min(piece.x0, v[0] - reach / a);
                piece.x1 = std::max(piece.x1, v[0] + reach / a);
                piece.y0 = std::min(piece.y0, v[1] - reach);
                piece.y1 = std::max(piece.y1, v[1] + reach);
            }
            left = std::min(left, piece.x0);
            right = std::max(right, piece.x1);
            top = std::min(top, piece.y0);
            bottom = std::max(bottom, piece.y1);
            pieces.push_back(piece);
        }
    }
    if (pieces.empty()) {
        left = top = 0.0F;
        right = bottom = 1.0F;
    }
    const float width = right - left;
    const float height = bottom - top;
    const auto cellsFor = [&pieces](float length) { // about 1/64 of the picture, fewer for few pieces
        const int most = pieces.size() < 4 ? 8 : MaximumCells;
        return std::clamp(static_cast<int>(std::ceil(length * MaximumCells)), 1, most);
    };
    const int columns = cellsFor(width);
    const int rows = cellsFor(height);
    std::vector<std::vector<int>> cells(static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows));
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        const auto cell = [](float at, float origin, float length, int count) {
            return std::clamp(static_cast<int>(std::floor((at - origin) / length * static_cast<float>(count))), 0, count - 1);
        };
        // One cell around for the rounding of the shader.
        const int x0 = std::max(0, cell(pieces[i].x0, left, width, columns) - (columns > 1 ? 1 : 0));
        const int x1 = std::min(columns - 1, cell(pieces[i].x1, left, width, columns) + 1);
        const int y0 = std::max(0, cell(pieces[i].y0, top, height, rows) - (rows > 1 ? 1 : 0));
        const int y1 = std::min(rows - 1, cell(pieces[i].y1, top, height, rows) + 1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                cells[static_cast<std::size_t>(y) * static_cast<std::size_t>(columns) + static_cast<std::size_t>(x)].push_back(static_cast<int>(i));
            }
        }
    }
    const std::size_t pieceBase = Header + strokes.size() * StrokeFloats;
    const std::size_t vertexBase = pieceBase + pieces.size() * PieceFloats;
    const std::size_t cellBase = vertexBase + vertices.size();
    std::vector<float> p{static_cast<float>(strokes.size()), static_cast<float>(columns), static_cast<float>(rows), left, top, width, height,
                         static_cast<float>(cellBase)};
    for (const RotoStroke& s : strokes) {
        const std::array<float, 6> matrix = matrixOf(s, aspect);
        p.insert(p.end(), {0.5F * s.size, std::clamp(s.hardness, 0.0F, 1.0F), std::clamp(s.opacity, 0.0F, 1.0F), static_cast<float>(s.blend),
                           s.colour[0], s.colour[1], s.colour[2], static_cast<float>(sourceOf(s)), isIdentity(matrix) ? 0.0F : 1.0F});
        p.insert(p.end(), matrix.begin(), matrix.end());
    }
    for (const Piece& piece : pieces) {
        p.insert(p.end(), {static_cast<float>(piece.stroke), static_cast<float>(vertexBase + piece.vertex), static_cast<float>(piece.edges)});
    }
    p.insert(p.end(), vertices.begin(), vertices.end());
    std::size_t entry = cellBase + cells.size() * 2;
    for (const std::vector<int>& cell : cells) {
        p.insert(p.end(), {static_cast<float>(entry), static_cast<float>(cell.size())});
        entry += cell.size();
    }
    for (const std::vector<int>& cell : cells) {
        for (const int piece : cell) {
            p.push_back(static_cast<float>(pieceBase + static_cast<std::size_t>(piece) * PieceFloats));
        }
    }
    return p;
}

bool isValid(const std::vector<float>& p) {
    const auto within = [&p](double first, double count) {
        return first >= 0.0 && count >= 0.0 && first + count <= static_cast<double>(p.size());
    };
    if (p.size() < Header || !(p[1] >= 1.0F) || !(p[2] >= 1.0F) || !within(Header, static_cast<double>(p[0]) * StrokeFloats) ||
        !within(p[7], static_cast<double>(p[1]) * p[2] * 2.0)) {
        return false;
    }
    const auto cells = static_cast<std::size_t>(p[1]) * static_cast<std::size_t>(p[2]);
    for (std::size_t c = 0; c < cells; ++c) {
        const float* cell = &p[static_cast<std::size_t>(p[7]) + c * 2];
        if (!within(cell[0], cell[1])) {
            return false;
        }
        for (std::size_t i = 0; i < static_cast<std::size_t>(cell[1]); ++i) {
            const float at = p[static_cast<std::size_t>(cell[0]) + i];
            if (!within(at, PieceFloats)) {
                return false;
            }
            const float* piece = &p[static_cast<std::size_t>(at)];
            if (!(piece[0] >= 0.0F && piece[0] < p[0]) || !within(piece[1], (static_cast<double>(piece[2]) + 1.0) * 3.0)) {
                return false;
            }
        }
    }
    return true;
}

void place(std::vector<float>* parameters, const std::array<float, 4>& f, const std::array<float, 2>& size) {
    std::vector<float>& p = *parameters;
    p[3] = p[3] * f[2] + f[0];
    p[4] = p[4] * f[3] + f[1];
    p[5] *= f[2];
    p[6] *= f[3];
    const auto strokes = static_cast<std::size_t>(p[0]);
    // The place of the format in heights of the picture.
    const float x = f[0] * size[0] / size[1];
    const float y = f[1];
    for (std::size_t s = 0; s < strokes; ++s) {
        float* stroke = &p[Header + s * StrokeFloats];
        stroke[Radius] *= f[3];
        float* m = stroke + Matrix;
        m[2] = m[2] * f[3] + x - m[0] * x - m[1] * y;
        m[5] = m[5] * f[3] + y - m[3] * x - m[4] * y;
    }
    // Pieces lie between the strokes and the vertices.
    const std::size_t pieceBase = Header + strokes * StrokeFloats;
    if (pieceBase >= static_cast<std::size_t>(p[7])) {
        return;
    }
    const auto vertexBase = static_cast<std::size_t>(p[pieceBase + 1]);
    for (std::size_t v = vertexBase; v + 2 < static_cast<std::size_t>(p[7]); v += 3) {
        p[v] = p[v] * f[2] + f[0];
        p[v + 1] = p[v + 1] * f[3] + f[1];
    }
}

} // namespace PaintProgram
