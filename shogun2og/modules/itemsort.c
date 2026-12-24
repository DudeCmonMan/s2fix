#define _WIN32_WINNT 0x0A00
#include "../s2module.h"
#include "../helpercount.h"
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../sortsplit.h"
#include "../earlysort.h"
#include "../checks/itemsort.h"

// Each recursive call of the engine's sort fully sorts its range, so replacing the outermost is enough.
#define SORT_A_RVA 0x14aba00
#define SORT_B_RVA 0x14ab800
#define SORT_C_RVA 0x14abc00
#define ENGINE_GLOBAL_RVA 0x1c9a920
#define FRAME_COUNTER_OFFSET 0x69ccc
// Address space is short, and a helper needs little stack.
#define HELPER_STACK 0x10000

typedef void (*SortFn)(uint8_t *first, uint8_t *last, int ideal, int predicate);

typedef struct {
    LONG64 calls, items, ticks, cycles, permute_cycles, presorted, moved, merged, allocation_failures, skipped, early;
} ListStats;

typedef struct {
    const uint8_t *first, *last;
    uint32_t frame;
} SortedList;

__declspec(dllexport) volatile ListStats list_stats[LISTS];
__declspec(dllexport) EarlySort early_sort;
static int sort_helpers;
__declspec(dllexport) volatile LONG sort_enabled = 1;
// Orders list C by what opens a new instancing group: mesh, instance texture, blood and render group, but not the pose.
__declspec(dllexport) volatile LONG tie_grouping = 1;
// Merges a sorted list's short unsorted tail instead of radix-sorting the list.
__declspec(dllexport) volatile LONG tail_merge = 1;
// Counting-sorts over the distinct keys when there are at most FEW_KEYS_MAX.
__declspec(dllexport) volatile LONG few_keys = 1;
__declspec(dllexport) volatile LONG split_enabled = 1;
// Skips the sort of a long list already sorted this frame: every record pass sorts B and C again.
__declspec(dllexport) volatile LONG skip_enabled = 1;
// Sorts a copy of each split list on one thread too and compares; sorts the skipped lists after all.
__declspec(dllexport) volatile LONG verify = 0;

static const BYTE sort_prologue[] = {0x81, 0xec, 0x40, 0x01, 0x00, 0x00};
static const char *const list_names[LISTS] = {"list A (prepare)", "list B (record)", "list C (record)"};
static const S2Api *api;
static SortFn original_sorts[LISTS];
static __thread int sort_depth;
// The drawing thread's own, and keysplit's helpers' until it has waited for their sorts.
static SortedList sorted_lists[LISTS];
static LARGE_INTEGER counted_since;
static uint64_t cycles_since;

// Moves only between two frames' drawing, so it names the frame being drawn even while main updates the next.
static uint32_t frame_counter(void) {
    return *(uint32_t *)(*(BYTE **)(api->engine + ENGINE_GLOBAL_RVA) + FRAME_COUNTER_OFFSET);
}

// For long lists only: a short one can be cleared and filled to the same count within a frame.
static BOOL known_sorted(ListKind list, const uint8_t *first, const uint8_t *last) {
    const SortedList *known = &sorted_lists[list];
    return known->first == first && known->last == last && known->frame == frame_counter();
}

static void note_sorted(ListKind list, const uint8_t *first, const uint8_t *last) {
    sorted_lists[list] = (SortedList){first, last, frame_counter()};
}

static long long verified_split(ListKind list, int grouping, uint8_t *first, uint8_t *last, int *merged) {
    size_t bytes = last - first;
    uint8_t *copy = malloc(bytes);
    memcpy(copy, first, bytes);
    long long moved = split_sort_render_items(list, grouping, first, last, tail_merge, merged);
    sort_render_items(list, grouping, copy, copy + bytes, tail_merge, few_keys, NULL);
    sort_split_stats[list].verified++;
    sort_split_stats[list].differing += memcmp(copy, first, bytes) != 0;
    free(copy);
    return moved;
}

static long long sort_items(ListKind list, uint8_t *first, uint8_t *last, int *merged) {
    int grouping = list == LIST_C && tie_grouping;
    // The split has one job and one helper set, so only the one thread drawing the frame splits.
    if (!split_enabled || !few_keys || last - first < SORT_SPLIT_MIN * RENDER_ITEM_SIZE || GetCurrentThreadId() != s2_render_thread(api))
        return sort_render_items(list, grouping, first, last, tail_merge, few_keys, merged);
    BOOL known = skip_enabled && known_sorted(list, first, last);
    // The prepare writes list A's keys again before each of its sorts, so an early sort of it serves one.
    if (list == LIST_A) sorted_lists[LIST_A].first = NULL;
    if (known) {
        list_stats[list].skipped++;
        if (!verify) return 0;
        long long moved = sort_render_items(list, grouping, first, last, tail_merge, few_keys, merged);
        sort_split_stats[list].verified++;
        sort_split_stats[list].differing += moved != 0;
        return moved;
    }
    long long moved = verify ? verified_split(list, grouping, first, last, merged)
                             : split_sort_render_items(list, grouping, first, last, tail_merge, merged);
    if (moved >= 0 && list != LIST_A) note_sorted(list, first, last);
    return moved;
}

// On keysplit's helpers. The drawing thread, the only other one to split, sorts nothing until they are done.
static void sort_ahead(ListKind list, uint8_t *first, uint8_t *last, BOOL split) {
    if (!sort_enabled || last - first < SORT_SPLIT_MIN * RENDER_ITEM_SIZE) return;
    long long moved = !split ? sort_render_items(list, 0, first, last, tail_merge, few_keys, NULL)
                      : verify ? verified_split(list, 0, first, last, NULL)
                               : split_sort_render_items(list, 0, first, last, tail_merge, NULL);
    if (moved < 0) return;
    note_sorted(list, first, last);
    list_stats[list].early++;
}

static void sort_a_ahead(BYTE *first, BYTE *last) {
    sort_ahead(LIST_A, first, last, split_enabled && few_keys);
}

// Beside list A's sort, which has the one split job.
static void sort_b_ahead(BYTE *first, BYTE *last) {
    sort_ahead(LIST_B, first, last, FALSE);
}

static DWORD WINAPI helper(LPVOID worker) {
    s2_thread_draws(api);
    help_sorts((int)(INT_PTR)worker);
    return 0;
}

static void sort_list(ListKind list, uint8_t *first, uint8_t *last, int ideal, int predicate) {
    if (sort_depth || !*api->fix_enabled || !sort_enabled) {
        sort_depth++;
        original_sorts[list](first, last, ideal, predicate);
        sort_depth--;
        return;
    }
    LARGE_INTEGER started, ended;
    QueryPerformanceCounter(&started);
    uint64_t cycles = __builtin_ia32_rdtsc(), permuting = permute_cycles;
    int merged = 0;
    long long moved = sort_items(list, first, last, &merged);
    permuting = permute_cycles - permuting;
    cycles = __builtin_ia32_rdtsc() - cycles;
    volatile ListStats *stats = &list_stats[list];
    if (moved < 0) {
        InterlockedIncrement64(&stats->allocation_failures);
        sort_depth++;
        original_sorts[list](first, last, ideal, predicate);
        sort_depth--;
        moved = 0;
    }
    QueryPerformanceCounter(&ended);
    InterlockedIncrement64(&stats->calls);
    InterlockedAdd64(&stats->items, (last - first) / RENDER_ITEM_SIZE);
    InterlockedAdd64(&stats->ticks, ended.QuadPart - started.QuadPart);
    InterlockedAdd64(&stats->cycles, (LONG64)cycles);
    InterlockedAdd64(&stats->permute_cycles, (LONG64)permuting);
    InterlockedAdd64(&stats->moved, moved);
    if (!moved) InterlockedIncrement64(&stats->presorted);
    if (merged) InterlockedIncrement64(&stats->merged);
}

static void sort_a_hook(uint8_t *first, uint8_t *last, int ideal, int predicate) {
    sort_list(LIST_A, first, last, ideal, predicate);
}

static void sort_b_hook(uint8_t *first, uint8_t *last, int ideal, int predicate) {
    sort_list(LIST_B, first, last, ideal, predicate);
}

static void sort_c_hook(uint8_t *first, uint8_t *last, int ideal, int predicate) {
    sort_list(LIST_C, first, last, ideal, predicate);
}

static void report(BOOL start) {
    if (start) {
        memset((void *)list_stats, 0, sizeof list_stats);
        memset((void *)sort_split_stats, 0, sizeof sort_split_stats);
        QueryPerformanceCounter(&counted_since);
        cycles_since = __builtin_ia32_rdtsc();
        return;
    }
    LARGE_INTEGER frequency, ended;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&ended);
    double ms_per_cycle = 1000.0 * (ended.QuadPart - counted_since.QuadPart) / frequency.QuadPart / (__builtin_ia32_rdtsc() - cycles_since);
    for (int list = 0; list < LISTS; list++) {
        volatile ListStats *stats = &list_stats[list];
        api->log_line("  itemsort %s: %lld sorts while on, %.0f items each, %lld already in order (%lld known, skipped), %lld sorted early, %lld tails "
                      "merged, %.0f items moved each, %.3f ms in all, %.0f%% of it moving items%s",
                      list_names[list], stats->calls, stats->calls ? (double)stats->items / stats->calls : 0.0, stats->presorted, stats->skipped,
                      stats->early, stats->merged, stats->calls ? (double)stats->moved / stats->calls : 0.0, 1000.0 * stats->ticks / frequency.QuadPart,
                      stats->cycles ? 100.0 * stats->permute_cycles / stats->cycles : 0.0,
                      stats->allocation_failures ? "; some fell back (allocation failed)" : "");
        volatile SortSplitStats *split = &sort_split_stats[list];
        if (!split->splits) continue;
        api->log_line("  itemsort %s: %lld sorts split over %d threads, %lld of them with too many keys for it; scanning %.3f ms, keys %.3f, ordering %.3f, "
                      "moving %.3f; verified %lld, %lld differ",
                      list_names[list], split->splits, sort_helpers + 1, split->fallbacks, split->cycles[PHASE_SCAN] * ms_per_cycle,
                      split->cycles[PHASE_KEYS] * ms_per_cycle, split->cycles[PHASE_ORDER] * ms_per_cycle, split->cycles[PHASE_MOVE] * ms_per_cycle,
                      split->verified, split->differing);
    }
}

__declspec(dllexport) const char *s2_module_main(const S2Api *host) {
    const char *mismatch = S2_CHECK_ENGINE(host, itemsort_checks);
    if (mismatch) return mismatch;
    api = host;
    const DWORD rvas[LISTS] = {SORT_A_RVA, SORT_B_RVA, SORT_C_RVA};
    const void *hooks[LISTS] = {(const void *)sort_a_hook, (const void *)sort_b_hook, (const void *)sort_c_hook};
    // All three prologues are checked before any is patched, so a mismatched build is left untouched.
    for (int list = 0; list < LISTS; list++)
        if (!s2_prologue_ready(api->engine + rvas[list], sort_prologue, sizeof sort_prologue)) return "a list sort differs from the analysed build";
    sort_helpers = helper_count(api, L"sorting_worker_threads", SORT_HELPERS);
    for (int worker = 1; worker <= sort_helpers; worker++) {
        HANDLE thread = CreateThread(NULL, HELPER_STACK, helper, (LPVOID)(INT_PTR)worker, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (!thread) return "CreateThread failed";
        CloseHandle(thread);
    }
    for (int list = 0; list < LISTS; list++) {
        const char *error = api->hook(api->engine + rvas[list], sort_prologue, sizeof sort_prologue, hooks[list], (void **)&original_sorts[list]);
        if (error) return error;
    }
    api->register_switch("itemsort", &sort_enabled, report);
    api->register_switch("tiegroup", &tie_grouping, report);
    api->register_switch("tailmerge", &tail_merge, report);
    api->register_switch("fewkeys", &few_keys, report);
    api->register_switch("inlinecopy", &item_copy_inline, NULL);
    api->register_switch("sortsplit", &split_enabled, report);
    api->register_switch("sortskip", &skip_enabled, report);
    api->register_switch("sortverify", &verify, report);
    early_sort = (EarlySort){sort_a_ahead, sort_b_ahead, help_current_sort};
    return NULL;
}
