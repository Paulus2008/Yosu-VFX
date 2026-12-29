#pragma once

#include "backend/Tracking/Model/MotionMatrix.h"

#include <vector>

// Where `count` pictures lie side by side, row by row: the motion of each from the
// whole picture into its cell. They keep their shape. `columns` 0: as many as rows;
// `gap`: the part of a cell that stays free; `aspect`: width / height of the picture.
std::vector<MotionMatrix> contactSheet(int count, int columns, float gap, float aspect);
