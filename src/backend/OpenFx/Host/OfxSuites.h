#pragma once

#include "third_party/openfx/ofxCore.h"

// What plugins get from this program: its description and the suites Image Effect,
// Parameter, Property, Memory, Multi Thread, Message, Progress and Time Line. No GPU
// suites: plugins then render on the CPU, from memory the GPU writes and reads itself.
OfxHost& ofxHost();
