#include "ContactSheet.h"

#include <algorithm>
#include <cmath>

std::vector<MotionMatrix> contactSheet(int count, int columns, float gap, float aspect) {
    std::vector<MotionMatrix> cells;
    if (count < 1) {
        return cells;
    }
    cells.reserve(static_cast<std::size_t>(count));
    const int across = std::min(count, columns > 0 ? columns : static_cast<int>(std::ceil(std::sqrt(count))));
    const int down = (count + across - 1) / across;
    // Motion space: heights of the picture around its centre.
    const double width = static_cast<double>(aspect) / across;
    const double height = 1.0 / down;
    MotionParameters cell;
    cell.scaleX = cell.scaleY = (1.0 - static_cast<double>(gap)) / std::max(across, down);
    for (int index = 0; index < count; ++index) {
        const int row = index / across;
        cell.tx = (index - row * across + 0.5) * width - 0.5 * static_cast<double>(aspect);
        cell.ty = (row + 0.5) * height - 0.5;
        cells.push_back(cell.matrix());
    }
    return cells;
}
