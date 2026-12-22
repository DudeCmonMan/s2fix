#define _WIN32_WINNT 0x0A00
#include "../s2module.h"
#include "../helpercount.h"
#include "../checks/keysplit.h"
#include "../earlysort.h"
#include <stdint.h>
#include <stdlib.h>
#include <xmmintrin.h>

// The key pass's callers fill the instance textures next, reading nothing it writes: helpers make the keys meanwhile.
#define COMPUTE_KEYS_RVA 0x14e7d90
#define FILL_RVA 0x14e78e0
#define KEY_LOOKUP_RVA 0x14c74f0
#define POSE_FLUSH_RVA 0x14e6870
#define LIST_MERGE_RVA 0x14e74d0
#define RENDER_ITEM_SIZE 0x138
#define ITEM_POSE 0x128
#define ITEM_TEXTURE 0x124
#define ITEM_ROW 0x84
#define POSE_LIST 0x17c
#define POSE_DIRTY 0x1a0
#define LIST_A_BODY 0x90
#define LIST_A_COUNT 0x94
#define LIST_A_ITEMS 0x98
#define LIST_A_MERGE 0xb4
#define LIST_B_BODY 0xd4
#define LIST_B_COUNT 0xd8
#define LIST_B_ITEMS 0xdc
#define LIST_B_MERGE 0xf8
#define LIST_C_BODY 0x118
#define LIST_C_COUNT 0x11c
#define LIST_C_ITEMS 0x120
#define LIST_C_MERGE 0x13c
#define RIGID_SORT_RVA (0x1ca9588 + 0x5c)
#define HELPERS 3
// The job comes once a frame and the drawing thread's fill covers the wake-up, so the helpers barely spin.
#define SPIN_ROUNDS 100

typedef void(__attribute__((thiscall)) *NodeFn)(BYTE *node);
typedef void(__attribute__((thiscall)) *KeyLookupFn)(BYTE *node, uint32_t pose, uint32_t *texture, uint32_t *row);

typedef struct {
    uint32_t a_first, a_end, c_first, c_end;
} Share;

typedef struct {
    LONG64 calls, split, fills_skipped, verified, differed, wait_ticks, early;
} Stats;

__declspec(dllexport) volatile LONG split_enabled = 1, early_enabled = 1, verify = 0;
__declspec(dllexport) volatile Stats key_stats;

static const BYTE keys_prologue[] = {0x56, 0x8b, 0xf1, 0x80, 0xbe, 0xa0, 0x01, 0x00, 0x00, 0x00};
static const BYTE fill_prologue[] = {0x56, 0x8b, 0xf1, 0x80, 0xbe, 0xc9, 0x01, 0x00, 0x00, 0x00};
static const S2Api *api;
static NodeFn original_keys;
static NodeFn original_fill;
static Share shares[HELPERS];
static int helpers;
static BYTE *job_node;
static unsigned int job_csr;
static const EarlySort *job_sorts;
static volatile LONG generation, keying, list_b_waits, remaining;
static BYTE *filled_node;
static BOOL filling;
static uint32_t *verify_copy;
static size_t verify_capacity;

static LONGLONG now(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static void key_items(BYTE *node, BYTE *items, uint32_t first, uint32_t end) {
    KeyLookupFn lookup = (KeyLookupFn)(api->engine + KEY_LOOKUP_RVA);
    for (uint32_t i = first; i < end; i++) {
        BYTE *item = items + (size_t)i * RENDER_ITEM_SIZE;
        uint32_t texture, row;
        lookup(node, *(uint32_t *)(item + ITEM_POSE), &texture, &row);
        *(uint32_t *)(item + ITEM_TEXTURE) = texture;
        *(float *)(item + ITEM_ROW) = (float)(double)row;
    }
}

static void sort_list_b(BYTE *node) {
    if (node[LIST_B_MERGE]) ((NodeFn)(api->engine + LIST_MERGE_RVA))(node + LIST_B_BODY);
    BYTE *items = *(BYTE **)(node + LIST_B_ITEMS);
    job_sorts->sort_b(items, items + (size_t)*(uint32_t *)(node + LIST_B_COUNT) * RENDER_ITEM_SIZE);
}

static void sort_list_a(BYTE *node) {
    BYTE *items = *(BYTE **)(node + LIST_A_ITEMS);
    job_sorts->sort_a(items, items + (size_t)*(uint32_t *)(node + LIST_A_COUNT) * RENDER_ITEM_SIZE);
}

static DWORD WINAPI helper(LPVOID parameter) {
    int index = (int)(intptr_t)parameter;
    s2_thread_draws(api);
    LONG seen = 0;
    for (;;) {
        for (int spin = 0; generation == seen && spin < SPIN_ROUNDS; spin++) _mm_pause();
        while (generation == seen) WaitOnAddress(&generation, &seen, sizeof seen, INFINITE);
        seen = generation;
        _mm_setcsr(job_csr);
        BYTE *node = job_node;
        const Share *share = &shares[index];
        key_items(node, *(BYTE **)(node + LIST_A_ITEMS), share->a_first, share->a_end);
        key_items(node, *(BYTE **)(node + LIST_C_ITEMS), share->c_first, share->c_end);
        LONG others_keying = InterlockedDecrement(&keying);
        if (job_sorts && !others_keying) sort_list_a(node);
        else if (InterlockedExchange(&list_b_waits, FALSE)) sort_list_b(node);
        InterlockedDecrement(&remaining);
    }
    return 0;
}

static void check_keys(BYTE *node) {
    uint32_t a = *(uint32_t *)(node + LIST_A_COUNT), c = *(uint32_t *)(node + LIST_C_COUNT);
    size_t needed = 2 * ((size_t)a + c);
    if (needed > verify_capacity) {
        free(verify_copy);
        verify_copy = malloc(needed * 2 * sizeof *verify_copy);
        verify_capacity = verify_copy ? needed * 2 : 0;
        if (!verify_copy) return;
    }
    BYTE *lists[2] = {*(BYTE **)(node + LIST_A_ITEMS), *(BYTE **)(node + LIST_C_ITEMS)};
    uint32_t counts[2] = {a, c}, *at = verify_copy;
    for (int l = 0; l < 2; l++)
        for (uint32_t i = 0; i < counts[l]; i++, at += 2) {
            memcpy(at, lists[l] + (size_t)i * RENDER_ITEM_SIZE + ITEM_TEXTURE, 4);
            memcpy(at + 1, lists[l] + (size_t)i * RENDER_ITEM_SIZE + ITEM_ROW, 4);
        }
    original_keys(node);
    LONG64 differed = 0;
    at = verify_copy;
    for (int l = 0; l < 2; l++)
        for (uint32_t i = 0; i < counts[l]; i++, at += 2)
            differed += memcmp(at, lists[l] + (size_t)i * RENDER_ITEM_SIZE + ITEM_TEXTURE, 4) || memcmp(at + 1, lists[l] + (size_t)i * RENDER_ITEM_SIZE + ITEM_ROW, 4);
    key_stats.verified++;
    key_stats.differed += differed;
}

static const EarlySort *find_early_sort(void) {
    static const EarlySort *found;
    static BOOL looked;
    // Every fix is installed before the first frame, whatever order the host loaded them in.
    if (!looked) {
        HMODULE itemsort = GetModuleHandleA("itemsort.dll");
        found = itemsort ? (const EarlySort *)(void *)GetProcAddress(itemsort, "early_sort") : NULL;
        looked = TRUE;
    }
    return found && found->sort_a ? found : NULL;
}

static void __attribute__((thiscall)) keys_hook(BYTE *node) {
    key_stats.calls++;
    filled_node = NULL;
    if (!*api->fix_enabled || !split_enabled || GetCurrentThreadId() != s2_render_thread(api)) {
        original_keys(node);
        return;
    }
    const EarlySort *sorts = early_enabled ? find_early_sort() : NULL;
    if (node[POSE_DIRTY]) ((NodeFn)(api->engine + POSE_FLUSH_RVA))(node + POSE_LIST);
    if (node[LIST_A_MERGE]) ((NodeFn)(api->engine + LIST_MERGE_RVA))(node + LIST_A_BODY);
    if (node[LIST_C_MERGE]) ((NodeFn)(api->engine + LIST_MERGE_RVA))(node + LIST_C_BODY);
    uint32_t a = *(uint32_t *)(node + LIST_A_COUNT), c = *(uint32_t *)(node + LIST_C_COUNT);
    for (int k = 0; k < helpers; k++)
        shares[k] = (Share){(uint32_t)((uint64_t)a * k / helpers), (uint32_t)((uint64_t)a * (k + 1) / helpers), (uint32_t)((uint64_t)c * k / helpers),
                            (uint32_t)((uint64_t)c * (k + 1) / helpers)};
    job_node = node;
    job_csr = _mm_getcsr();
    job_sorts = sorts;
    // Without the engine's own sort of list B its order must stay.
    list_b_waits = sorts && api->engine[RIGID_SORT_RVA];
    keying = remaining = helpers;
    InterlockedIncrement(&generation);
    WakeByAddressAll((void *)&generation);
    filling = TRUE;
    ((NodeFn)(api->engine + FILL_RVA))(node);
    filling = FALSE;
    LONGLONG started = now();
    while (remaining) {
        if (sorts) sorts->help();
        _mm_pause();
    }
    key_stats.wait_ticks += now() - started;
    filled_node = node;
    key_stats.split++;
    key_stats.early += sorts != NULL;
    if (verify) check_keys(node);
}

static void __attribute__((thiscall)) fill_hook(BYTE *node) {
    // Only the fill right after the key pass is the one its thread already did.
    BOOL done = !filling && node == filled_node && GetCurrentThreadId() == s2_render_thread(api);
    if (!filling) filled_node = NULL;
    if (done) {
        key_stats.fills_skipped++;
        return;
    }
    original_fill(node);
}

static void report(BOOL start) {
    static Stats before;
    if (start) {
        before = key_stats;
        return;
    }
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    LONG64 split = key_stats.split - before.split;
    api->log_line("  keysplit: %lld compute_keys calls, %lld split, %lld second fills skipped, %lld with the early sorts, the caller waited %.1f us each "
                  "after its fill; verify: %lld checked, %lld items differ",
                  key_stats.calls - before.calls, split, key_stats.fills_skipped - before.fills_skipped, key_stats.early - before.early,
                  split ? 1e6 * (key_stats.wait_ticks - before.wait_ticks) / frequency.QuadPart / split : 0.0, key_stats.verified - before.verified,
                  key_stats.differed - before.differed);
}

__declspec(dllexport) const char *s2_module_main(const S2Api *host) {
    const char *mismatch = S2_CHECK_ENGINE(host, keysplit_checks);
    if (mismatch) return mismatch;
    api = host;
    if (!api->main_thread) return "the host is older than this module (no main_thread)";
    helpers = helper_count(api, L"sort_key_worker_threads", HELPERS);
    for (int k = 0; k < helpers; k++) {
        HANDLE thread = CreateThread(NULL, 0, helper, (LPVOID)(intptr_t)k, 0, NULL);
        if (!thread) return "CreateThread failed";
        CloseHandle(thread);
    }
    // The fill first: the key pass hooked without it would fill twice.
    const char *error = api->hook(api->engine + FILL_RVA, fill_prologue, sizeof fill_prologue, (const void *)fill_hook, (void **)&original_fill);
    if (!error) error = api->hook(api->engine + COMPUTE_KEYS_RVA, keys_prologue, sizeof keys_prologue, (const void *)keys_hook, (void **)&original_keys);
    if (error) return error;
    api->register_switch("keysplit", &split_enabled, report);
    api->register_switch("earlysort", &early_enabled, report);
    api->register_switch("keyverify", &verify, report);
    return NULL;
}
