#define _WIN32_WINNT 0x0A00
#include "../s2module.h"
#include "../helpercount.h"
#include "../spinwait.h"
#include "../splittrace.h"
#include "../checks/walksplit.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>

// Helpers filter items and pick LODs for ordered chunks; the caller records those in order, as the serial loops would.
#define WALK_RVA 0x14bc310
#define RIGID_RECORD_RVA 0x14bbdf0
#define RIGID_SORT_RVA 0x14ab800
#define LOD_LOOKUP_RVA 0x14ca3f0
#define MERGE_RVA 0x14e74d0
#define ALTERNATE_RECORD_RVA 0x14ef000
#define ALTERNATE_MODE_RVA 0x1ca871b
#define RENDER_ITEM_SIZE 0x138
#define HELPERS 4
#define CHUNKS_PER_WORKER 12
#define MAX_CHUNKS ((HELPERS + 1) * CHUNKS_PER_WORKER)
#define HELPER_SPIN_ROUNDS 20000
// Set by the contention fix: spin briefly between a frame's jobs, then sleep instead of spinning into the draw phase.
__declspec(dllexport) volatile LONG short_spin_enabled;
__declspec(dllexport) volatile LONG short_spin_us = 50;

typedef void(__attribute__((thiscall)) *WalkFn)(BYTE *node, DWORD pass_bit, float scale, DWORD alternate_list);
typedef void(__attribute__((thiscall)) *RigidRecordFn)(BYTE *node, DWORD pass_bit, float scale);
typedef void (*RigidSortFn)(BYTE *first, BYTE *last, int count, DWORD predicate);
typedef BYTE *(__attribute__((thiscall)) *LodLookupFn)(BYTE *table, uint64_t mesh, float distance, DWORD alternate_list);
typedef void(__attribute__((thiscall)) *MergeFn)(BYTE *list);
typedef void(__attribute__((thiscall)) *RecordFn)(BYTE *lod, DWORD index, DWORD flags);
typedef void(__attribute__((thiscall)) *AlternateRecordFn)(BYTE *recorder, BYTE *lod, BYTE *item, DWORD flags, DWORD one);

enum { WALK, RIGID, LOOPS };
typedef struct {
    int loop;
    BYTE *node, *list;
    DWORD pass_bit;
    float scale;
    DWORD alternate_list;
} Walk;

typedef struct {
    uint64_t mesh;
    DWORD group, texture, flag_byte;
} ItemState;

typedef struct {
    BYTE *lod;
    DWORD index, flags;
} Record;

typedef struct {
    Record *records;
    DWORD count, capacity;
    ItemState first, last;
} __attribute__((aligned(64))) ChunkOutput;

typedef struct {
    int loop;
    BYTE *items, *lod_table;
    DWORD count, chunk_items, pass_bit, alternate_list;
    LONG chunk_count;
    float scale;
    unsigned int csr;
    unsigned short x87;
} Job;

typedef struct {
    LONG64 split_calls, serial_calls, items, records, chunks;
    LONG64 verified_calls, verified_records, mismatched_records, mismatched_counts;
} WalkStats;

__declspec(dllexport) volatile WalkStats walk_stats[LOOPS];
__declspec(dllexport) SplitTraceTable split_trace_table = {.count = LOOPS, .traces = {{.name = "walk"}, {.name = "rigid"}}};
__declspec(dllexport) volatile LONG split_enabled = 1, rigid_enabled = 1;
__declspec(dllexport) volatile LONG verify = 0;
__declspec(dllexport) volatile LONG split_min_items = 1024, chunk_min_items = 256;

static const ItemState no_item = {UINT64_MAX, UINT32_MAX, 0xfffffffe, UINT32_MAX};
static const BYTE walk_prologue[] = {0x83, 0xec, 0x20, 0x53, 0x55, 0x56};
static const BYTE rigid_prologue[] = {0x83, 0xec, 0x1c, 0x53, 0x55};
static const char *const loop_names[LOOPS] = {"walksplit", "rigidsplit"};
static const struct {
    DWORD rva;
    BYTE call[6];
} record_calls[LOOPS] = {{0x14bc497, {0xff, 0x90, 0xa8, 0x00, 0x00, 0x00}}, {0x14bbf44, {0xff, 0x92, 0xa8, 0x00, 0x00, 0x00}}};

static const S2Api *api;
static WalkFn original_walk;
static RigidRecordFn original_rigid_record;
static RigidSortFn rigid_sort;
static LodLookupFn lod_lookup;
static MergeFn merge;
static AlternateRecordFn alternate_record;
static ChunkOutput outputs[MAX_CHUNKS];
static volatile LONG64 chunk_done[MAX_CHUNKS];
static Job job;
// High 32 bits: job generation; low 32 bits: next chunk to claim. Swapped as one, so a stale claim fails.
static volatile LONG64 claim_word;
static Record *logged;
static DWORD logged_count, logged_capacity;
static BOOL record_call_patched[LOOPS];
static uint64_t waited;
BOOL walksplit_verifying;

static DWORD changed_flags(const ItemState *before, const ItemState *now) {
    DWORD flags = now->group != before->group ? 2 : 0;
    if (now->mesh != before->mesh) flags |= 4;
    if (now->texture != before->texture) flags |= 0x20;
    if (now->flag_byte != before->flag_byte) flags |= 0x100;
    return flags;
}

static void run_chunk(LONG chunk, LONG64 generation, int worker) {
    uint64_t started = trace_now(&split_trace_table);
    ChunkOutput *output = &outputs[chunk];
    ItemState previous = no_item;
    DWORD first = chunk * job.chunk_items, end = min(first + job.chunk_items, job.count);
    output->count = 0;
    for (DWORD i = first; i < end; i++) {
        BYTE *item = job.items + (size_t)i * RENDER_ITEM_SIZE;
        if (!(*(DWORD *)(item + 0xe4) >> (job.pass_bit & 31) & 1) || *(DWORD *)(item + 0xe0) == 1) continue;
        // List B's records carry no texture.
        DWORD texture = job.loop == WALK ? *(DWORD *)(item + 0x124) : no_item.texture;
        ItemState state = {*(uint64_t *)(item + 0xe8), *(DWORD *)(item + 0x118), texture, item[0x134] != 0};
        if (!output->count) output->first = state;
        if (output->count == output->capacity) {
            output->capacity = output->capacity ? output->capacity * 2 : 1024;
            output->records = realloc(output->records, (size_t)output->capacity * sizeof *output->records);
        }
        output->records[output->count++] =
            (Record){lod_lookup(job.lod_table, state.mesh, *(float *)(item + 0xf0) * job.scale, job.alternate_list), i, changed_flags(&previous, &state)};
        previous = state;
    }
    output->last = previous;
    trace_chunk(&split_trace_table, &split_trace_table.traces[job.loop], worker, started, end - first);
    InterlockedExchange64(&chunk_done[chunk], generation);
}

static void claim_chunks(LONG64 generation, int worker) {
    for (;;) {
        LONG64 claim = claim_word;
        if (claim >> 32 != generation || (LONG)(claim & 0xffffffff) >= job.chunk_count) return;
        if (InterlockedCompareExchange64(&claim_word, claim + 1, claim) != claim) continue;
        run_chunk((LONG)(claim & 0xffffffff), generation, worker);
    }
}

static DWORD WINAPI helper(LPVOID number) {
    s2_thread_draws(api);
    LONG64 seen = 0;
    for (;;) {
        LONG64 claim = claim_word;
        if (short_spin_enabled && *api->fix_enabled) {
            LONGLONG deadline = spin_deadline(short_spin_us);
            for (int round = 0; claim >> 32 == seen && !spin_expired(round, deadline); round++, claim = claim_word) _mm_pause();
        } else {
            for (int round = 0; round < HELPER_SPIN_ROUNDS && claim >> 32 == seen; round++, claim = claim_word) _mm_pause();
        }
        if (claim >> 32 == seen) {
            WaitOnAddress(&claim_word, &claim, sizeof claim, INFINITE);
            continue;
        }
        seen = claim >> 32;
        // The LOD lookup has x87 code.
        unsigned short x87 = job.x87;
        _mm_setcsr(job.csr);
        __asm__ volatile("fldcw %0" : : "m"(x87));
        claim_chunks(seen, (int)(intptr_t)number);
    }
    return 0;
}

static LONG64 start_job(const Walk *walk) {
    BYTE *items = *(BYTE **)(walk->list + 8);
    DWORD count = *(DWORD *)(walk->list + 4);
    // As the engine's record of list B does, its unused argument included.
    if (walk->loop == RIGID) rigid_sort(items, items + (size_t)count * RENDER_ITEM_SIZE, (int)count, walk->pass_bit);
    DWORD chunk_items = max((DWORD)chunk_min_items, (count + MAX_CHUNKS - 1) / MAX_CHUNKS);
    LONG64 generation = (claim_word >> 32) + 1;
    // A helper preempted inside claim_chunks must see a new generation before job changes, or it could claim from it.
    InterlockedExchange64(&claim_word, generation << 32 | 0x7fffffff);
    unsigned short x87;
    __asm__ volatile("fnstcw %0" : "=m"(x87));
    job = (Job){walk->loop, items, *(BYTE **)(walk->node + 0x78), count, chunk_items, walk->pass_bit, walk->alternate_list & 0xff,
                (LONG)((count + chunk_items - 1) / chunk_items), walk->scale, _mm_getcsr(), x87};
    waited = 0;
    trace_begin(&split_trace_table, &split_trace_table.traces[job.loop]);
    generation++;
    InterlockedExchange64(&claim_word, generation << 32 | 1);
    WakeByAddressAll((void *)&claim_word);
    // The caller takes the first chunk: it is needed first, and the merge just left its items in the caller's cache.
    if (job.chunk_count) run_chunk(0, generation, 0);
    return generation;
}

// Runs a chunk here if no helper has claimed it yet, then re-flags its first record against the previous chunk's last.
static ChunkOutput *finish_chunk(LONG chunk, LONG64 generation, ItemState *previous) {
    LONG64 unclaimed = generation << 32 | chunk;
    if (chunk_done[chunk] != generation && claim_word == unclaimed && InterlockedCompareExchange64(&claim_word, unclaimed + 1, unclaimed) == unclaimed)
        run_chunk(chunk, generation, 0);
    uint64_t started = trace_now(&split_trace_table);
    while (chunk_done[chunk] != generation) _mm_pause();
    if (started) waited += __builtin_ia32_rdtsc() - started;
    ChunkOutput *output = &outputs[chunk];
    if (output->count) {
        output->records[0].flags = changed_flags(previous, &output->first);
        *previous = output->last;
    }
    return output;
}

// Only the walk of list A has the engine's other way of recording.
static BOOL records_alternately(int loop) {
    return loop == WALK && api->engine[ALTERNATE_MODE_RVA];
}

static void split_walk(const Walk *walk) {
    LONG64 generation = start_job(walk), records = 0;
    ItemState previous = no_item;
    for (LONG chunk = 0; chunk < job.chunk_count; chunk++) {
        ChunkOutput *output = finish_chunk(chunk, generation, &previous);
        for (DWORD i = 0; i < output->count; i++) {
            Record *record = &output->records[i];
            if (records_alternately(walk->loop))
                alternate_record(walk->node + 0x1cc, record->lod, job.items + (size_t)record->index * RENDER_ITEM_SIZE, record->flags, 1);
            else
                ((RecordFn)(*(void ***)record->lod)[0xa8 / 4])(record->lod, record->index, record->flags);
        }
        records += output->count;
    }
    // The caller waits between the chunks it records, so its waiting is summed up.
    uint64_t ended = trace_now(&split_trace_table);
    trace_end(&split_trace_table.traces[walk->loop], ended - waited, ended);
    volatile WalkStats *stats = &walk_stats[walk->loop];
    stats->split_calls++;
    stats->items += job.count;
    stats->records += records;
    stats->chunks += job.chunk_count;
}

void __attribute__((used)) walksplit_log_record(BYTE *lod, DWORD index, DWORD flags) {
    if (!walksplit_verifying) return;
    if (logged_count == logged_capacity) {
        logged_capacity = logged_capacity ? logged_capacity * 2 : 4096;
        logged = realloc(logged, (size_t)logged_capacity * sizeof *logged);
    }
    logged[logged_count++] = (Record){lod, index, flags};
}

// Replaces a loop's record call (the vtable's +0xa8); returns past the patch's nop and stays in place after verifying.
void walksplit_record_spy(void);
__asm__(".text\n.intel_syntax noprefix\n"
        ".globl _walksplit_record_spy\n"
        "_walksplit_record_spy:\n"
        "  push ecx\n"
        "  push dword ptr [esp + 0xc]\n"
        "  push dword ptr [esp + 0xc]\n"
        "  push ecx\n"
        "  call _walksplit_log_record\n"
        "  add esp, 0xc\n"
        "  pop ecx\n"
        "  mov eax, dword ptr [ecx]\n"
        "  jmp dword ptr [eax + 0xa8]\n"
        ".att_syntax\n");

// Patched from the loops' only caller thread, between them, with the others suspended.
static BOOL patch_record_call(int loop) {
    BYTE *site = api->engine + record_calls[loop].rva, call[sizeof record_calls[loop].call];
    LONG offset = (LONG)((BYTE *)(void *)walksplit_record_spy - (site + 5));
    call[0] = 0xe8;
    memcpy(call + 1, &offset, sizeof offset);
    call[5] = 0x90;
    const char *error = api->patch(site, record_calls[loop].call, call, sizeof call);
    if (error) api->log_line("walkverify is off: %s's record call: %s", loop_names[loop], error);
    return record_call_patched[loop] = !error;
}

static void engine_walk(const Walk *walk) {
    if (walk->loop == WALK) original_walk(walk->node, walk->pass_bit, walk->scale, walk->alternate_list);
    else original_rigid_record(walk->node, walk->pass_bit, walk->scale);
}

// The engine's loop makes the records; the split's are only predicted and compared.
static void verify_walk(const Walk *walk) {
    if (!record_call_patched[walk->loop] && !patch_record_call(walk->loop)) {
        verify = 0;
        engine_walk(walk);
        return;
    }
    LONG64 generation = start_job(walk);
    ItemState previous = no_item;
    for (LONG chunk = 0; chunk < job.chunk_count; chunk++) finish_chunk(chunk, generation, &previous);
    logged_count = 0;
    walksplit_verifying = !records_alternately(walk->loop);
    engine_walk(walk);
    if (!walksplit_verifying) return;
    walksplit_verifying = FALSE;
    DWORD position = 0, mismatched = 0;
    for (LONG chunk = 0; chunk < job.chunk_count; chunk++)
        for (DWORD i = 0; i < outputs[chunk].count; i++, position++) {
            Record *predicted = &outputs[chunk].records[i];
            if (position >= logged_count || memcmp(predicted, &logged[position], sizeof *predicted)) mismatched++;
        }
    volatile WalkStats *stats = &walk_stats[walk->loop];
    stats->verified_calls++;
    stats->verified_records += logged_count;
    stats->mismatched_records += mismatched;
    if (position != logged_count) stats->mismatched_counts++;
    logged_count = 0;
}

static void take_walk(const Walk *walk, BOOL enabled) {
    // The split has one job and one helper set, so only the one thread drawing the frame splits.
    if (GetCurrentThreadId() != s2_render_thread(api)) {
        engine_walk(walk);
        return;
    }
    if (walk->list[0x24]) merge(walk->list);
    if (verify && *api->fix_enabled) {
        verify_walk(walk);
        return;
    }
    if (!*api->fix_enabled || !enabled || *(DWORD *)(walk->list + 4) < (DWORD)split_min_items) {
        walk_stats[walk->loop].serial_calls++;
        engine_walk(walk);
        return;
    }
    split_walk(walk);
}

static void __attribute__((thiscall)) walk_hook(BYTE *node, DWORD pass_bit, float scale, DWORD alternate_list) {
    Walk walk = {WALK, node, node + ((BYTE)alternate_list ? 0x118 : 0x90), pass_bit, scale, alternate_list};
    take_walk(&walk, split_enabled);
}

static void __attribute__((thiscall)) rigid_record_hook(BYTE *node, DWORD pass_bit, float scale) {
    Walk walk = {RIGID, node, node + 0xd4, pass_bit, scale, 0};
    take_walk(&walk, rigid_enabled);
}

static void report(BOOL start) {
    if (start) {
        memset((void *)walk_stats, 0, sizeof walk_stats);
        return;
    }
    for (int loop = 0; loop < LOOPS; loop++) {
        volatile WalkStats *s = &walk_stats[loop];
        api->log_line("  %s: %lld split walks (%.0f items, %.0f records, %.1f chunks each), %lld serial", loop_names[loop], s->split_calls,
                      s->split_calls ? (double)s->items / s->split_calls : 0.0, s->split_calls ? (double)s->records / s->split_calls : 0.0,
                      s->split_calls ? (double)s->chunks / s->split_calls : 0.0, s->serial_calls);
        if (s->verified_calls)
            api->log_line("  %s verify: %lld walks, %lld records, %lld mismatched records, %lld walks with a different record count", loop_names[loop],
                          s->verified_calls, s->verified_records, s->mismatched_records, s->mismatched_counts);
    }
}

static const char *install_rigid(void) {
    const char *mismatch = S2_CHECK_ENGINE(api, rigidsplit_checks);
    if (mismatch) return mismatch;
    rigid_sort = (RigidSortFn)(api->engine + RIGID_SORT_RVA);
    const char *error =
        api->hook(api->engine + RIGID_RECORD_RVA, rigid_prologue, sizeof rigid_prologue, (const void *)rigid_record_hook, (void **)&original_rigid_record);
    if (error) return error;
    api->register_switch("rigidsplit", &rigid_enabled, report);
    return NULL;
}

__declspec(dllexport) const char *s2_module_main(const S2Api *host) {
    const char *mismatch = S2_CHECK_ENGINE(host, walksplit_checks);
    if (mismatch) return mismatch;
    api = host;
    if (memcmp(api->engine + record_calls[WALK].rva, record_calls[WALK].call, sizeof record_calls[WALK].call) ||
        !s2_prologue_ready(api->engine + WALK_RVA, walk_prologue, sizeof walk_prologue))
        return "the walk differs from the analysed build";
    lod_lookup = (LodLookupFn)(api->engine + LOD_LOOKUP_RVA);
    merge = (MergeFn)(api->engine + MERGE_RVA);
    alternate_record = (AlternateRecordFn)(api->engine + ALTERNATE_RECORD_RVA);
    int helpers = helper_count(api, L"unit_list_worker_threads", HELPERS);
    for (int i = 0; i < helpers; i++) {
        HANDLE thread = CreateThread(NULL, 0, helper, (LPVOID)(intptr_t)(i + 1), 0, NULL);
        if (!thread) return "CreateThread failed";
        CloseHandle(thread);
    }
    const char *error = api->hook(api->engine + WALK_RVA, walk_prologue, sizeof walk_prologue, (const void *)walk_hook, (void **)&original_walk);
    if (error) return error;
    api->register_switch("walksplit", &split_enabled, report);
    api->register_switch("walkverify", &verify, report);
    api->end_fix(NULL);
    api->begin_fix("rigidsplit");
    return install_rigid();
}
