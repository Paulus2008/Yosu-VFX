"""Makes resources/conform/aaf-dictionary.aaf: an AAF file without content.

An AAF file describes its own classes and types (the AAF object model). Those
tables never change, so AafFormat.cpp starts from this file and only adds the
cut. Needs pyaaf2 (MIT licence, https://github.com/markreidvfx/pyaaf2):

    python make_aaf_dictionary.py ../../resources/conform/aaf-dictionary.aaf
"""
import sys

import aaf2
from aaf2.auid import AUID

OPERATIONS = [  # id, name, inputs, data, time warp, parameters
    ("0c3bea40-fc05-11d2-8a29-0050040ef7d2", "Video Dissolve", 2, "picture", False, ["Level"]),
    ("0c3bea44-fc05-11d2-8a29-0050040ef7d2", "SMPTE Video Wipe", 2, "picture", False, []),
    ("0c3bea41-fc05-11d2-8a29-0050040ef7d2", "Mono Audio Dissolve", 2, "sound", False, ["Level"]),
    ("9d2ea890-0968-11d3-8a38-0050040ef7d2", "Video Speed Control", 1, "picture", True, ["SpeedRatio"]),
    ("9d2ea894-0968-11d3-8a38-0050040ef7d2", "Mono Audio Gain", 1, "sound", False, ["Amplitude"]),
]
PARAMETERS = {
    "Level": "e4962320-2267-11d3-8a4c-0050040ef7d2",
    "Amplitude": "e4962321-2267-11d3-8a4c-0050040ef7d2",
    "SpeedRatio": "72559a80-24d7-11d3-8a50-0050040ef7d2",
}


def main(path):
    with aaf2.open(path, "w", extensions=False) as f:
        rational = f.metadict.lookup_typedef("Rational")
        parameters = {}
        for name, auid in PARAMETERS.items():
            parameters[name] = f.create.ParameterDef(auid, name, name, rational)
            f.dictionary.register_def(parameters[name])
        for auid, name, inputs, data, warp, used in OPERATIONS:
            operation = f.create.OperationDef(auid, name, name)
            f.dictionary.register_def(operation)
            operation.media_kind = data
            operation["NumberInputs"].value = inputs
            operation["IsTimeWarp"].value = warp
            operation["Bypass"].value = 0
            operation["OperationCategory"].value = "OperationCategory_Effect"
            for each in used:
                operation.parameters.append(parameters[each])


main(sys.argv[1])
