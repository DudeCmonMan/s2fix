// Generated from the targeted engine by the development tools; regenerated there, not edited.
#pragma once
#include "../s2module.h"

static const S2Check unitdetail_checks[] = {
    {0x297220, 0x363, 0xd3ac4c6cb0f2b5cbull, 0, "distance bands (Ultra's table; any other quality gets Low's)"},
    {0x2b2590, 0x2954, 0xab773a96adef329aull, 0, "entity display update (asks Unit Detail, the bands each frame)"},
    {0x13f7eb0, 0x7, 0xf63ec3783b4584ecull, 0, "Unit Detail getter"},
    {0x141e820, 0x21, 0xcedc94e49440ef93ull, 0, "Unit Detail setter (keeps a value above the highest only as asked)"},
    {0x13f9310, 0xf0, 0x880bdf3bb271a765ull, 0, "start-up clamp (leaves Unit Detail alone)"},
    {0x49d540, 0x7e8, 0x8dcfb0d0d85d8ab2ull, 0, "soldier tracker creation (sets the sprite spread by quality, not at 4)"},
    {0x25b360, 0x1779, 0xe6cddc47785f8202ull, 0, "battle display creation (dead-soldier limit by quality: none at 4)"},
    {0x14e10f0, 0x6a, 0x6cee77b51f13ecf8ull, 0, "Variant node's Reflection View registration"},
    {0x14458e0, 0x212, 0xfa6037c7ca1bc781ull, 0, "Vegetation node's Reflection View registration"},
    {0x14bbb90, 0x155, 0x0ed225c704603bd0ull, 0, "Variant node's per-view call (skips the Reflection View below Ultra)"},
    {0x14b2200, 0x537, 0x143973fff5893148ull, 0, "Variant node creation (instance textures by quality, keeps Unit Detail at +0x7c)"},
    {0x4dd950, 0x3fa0, 0xabf0994c2930c33cull, 0, "pose update (the sprite test: the spread, doubled for large models, against the bands)"},
    {0x96210, 0x7c4, 0xd42b3739dc0c5d11ull, 0, "start-up (the saved Unit Detail through its setter, after the AA's)"},
    {0x934f6, 0x21, 0xafb39a4fb807d4a9ull, 0, "shutdown (saves the getter's Unit Detail as preference 0x14)"},
    {0x11ca470, 0x84c, 0xff730e9ac56a0be8ull, 0, "front end's graphics options fill (Unit Detail's labels, 0 to the highest, and their push)"},
    {0xe7d820, 0x10, 0xb40343bfbd5f44e0ull, 1, "UI list text push"},
};

static const S2Check corpses_checks[] = {
    {0x2f20b0, 0x29c, 0xeef926882a996e01ull, 0, "per-soldier update set-up (the dead-soldier limit's one reader)"},
    {0x4f6e20, 0x17e7, 0x4a2f4ac5d4afc112ull, 0, "per-soldier model update (hides and fades dead soldiers against the limit)"},
};
