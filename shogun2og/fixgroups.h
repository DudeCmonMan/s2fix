#pragma once
#include <string.h>

// Fixes that do one job between them count as one fix in the log's summary and the debug report, under the group's name.
static const struct {
    const char *fix, *group;
} fix_groups[] = {
    {"batchsplit", "unitdraw"},      {"soldierloop", "unitdraw"},     {"walksplit", "unitdraw"},      {"rigidsplit", "unitdraw"},
    {"keysplit", "unitdraw"},        {"itemsort", "unitdraw"},        {"sortfix", "unitdraw"},        {"tiegroup", "unitdraw"},
    {"itemcopy", "unitdraw"},        {"listkeep", "unitdraw"},        {"listflag", "unitdraw"},       {"contention", "overhaul"},
    {"campeffects", "settlements"},  {"camphonour", "settlements"},   {"campthrottle", "settlements"}, {"camplabels", "settlements"},
    {"maincore", "cpuplace"},        {"buildingratio", "buildingblock"}, {"fsraaoff", "fsr"},         {"fsrjitter", "fsr"},
    {"fsrmipbias", "fsr"},           {"fsrobjects", "fsr"},           {"fsrunits", "fsr"},            {"fsrweather", "fsr"},
    {"fsrmodes", "fsr"},             {"fsrpass", "fsr"},
};

static const char *fix_group(const char *fix) {
    for (size_t i = 0; i < sizeof fix_groups / sizeof *fix_groups; i++)
        if (!strcmp(fix, fix_groups[i].fix)) return fix_groups[i].group;
    return fix;
}
