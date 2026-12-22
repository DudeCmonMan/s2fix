#include "helpercount.h"
#include <stdio.h>

static int logged;

static void hold_to(DWORD_PTR process, int cpus) {
    DWORD_PTR mask = 0;
    for (; cpus--; process &= process - 1) mask |= process & -process;
    SetProcessAffinityMask(GetCurrentProcess(), mask);
}

static void log_line(const char *format, ...) {
    (void)format;
    logged++;
}

int main(void) {
    static const struct {
        const wchar_t *text;
        int count, lines;
    } settings[] = {{L"auto", 3, 0}, {L"1", 1, 1}, {L"4", 4, 1}, {L"6", 6, 1},     {L"7", 6, 1},   {L"99999999999", 6, 1},
                    {L"0", 1, 1},    {L"-3", 1, 1}, {L"", 3, 1},  {L"many", 3, 1}, {L"2.5", 3, 1}, {L"3x", 3, 1}};
    static const int full[] = {6, 4, 3, 7};
    static const int scaled[][4] = {{3, 2, 1, 3}, {3, 2, 1, 3}, {3, 2, 1, 3}, {3, 2, 1, 3}, {3, 2, 1, 4}, {4, 3, 2, 5}, {5, 3, 2, 6}, {6, 4, 3, 7}, {6, 4, 3, 7}};
    S2Api api = {.log_line = log_line};
    wchar_t path[MAX_PATH];
    int failed = 0;
    GetFullPathNameW(L"helpercount.ini", MAX_PATH, path, NULL);
    DWORD_PTR process, system;
    GetProcessAffinityMask(GetCurrentProcess(), &process, &system);
    int available = __builtin_popcountll(process);

    // On few CPUs auto differs from the full count.
    hold_to(process, min(available, 4));
    DeleteFileW(path);
    if (read_helper_count(&api, path, L"soldier_worker_threads", 6) != 3 || logged) printf("FAIL: no ini is not auto\n"), failed++;
    for (size_t i = 0; i < sizeof settings / sizeof *settings; i++) {
        WritePrivateProfileStringW(L"workerthreads", L"soldier_worker_threads", settings[i].text, path);
        logged = 0;
        int count = read_helper_count(&api, path, L"soldier_worker_threads", 6);
        if (count == settings[i].count && logged == settings[i].lines) continue;
        printf("FAIL: \"%ls\" gives %d helpers and %d log lines\n", settings[i].text, count, logged);
        failed++;
    }
    DeleteFileW(path);

    int checked = 0;
    for (int cpus = 1; cpus <= 9 && cpus <= available; cpus++) {
        hold_to(process, cpus);
        for (int i = 0; i < 4; i++) {
            if (auto_helpers(full[i]) != scaled[cpus - 1][i]) printf("FAIL: %d of %d helpers on %d CPUs\n", auto_helpers(full[i]), full[i], cpus), failed++;
            checked++;
        }
    }
    printf("%d settings and %d scaled counts, %d failed\n", (int)(sizeof settings / sizeof *settings), checked, failed);
    return failed != 0;
}
