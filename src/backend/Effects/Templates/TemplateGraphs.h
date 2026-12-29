#pragma once

#include "GraphWriter.h"

#include <QCoreApplication>

// Parts of StackTemplates, a file each. `write` returns the node into Media Out.
namespace TemplateGraphs {

struct Template {
    const char* id;
    const char* name; // both translated in the context "Templates"
    const char* note;
    int (*write)(GraphWriter&);
    bool look = false;      // changes a picture: nothing without one
    bool contained = false; // comes as one VFX Subnet, open it to change it
};

const std::vector<Template>& titles();
const std::vector<Template>& credits();
const std::vector<Template>& documentary();
const std::vector<Template>& thriller();
const std::vector<Template>& blockbuster();
const std::vector<Template>& heroShots();
const std::vector<Template>& water();
const std::vector<Template>& showcases();
const std::vector<Template>& lowerThirds();
const std::vector<Template>& callouts();
const std::vector<Template>& splitScreens();
const std::vector<Template>& safeZones();
const std::vector<Template>& frames();
const std::vector<Template>& sciFi();
const std::vector<Template>& music();

int shatterTitle(GraphWriter& w); // one of titles()
// Of documentary() and lowerThirds().
int mapZoom(GraphWriter& w);
int evidenceWall(GraphWriter& w);
int chapterCard(GraphWriter& w);
int glassLowerThird(GraphWriter& w);
int studioIntro(GraphWriter& w); // one of sciFi(); the studio demo plays it

inline QString tr(const char* text) { return QCoreApplication::translate("Templates", text); }

} // namespace TemplateGraphs
