#pragma once

#include <QString>

#include <array>

// Pages of the bottom area, chosen in the page bar. The viewer and the side
// panels stay; only the bottom area changes.
enum class WorkspacePage {
    Edit,    // timeline
    Color,   // primary grade
    Effects, // effect library and stack
    Audio    // audio mixer and music editor
};

constexpr std::array<WorkspacePage, 4> workspacePages{
    WorkspacePage::Edit, WorkspacePage::Color, WorkspacePage::Effects, WorkspacePage::Audio};

QString workspacePageName(WorkspacePage page);
// Stable id: object names, settings and icon files (":/workspace/page-<id>.svg").
QString workspacePageId(WorkspacePage page);
QString workspacePageIcon(WorkspacePage page);
