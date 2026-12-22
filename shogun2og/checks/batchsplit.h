// Generated from the targeted engine by the development tools; regenerated there, not edited.
#pragma once
#include "../s2module.h"

static const S2Check batchsplit_checks[] = {
    {0x14bab30, 0x1aa, 0xd3ad53b8516ac24full, 0, "soldier batch"},
    {0x14da700, 0x1b8, 0x3e334dbad3fd9679ull, 0, "render list append"},
    {0x14b9180, 0x10, 0x9dfcc77b127147d6ull, 1, "batch per-object function"},
    {0x98b40, 0x10, 0x8ced99264ad1e307ull, 1, "vector push_back"},
};

static const S2Check soldierloop_checks[] = {
    {0x2b2590, 0x2954, 0xab773a96adef329aull, 0, "entity display update (its soldier batch loop)"},
    {0x50b5d0, 0x138, 0x0865652142403d16ull, 0, "tracker world matrix"},
    {0x298170, 0x1aa, 0x882d51ea96fa1651ull, 0, "terrain shade at a soldier"},
    {0x3d4d00, 0x18e, 0x3fb99e725e6468fcull, 0, "terrain shade sample"},
    {0x13495e0, 0x2c, 0x14e1f21779ac356full, 0, "vector constructor of the batch loop"},
    {0x2e5380, 0x39, 0xced1e822af59a297ull, 0, "entity value check"},
    {0x91110, 0x3, 0x62941518298855c4ull, 0, "entity value check that is always false"},
    {0x97920, 0x3, 0xa3703b1a918cfbebull, 0, "entity value check that is always true"},
    {0x458f70, 0xb, 0xacda1f56cb9dbc3cull, 0, "entity value check by a field"},
    {0xa0b60, 0x4, 0xdae78581432898feull, 0, "float setting getter"},
};
