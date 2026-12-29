#pragma once

// Parts of edit_templates_transitions_tests, each a file of its own.
namespace edittests {

void testTransitions(); // every kind against its meaning, GPU against CPU, cost
void testTemplates();   // motion templates and title presets: graphs, reveals
void testTemplatePixels(); // GPU against CPU
void testTemplateFile();   // in the exported file

} // namespace edittests
