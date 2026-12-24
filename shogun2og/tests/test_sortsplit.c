#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <immintrin.h>
#include <stdint.h>
#include <stdio.h>

// Every list must end byte for byte as sort_render_items leaves it, whatever the helpers are up to.
#define DELAY_ODDS 64
#define DELAY_US 100

static volatile LONG delays_on;
static DWORD caller_thread;

static double now_us(void) {
    static double us_per_tick;
    LARGE_INTEGER t;
    if (!us_per_tick) {
        QueryPerformanceFrequency(&t);
        us_per_tick = 1e6 / t.QuadPart;
    }
    QueryPerformanceCounter(&t);
    return t.QuadPart * us_per_tick;
}

static void wait_us(double us) {
    for (double until = now_us() + us; now_us() < until;) _mm_pause();
}

// The timers' low digits, spread: other threads can't share the cases' repeatable sequence.
static uint32_t any_number(void) {
    return (uint32_t)(__rdtsc() * 0x9e3779b97f4a7c15ull >> 36);
}

// The worst place to hold up a helper: between seeing a chunk count and claiming on it, until that count comes again.
static LONG late_exchange(volatile LONG *target, LONG value, LONG comparand) {
    if (delays_on && GetCurrentThreadId() != caller_thread && any_number() % DELAY_ODDS == 0) {
        double until = now_us() + DELAY_US;
        while (*target == comparand && now_us() < until) _mm_pause();
        while (*target != comparand && now_us() < until) _mm_pause();
    }
    return InterlockedCompareExchange(target, value, comparand);
}
#undef InterlockedCompareExchange
#define InterlockedCompareExchange late_exchange
#pragma GCC diagnostic ignored "-Wunused-function"
#include "sortsplit.h"

#define MOST_ITEMS 40000
#define CASES 500
#define REPEATS 3

static uint8_t *source, *expected, *list;
static HANDLE helpers[SORT_HELPERS + 1];

static uint32_t next_random(void) {
    static uint64_t state = 0x853c49e6748fea9bull;
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(state >> 33);
}

static uint32_t below(uint32_t limit) {
    return next_random() % limit;
}

static DWORD WINAPI helper(LPVOID worker) {
    help_sorts((int)(INT_PTR)worker);
    return 0;
}

// Stops any of the helpers anywhere, for part of a sort or for several, as a busy PC does.
static DWORD WINAPI hold_helpers(LPVOID unused) {
    (void)unused;
    for (int turn = 0;; turn++) {
        while (!delays_on) Sleep(1);
        uint32_t held = any_number();
        for (int w = 1; w <= SORT_HELPERS; w++)
            if (held >> w & 1) SuspendThread(helpers[w]);
        wait_us(turn % 16 ? any_number() % 200 : 5000);
        for (int w = 1; w <= SORT_HELPERS; w++)
            if (held >> w & 1) ResumeThread(helpers[w]);
        wait_us(any_number() % 200);
    }
    return 0;
}

// The value-th key in the list kind's order; every field the kind compares differs somewhere.
static void put_key(ListKind kind, int grouping, uint8_t *item, uint32_t value) {
    uint32_t low = value % 12, pose = low / 6, block = low / 3 % 2, group = 0x30000000u + low * 8, texture = 0xffffffff;
    uint64_t mesh = (uint64_t)(value / 12) << 36 | 0x20000010u;
    float param = (float)(low % 3) - 1.0f;
    if (kind == LIST_A) texture = low / 4, group = 0x30000000u + low % 4 * 8;
    if (kind == LIST_C) texture = grouping ? pose : next_random(), pose = grouping ? next_random() : pose, group = 0x30000000u;
    memcpy(item + ITEM_MESH_OFFSET, &mesh, sizeof mesh);
    memcpy(item + ITEM_GROUP_OFFSET, &group, sizeof group);
    memcpy(item + ITEM_TEXTURE_OFFSET, &texture, sizeof texture);
    memcpy(item + ITEM_POSE_OFFSET, &pose, sizeof pose);
    memcpy(item + ITEM_PARAM_BLOCK_OFFSET, &block, sizeof block);
    memcpy(item + ITEM_PARAM_VALUE_OFFSET, &param, sizeof param);
}

enum { RANDOM, IN_ORDER, SHORT_TAIL, LONG_TAIL, ALL_EQUAL, REVERSED, TWO_RUNS, STRAY, SOLDIERS, SHAPES };
static const char *const shape_names[SHAPES] = {"random",   "in order", "a short tail",      "a long tail", "all equal",
                                                "reversed", "two runs", "one stray item", "soldiers"};

static void fill_list(ListKind kind, int grouping, int shape, uint32_t count, uint32_t distinct) {
    // A short tail behind a stray item must not be taken for all that is unsorted.
    BOOL short_tail = shape == SHORT_TAIL || (shape == STRAY && below(2));
    uint32_t tail = short_tail ? 1 + below(TAIL_MAX) : shape == LONG_TAIL ? TAIL_MAX + 1 + below(count / 4) : 0;
    // The second run and the stray item often start a chunk: only the comparison across the boundary sees them then.
    uint32_t chunk_start = (1 + below(count / SORT_CHUNK_MIN - 1)) * SORT_CHUNK_MIN, start = below(2) ? chunk_start : 1 + below(count - 1);
    uint32_t parts = 1 + below(8), soldiers = 1 + below(160);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t at = shape == REVERSED ? count - 1 - i : i;
        uint32_t value = (uint32_t)((uint64_t)at * distinct / count);
        if (shape == RANDOM || i >= count - tail) value = below(distinct);
        if (shape == ALL_EQUAL || (shape == STRAY && i == start)) value = 0;
        if (shape == TWO_RUNS) value = (uint32_t)(i < start ? (uint64_t)i * distinct / start : (uint64_t)(i - start) * distinct / (count - start));
        if (shape == SOLDIERS) value = (i / (parts * soldiers) * 7919 + i % parts * 104729) % distinct;
        put_key(kind, grouping, source + (size_t)i * RENDER_ITEM_SIZE, value);
    }
}

static DWORD WINAPI give_up(LPVOID unused) {
    (void)unused;
    Sleep(30000);
    printf("FAIL: not done after 30 s: a split sort never ended\n");
    exit(1);
}

static int check_lists(void) {
    int failed = 0, runs = 0;
    LONG64 in_order = 0, merged_tails = 0, fallbacks = 0;
    for (int c = 0; c < CASES; c++) {
        ListKind kind = (ListKind)(c % LISTS);
        int shape = c / LISTS % SHAPES, grouping = kind == LIST_C && below(2);
        uint32_t spread = c % 4 == 0 ? 3 : c % 4 == 1 ? MOST_ITEMS - SORT_SPLIT_MIN + 1 : 8000;
        uint32_t count = SORT_SPLIT_MIN + below(spread), distinct = 1 + below(below(3) ? 200 : 2000);
        size_t bytes = (size_t)count * RENDER_ITEM_SIZE;
        fill_list(kind, grouping, shape, count, distinct);
        memcpy(expected, source, bytes);
        int expected_merged = 0;
        long long expected_moved = sort_render_items(kind, grouping, expected, expected + bytes, 1, 1, &expected_merged);
        for (int repeat = 0; repeat < REPEATS; repeat++) {
            memcpy(list, source, bytes);
            // A list in order must not be written at all.
            DWORD protection;
            if (!expected_moved) VirtualProtect(list, bytes, PAGE_READONLY, &protection);
            few.backoff[kind] = 0;
            int merged = 0;
            long long moved = split_sort_render_items(kind, grouping, list, list + bytes, 1, &merged);
            if (!expected_moved) VirtualProtect(list, bytes, PAGE_READWRITE, &protection);
            BOOL same = !memcmp(list, expected, bytes);
            if (!same || moved != expected_moved || merged != expected_merged) {
                if (!failed++)
                    printf("FAIL: case %d, list %c, %s, %u items, %u keys: bytes %s, %lld items moved (%lld expected), tail merged %d (%d expected)\n", c,
                           'A' + kind, shape_names[shape], count, distinct, same ? "same" : "DIFFER", moved, expected_moved, merged, expected_merged);
            }
            runs++;
            in_order += !moved;
            merged_tails += merged;
        }
    }
    for (int kind = 0; kind < LISTS; kind++) fallbacks += sort_split_stats[kind].fallbacks;
    printf("%d of %d split sorts differ from the sort on one thread (%lld lists in order, %lld tails merged, %lld with too many keys)\n", failed, runs, in_order,
           merged_tails, fallbacks);
    if (!in_order || !merged_tails || !fallbacks) printf("FAIL: one of these never came up\n"), failed++;
    return failed;
}

int main(void) {
    caller_thread = GetCurrentThreadId();
    size_t most = (size_t)MOST_ITEMS * RENDER_ITEM_SIZE;
    source = VirtualAlloc(NULL, most, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    expected = VirtualAlloc(NULL, most, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    list = VirtualAlloc(NULL, most, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    for (size_t i = 0; i < most; i += sizeof(uint32_t)) *(uint32_t *)(source + i) = next_random();
    for (int w = 1; w <= SORT_HELPERS; w++) helpers[w] = CreateThread(NULL, 0, helper, (LPVOID)(INT_PTR)w, 0, NULL);
    CreateThread(NULL, 0, hold_helpers, NULL, 0, NULL);
    CreateThread(NULL, 0, give_up, NULL, 0, NULL);
    delays_on = 1;
    double started = now_us();
    int failed = check_lists();
    printf("checked in %.1f s\n", (now_us() - started) / 1e6);
    printf("test_sortsplit: %s\n", failed ? "FAILED" : "passed");
    return failed != 0;
}
