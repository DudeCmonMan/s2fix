#pragma once
#include "s2module.h"
#include <wchar.h>

// Fewer helpers below 8 CPUs, half of them at 4, or they queue for the CPUs the drawing thread needs.
static inline int auto_helpers(int full) {
    DWORD_PTR process, system;
    GetProcessAffinityMask(GetCurrentProcess(), &process, &system);
    int cpus = __builtin_popcountll(process);
    return full * min(max(cpus, 4), 8) / 8;
}

static inline int read_helper_count(const S2Api *api, const wchar_t *path, const wchar_t *key, int full) {
    wchar_t text[32], *end;
    GetPrivateProfileStringW(L"workerthreads", key, L"auto", text, sizeof text / sizeof *text, path);
    long wanted = wcstol(text, &end, 10);
    if (end == text || *end) {
        if (wcscmp(text, L"auto")) api->log_line("workerthreads: %ls=%ls is not a whole number; auto", key, text);
        return auto_helpers(full);
    }
    int count = min(max(wanted, 1), full);
    api->log_line("workerthreads: %ls=%d (auto: %d, most: %d)", key, count, auto_helpers(full), full);
    return count;
}

static inline int helper_count(const S2Api *api, const wchar_t *key, int full) {
    wchar_t path[MAX_PATH];
    HMODULE self;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)helper_count, &self);
    GetModuleFileNameW(self, path, MAX_PATH);
    for (int up = 0; up < 2; up++) *wcsrchr(path, L'\\') = 0;
    wcscat(path, L"\\s2prof.ini");
    return read_helper_count(api, path, key, full);
}
