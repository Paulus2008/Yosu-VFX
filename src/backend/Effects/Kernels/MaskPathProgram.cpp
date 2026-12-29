#include "MaskPathProgram.h"

#include "backend/Effects/Stack/MathCurve.h"

#include <algorithm>

namespace MaskPathProgram {

std::vector<float> build(const std::vector<BezierPath>& moments, const Settings& settings, const QSize& size) {
    struct Outline {
        std::vector<BezierPath::Vertex> vertices;
        std::vector<float> feather;
        ShapeCombine combine = ShapeCombine::Add;
        float halfStroke = 0.0F;
        std::size_t chunks() const { return (vertices.size() - 1 + EdgesPerChunk - 1) / EdgesPerChunk; }
    };
    std::vector<Outline> outlines;
    std::size_t chunkCount = 0;
    std::size_t vertexCount = 0;
    // Half the accuracy of every moment is not seen in their mean.
    const float tolerance = moments.size() > 1 ? 0.2F : 0.1F;
    for (const BezierPath& path : moments) {
        for (std::size_t i = 0; i < path.shapes.size(); ++i) {
            Outline outline;
            outline.vertices = path.flatten(i, size, tolerance, &outline.feather);
            outline.combine = path.shapes[i].combine;
            outline.halfStroke = path.shapes[i].closed ? 0.0F : std::max(settings.strokeWidth, 1.0F) * 0.5F;
            if (outline.vertices.size() < 2) {
                continue; // a shape has as many points at every moment
            }
            chunkCount += outline.chunks();
            vertexCount += outline.vertices.size();
            outlines.push_back(std::move(outline));
        }
    }
    const std::size_t chunkBase = Header + outlines.size() * ShapeFloats;
    const std::size_t vertexBase = chunkBase + chunkCount * ChunkFloats;
    const std::size_t curve = vertexBase + vertexCount * VertexFloats;
    std::vector<float> p(curve);
    p[0] = static_cast<float>(outlines.size() / moments.size());
    p[5] = static_cast<float>(moments.size());
    p[1] = settings.feather;
    p[6] = settings.offset;
    p[2] = settings.invert ? 1.0F : 0.0F;
    p[3] = settings.opacity;
    p[4] = static_cast<float>(curve);
    std::size_t chunk = chunkBase;
    std::size_t vertex = vertexBase;
    for (std::size_t i = 0; i < outlines.size(); ++i) {
        const Outline& outline = outlines[i];
        float* shape = &p[Header + i * ShapeFloats];
        shape[0] = static_cast<float>(chunk);
        shape[1] = static_cast<float>(outline.chunks());
        shape[2] = static_cast<float>(static_cast<int>(outline.combine));
        shape[3] = outline.halfStroke;
        const std::size_t edges = outline.vertices.size() - 1;
        for (std::size_t first = 0; first < edges; first += EdgesPerChunk) {
            const std::size_t count = std::min<std::size_t>(EdgesPerChunk, edges - first);
            float* box = &p[chunk];
            box[0] = static_cast<float>(vertex + first * VertexFloats);
            box[1] = static_cast<float>(count);
            box[2] = box[4] = outline.vertices[first][0];
            box[3] = box[5] = outline.vertices[first][1];
            for (std::size_t k = first; k <= first + count; ++k) {
                box[2] = std::min(box[2], outline.vertices[k][0]);
                box[3] = std::min(box[3], outline.vertices[k][1]);
                box[4] = std::max(box[4], outline.vertices[k][0]);
                box[5] = std::max(box[5], outline.vertices[k][1]);
            }
            chunk += ChunkFloats;
        }
        for (std::size_t v = 0; v < outline.vertices.size(); ++v) {
            p[vertex++] = outline.vertices[v][0];
            p[vertex++] = outline.vertices[v][1];
            p[vertex++] = outline.feather[v];
        }
    }
    if (settings.falloff.empty()) {
        p.insert(p.end(), {0.0F, 1.0F, 0.0F});
    } else {
        p.insert(p.end(), settings.falloff.begin(), settings.falloff.end());
    }
    return p;
}

bool isValid(const std::vector<float>& p) {
    const auto within = [&p](float first, float count) {
        return first >= 0.0F && count >= 0.0F &&
               static_cast<double>(first) + static_cast<double>(count) <= static_cast<double>(p.size());
    };
    if (p.size() < Header || !(p[5] >= 1.0F) || !within(Header, p[0] * p[5] * ShapeFloats) ||
        !within(p[4], MathCurve::HeaderFloats)) {
        return false;
    }
    const float length = p[static_cast<std::size_t>(p[4])];
    if (length < 0.0F || length > static_cast<float>(MathCurve::MaximumProgramFloats) ||
        !within(p[4] + MathCurve::HeaderFloats, length)) {
        return false;
    }
    for (std::size_t i = 0; i < static_cast<std::size_t>(p[0] * p[5]); ++i) {
        const float* shape = &p[Header + i * ShapeFloats];
        if (!within(shape[0], shape[1] * ChunkFloats)) {
            return false;
        }
        for (std::size_t c = 0; c < static_cast<std::size_t>(shape[1]); ++c) {
            const float* box = &p[static_cast<std::size_t>(shape[0]) + c * ChunkFloats];
            if (!within(box[0], (box[1] + 1.0F) * VertexFloats)) {
                return false;
            }
        }
    }
    return true;
}

void place(std::vector<float>* parameters, const std::array<float, 4>& format) {
    std::vector<float>& p = *parameters;
    const auto move = [&](std::size_t at) {
        p[at] = p[at] * format[2] + format[0];
        p[at + 1] = p[at + 1] * format[3] + format[1];
    };
    // Shapes, chunks, vertices, falloff: one behind the other.
    const auto shapes = static_cast<std::size_t>(p[0] * p[5]);
    std::size_t chunks = 0;
    for (std::size_t shape = 0; shape < shapes; ++shape) {
        chunks += static_cast<std::size_t>(p[Header + shape * ShapeFloats + 1]);
    }
    const std::size_t firstChunk = Header + shapes * ShapeFloats;
    const std::size_t firstVertex = firstChunk + chunks * ChunkFloats;
    for (std::size_t chunk = firstChunk; chunk < firstVertex; chunk += ChunkFloats) {
        move(chunk + 2);
        move(chunk + 4);
    }
    for (std::size_t vertex = firstVertex; vertex + 2 < static_cast<std::size_t>(p[4]); vertex += VertexFloats) {
        move(vertex);
        p[vertex + 2] *= format[3];
    }
}

} // namespace MaskPathProgram
