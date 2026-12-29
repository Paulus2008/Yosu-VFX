#include "WorkspacePage.h"

#include <QCoreApplication>

QString workspacePageName(WorkspacePage page) {
    switch (page) {
    case WorkspacePage::Edit: return QCoreApplication::translate("Workspace", "Edit");
    case WorkspacePage::Color: return QCoreApplication::translate("Workspace", "Color");
    case WorkspacePage::Effects: return QCoreApplication::translate("Workspace", "Effects");
    case WorkspacePage::Audio: return QCoreApplication::translate("Workspace", "Audio");
    }
    return {};
}

QString workspacePageId(WorkspacePage page) {
    switch (page) {
    case WorkspacePage::Edit: return QStringLiteral("edit");
    case WorkspacePage::Color: return QStringLiteral("color");
    case WorkspacePage::Effects: return QStringLiteral("effects");
    case WorkspacePage::Audio: return QStringLiteral("audio");
    }
    return {};
}

QString workspacePageIcon(WorkspacePage page) {
    return QStringLiteral(":/workspace/page-%1.svg").arg(workspacePageId(page));
}
