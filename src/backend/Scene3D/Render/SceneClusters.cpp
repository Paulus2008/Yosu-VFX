#include "SceneClusters.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

struct Cells { // from .. to, both included; to < from: none
    std::array<int, 3> from{};
    std::array<int, 3> to{};
};

int indexOf(float share, int count) {
    return std::clamp(static_cast<int>(std::floor(std::clamp(share, -1.0F, 2.0F) * static_cast<float>(count))), 0, count - 1);
}

// Begin and number of every cell, then what is in them. `cells`: by item.
void append(const std::vector<Cells>& cells, int slices, std::vector<std::uint32_t>* lists) {
    using namespace SceneClusters;
    const std::size_t count = static_cast<std::size_t>(Across) * Down * static_cast<std::size_t>(slices);
    const std::size_t base = lists->size();
    lists->resize(base + 2 * count, 0);
    const auto each = [&](auto&& visit) {
        for (std::size_t item = 0; item < cells.size(); ++item) {
            const Cells& c = cells[item];
            for (int z = c.from[2]; z <= c.to[2]; ++z) {
                for (int y = c.from[1]; y <= c.to[1]; ++y) {
                    for (int x = c.from[0]; x <= c.to[0]; ++x) {
                        visit(base + 2 * static_cast<std::size_t>((z * Down + y) * Across + x), static_cast<std::uint32_t>(item));
                    }
                }
            }
        }
    };
    each([&](std::size_t cell, std::uint32_t) { ++(*lists)[cell + 1]; });
    std::size_t next = lists->size();
    for (std::size_t cell = base; cell < base + 2 * count; cell += 2) {
        (*lists)[cell] = static_cast<std::uint32_t>(next);
        next += (*lists)[cell + 1];
        (*lists)[cell + 1] = 0;
    }
    lists->resize(next);
    each([&](std::size_t cell, std::uint32_t item) { (*lists)[(*lists)[cell] + (*lists)[cell + 1]++] = item; });
}

} // namespace

void SceneClusters::addLights(SceneFrameData* frame) {
    CameraBlock& camera = frame->camera;
    camera.display[1] = -1;
    if (frame->lights.size() <= FewLights) {
        return;
    }
    const float nearest = std::log2(std::max(frame->view.optics.nearClip, 1e-4F));
    const float farthest = std::log2(std::max(frame->view.optics.farClip, frame->view.optics.nearClip * 2.0F));
    camera.slices[0] = nearest;
    camera.slices[1] = static_cast<float>(Slices) / (farthest - nearest);
    const Mat4 view = viewMatrix(frame->view.cameraWorld);
    const Mat4 projection = projectionMatrix(frame->view.optics, frame->width, frame->height);
    std::vector<Cells> cells(frame->lights.size());
    const float unseen = Unseen / static_cast<float>(cells.size());
    for (std::size_t i = 0; i < cells.size(); ++i) {
        LightRecord& light = frame->lights[i];
        Cells& reached = cells[i];
        reached.to = {Across - 1, Down - 1, Slices - 1};
        const int kind = static_cast<int>(light.position[3]);
        if (kind == static_cast<int>(LightKind::Directional)) {
            continue;
        }
        float reach = std::sqrt(std::max({light.color[0], light.color[1], light.color[2], 0.0F}) / unseen);
        light.reach[0] = std::max(reach, 1e-3F);
        Vec3 centre{light.position[0], light.position[1], light.position[2]};
        if (kind == static_cast<int>(LightKind::Spot) && light.direction[3] > 0.1F) { // the ball around the cone
            const float cosine = light.direction[3];
            const float along = cosine < 0.7071F ? reach * cosine : reach / (2.0F * cosine);
            reach = cosine < 0.7071F ? reach * std::sqrt(1.0F - cosine * cosine) : along;
            centre = centre + Vec3{light.direction[0], light.direction[1], light.direction[2]} * along;
        }
        const Vec3 at = transformPoint(view, centre);
        const float low = std::max(-at.z - reach, 1e-4F);
        const float high = -at.z + reach;
        if (high <= low) { // behind the camera
            reached.to[2] = -1;
            continue;
        }
        const auto slice = [&](float distance) { return indexOf((std::log2(distance) - nearest) * camera.slices[1] / Slices, Slices); };
        reached.from[2] = slice(low);
        reached.to[2] = slice(high);
        for (int axis = 0; axis < 2; ++axis) {
            const float place = axis == 0 ? at.x : at.y;
            float first = 2.0F;
            float last = -1.0F;
            for (const float side : {place - reach, place + reach}) {
                for (const float distance : {low, high}) {
                    const float share = (projection.at(axis, axis) * side - projection.at(axis, 2) * distance) / distance * 0.5F + 0.5F;
                    first = std::min(first, share);
                    last = std::max(last, share);
                }
            }
            const int count = axis == 0 ? Across : Down;
            reached.from[static_cast<std::size_t>(axis)] = indexOf(first - 0.01F, count);
            reached.to[static_cast<std::size_t>(axis)] = last < 0.0F || first > 1.0F ? -1 : indexOf(last + 0.01F, count);
        }
    }
    camera.display[1] = static_cast<std::int32_t>(frame->lists.size());
    append(cells, Slices, &frame->lists);
}

std::int32_t SceneClusters::addVolumes(const SceneFrameData& frame, const std::vector<Mat4>& worlds, std::vector<std::uint32_t>* lists) {
    if (worlds.size() <= FewVolumes) {
        return -1;
    }
    const Mat4 clip = projectionMatrix(frame.view.optics, frame.width, frame.height) * viewMatrix(frame.view.cameraWorld);
    std::vector<Cells> cells(worlds.size());
    for (std::size_t i = 0; i < worlds.size(); ++i) {
        const Mat4 matrix = clip * worlds[i];
        std::array<float, 2> low{2.0F, 2.0F};
        std::array<float, 2> high{-1.0F, -1.0F};
        int before = 0; // corners in front of the camera
        for (int corner = 0; corner < 8; ++corner) {
            const Vec3 p{static_cast<float>(corner & 1), static_cast<float>((corner >> 1) & 1), static_cast<float>(corner >> 2)};
            std::array<float, 4> q{};
            for (int row = 0; row < 4; ++row) {
                q[static_cast<std::size_t>(row)] = matrix.at(row, 0) * p.x + matrix.at(row, 1) * p.y + matrix.at(row, 2) * p.z + matrix.at(row, 3);
            }
            if (q[3] <= 1e-4F) {
                continue;
            }
            ++before;
            for (std::size_t axis = 0; axis < 2; ++axis) {
                const float share = q[axis] / q[3] * 0.5F + 0.5F;
                low[axis] = std::min(low[axis], share);
                high[axis] = std::max(high[axis], share);
            }
        }
        cells[i].to = {Across - 1, Down - 1, 0};
        if (before == 0) {
            cells[i].to[2] = -1;
        } else if (before == 8) { // else it reaches around the camera
            for (std::size_t axis = 0; axis < 2; ++axis) {
                const int count = axis == 0 ? Across : Down;
                cells[i].from[axis] = indexOf(low[axis] - 0.01F, count);
                cells[i].to[axis] = high[axis] < 0.0F || low[axis] > 1.0F ? -1 : indexOf(high[axis] + 0.01F, count);
            }
        }
    }
    const auto base = static_cast<std::int32_t>(lists->size());
    append(cells, 1, lists);
    return base;
}
