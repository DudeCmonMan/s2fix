#define _WIN32_WINNT 0x0A00
#include "../s2module.h"
#include "../helpercount.h"
#include "../spinwait.h"
#include "../splittrace.h"
#include "../batchcopy.h"
#include "../checks/batchsplit.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>

// Splits the soldier batch and the loop filling its arrays over helpers; every list keeps the same items in order.
#define BATCH_RVA 0x14bab30
#define PER_OBJECT_RVA 0x14b9180
#define APPEND_RVA 0x14da700
#define PUSH_BACK_RVA 0x98b40
#define INITIAL_VALUE_RVA 0x15c2778
#define RIGID_SORT_RVA (0x1ca9588 + 0x5c)
#define FLAGS_OFFSET 0xf4
#define LOOP_ENTRY_RVA 0x2b491f
#define LOOP_WORLD_CALL_RVA 0x2b4941
#define LOOP_DONE_RVA 0x2b4ab3
#define WORLD_RVA 0x50b5d0
#define SHADE_RVA 0x298170
#define HAS_VALUE_RVA 0x2e5380
#define NO_VALUE_RVA 0x91110
#define VALUE_RANGE_RVA (0x1929a90 + 0x5c)
#define VALUE_FLOOR_RVA 0x15c25d0
#define SAVED_DWORDS 9
#define WORLD_SIZE 0x30
#define EXTRA_SIZE 0x5c
#define SOLDIER_SIZE (WORLD_SIZE + EXTRA_SIZE + 7 * 4)
#define HELPER_SPIN_ROUNDS 20000
// Set by the contention fix: spin briefly between a frame's jobs, then sleep instead of spinning into the draw phase.
__declspec(dllexport) volatile LONG short_spin_enabled;
__declspec(dllexport) volatile LONG short_spin_us = 50;

typedef void(__attribute__((thiscall)) *BatchFn)(BYTE *node, const DWORD *handles, DWORD count, void *view, BYTE *transforms, BYTE *extras,
                                                 const DWORD *groups, BYTE *a7, const float *values);
typedef void(__attribute__((thiscall)) *PerObjectFn)(BYTE *object, DWORD part, void *view, BYTE *transform, BYTE *a7, BYTE *extra, DWORD group,
                                                     DWORD *flags, DWORD zero8, float value, DWORD zero10, DWORD instance_slot, DWORD zero12,
                                                     DWORD zero13, DWORD zero14, DWORD zero15, DWORD zero16);
typedef void(__attribute__((thiscall)) *PushBackFn)(BYTE *vector, const DWORD *value);
typedef BYTE *(__attribute__((thiscall)) *WorldFn)(const BYTE *tracker, BYTE *out);
typedef float(__attribute__((thiscall)) *ShadeFn)(const BYTE *display, const DWORD *position_and_height);
typedef BOOLEAN(__attribute__((thiscall)) *HasValueFn)(const BYTE *entity);
typedef void (*RecordBatchFn)(BYTE *const *trackers, DWORD count);

typedef struct {
    BYTE *node;
    const DWORD *handles, *groups;
    void *view;
    BYTE *transforms, *extras, *a7;
    const float *values;
    DWORD instance_slot;
} Batch;

// A group's arrays, one slot a soldier; the batch takes all but shades and heights.
typedef struct {
    BYTE *worlds, *extras;
    DWORD *handles, *groups, *heights, (*masks)[2];
    float *shades, *values;
} SoldierArrays;

typedef struct {
    BYTE *const *trackers;
    const BYTE *display;
    const float *one;
    float full_value;
    SoldierArrays out;
    volatile LONG unknown_class;
} SoldierLoop;

typedef void (*ChunkFn)(void *work, int worker, LONG chunk, DWORD first, DWORD end);

typedef struct {
    ChunkFn run;
    void *work;
    SplitTrace *trace;
    DWORD count, chunk_objects;
    LONG chunk_count;
    unsigned int csr;
    unsigned short x87;
} Job;

typedef struct {
    uint64_t waiting, done;
} JobTimes;

typedef struct {
    LONG64 split_calls, split_objects, chunks, serial_calls, ticks, grown_items;
    LONG64 verified_calls, verified_items, mismatched_items, mismatched_counts;
} SplitStats;

typedef struct {
    LONG64 split_groups, split_soldiers, serial_groups, refused_groups, ticks;
    LONG64 verified_soldiers, mismatched_slots;
} LoopStats;

enum { TRACE_LOOP, TRACE_BATCH };

__declspec(dllexport) volatile SplitStats split_stats;
__declspec(dllexport) volatile LoopStats loop_stats;
__declspec(dllexport) SplitTraceTable split_trace_table = {.count = 2, .traces = {{.name = "soldier loop"}, {.name = "batch"}}};
__declspec(dllexport) volatile LONG split_enabled = 1;
__declspec(dllexport) volatile LONG verify = 0;
__declspec(dllexport) volatile LONG split_min_objects = 16, chunk_min_objects = 4;
__declspec(dllexport) volatile LONG soldier_loop_enabled = 1;
__declspec(dllexport) volatile LONG loop_verify = 0;
// A smaller group saves less than waking a sleeping helper costs.
__declspec(dllexport) volatile LONG loop_min_soldiers = 64, loop_chunk_min = 16;
// Helpers past the limit sleep.
__declspec(dllexport) volatile LONG helper_limit = HELPERS;
__declspec(dllexport) DWORD helper_threads[HELPERS];

static const BYTE batch_prologue[] = {0x83, 0xec, 0x1c, 0xf3, 0x0f, 0x10, 0x0d, 0x78, 0x27, 0x5c, 0x11};
static const BYTE append_prologue[] = {0x83, 0xec, 0x1c, 0x80, 0x7c, 0x24, 0x24, 0x00};
static const BYTE loop_entry[] = {0x89, 0x54, 0x24, 0x24, 0xeb, 0x04};
static const S2Api *api;
static BatchFn original_batch;
static AppendFn original_append;
static PerObjectFn per_object;
static DWORD capture_slot;
static Capture engine_capture;
static volatile LONG64 chunk_done[MAX_CHUNKS];
static Job job;
// High 32 bits: job generation; low 32 bits: next chunk to claim. Swapped as one, so a stale claim fails.
static volatile LONG64 claim_word;
static volatile LONG main_thread;
static BOOL busy;
static RecordBatchFn record_batch;
static SoldierArrays engine_arrays, verify_arrays;
static DWORD verify_count;
void *soldier_loop_done;

static BOOL on_main_thread(void) {
    LONG self = (LONG)GetCurrentThreadId();
    InterlockedCompareExchange(&main_thread, self, 0);
    return main_thread == self;
}

static BOOL instancing_active(const BYTE *node) {
    return node[0x1c8] && !node[0x1ca] && *(const DWORD *)(node + 0x1c0);
}

// The callers ignore the returned index.
static DWORD __attribute__((thiscall)) append_hook(BYTE *list, const BYTE *item, DWORD parallel) {
    Capture *capture = TlsGetValue(capture_slot);
    if (!capture) return original_append(list, item, parallel);
    capture_item(capture, list, item);
    return 0;
}

// Mirrors the batch's per-object loop (0x114baba6) over [first, end), with its change flags.
static void run_objects(const Batch *batch, DWORD first, DWORD end) {
    BYTE *node = batch->node;
    DWORD flags = 0x11e, last_group = 0xffffffff, last_effect = 0xffffffff;
    float last_value = *(const float *)(api->engine + INITIAL_VALUE_RVA);
    if (first) {
        DWORD previous = batch->handles[first - 1] & 0xffff;
        last_group = batch->groups[first - 1];
        if (previous < *(DWORD *)(node + 0x1c)) last_effect = *(DWORD *)((*(BYTE ***)(node + 0x20))[previous] + 0x54);
        if (batch->values) last_value = batch->values[first - 1];
    }
    for (DWORD i = first; i < end; i++) {
        DWORD index = batch->handles[i] & 0xffff, part = batch->handles[i] >> 16;
        BYTE *object = index < *(DWORD *)(node + 0x1c) ? (*(BYTE ***)(node + 0x20))[index] : NULL;
        if (batch->groups[i] != last_group) {
            flags |= 2;
            last_group = batch->groups[i];
        }
        DWORD effect = *(DWORD *)(object + 0x54);
        if (effect != last_effect || effect == 0xffffffff) {
            flags |= 4;
            last_effect = effect;
        }
        float value = 0.0f;
        if (batch->values) {
            value = batch->values[i];
            if (!(value == last_value)) {
                flags |= 8;
                last_value = value;
            }
        }
        per_object(object, part, batch->view, batch->transforms + (size_t)i * 0x30, batch->a7 + (size_t)i * 8, batch->extras + (size_t)i * 0x5c, batch->groups[i],
                   &flags, 0, value, 0, batch->instance_slot, 0, 0, 0, 0, 0);
    }
}

static void run_batch(void *work, int worker, LONG chunk, DWORD first, DWORD end) {
    Capture *capture = chunk ? capture_begin(worker, claim_word >> 32) : NULL;
    TlsSetValue(capture_slot, capture);
    run_objects(work, first, end);
    TlsSetValue(capture_slot, NULL);
    if (capture) capture_end(worker, capture, chunk);
}

static void run_chunk(LONG chunk, LONG64 generation, int worker) {
    DWORD first = chunk * job.chunk_objects, end = min(first + job.chunk_objects, job.count);
    uint64_t started = trace_now(&split_trace_table);
    job.run(job.work, worker, chunk, first, end);
    trace_chunk(&split_trace_table, job.trace, worker, started, end - first);
    InterlockedExchange64(&chunk_done[chunk], generation);
}

static void claim_chunks(LONG64 generation, int worker) {
    for (;;) {
        LONG64 claim = claim_word;
        if (claim >> 32 != generation || (LONG)(claim & 0xffffffff) >= job.chunk_count) break;
        if (InterlockedCompareExchange64(&claim_word, claim + 1, claim) != claim) continue;
        run_chunk((LONG)(claim & 0xffffffff), generation, worker);
        place_captures(worker, chunk_done);
    }
}

static DWORD WINAPI helper(LPVOID number) {
    int worker = (int)(intptr_t)number;
    LONG64 seen = 0;
    for (;;) {
        if (worker > helper_limit) {
            Sleep(20);
            continue;
        }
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
        unsigned short x87 = job.x87;
        _mm_setcsr(job.csr);
        __asm__ volatile("fldcw %0" : : "m"(x87));
        claim_chunks(seen, worker);
    }
    return 0;
}

// The caller takes chunk 0, whose list appends go straight into the lists, then helps with what is left.
static JobTimes run_job(ChunkFn run, void *work, DWORD count, DWORD min_chunk, SplitTrace *trace) {
    DWORD chunk_objects = max(min_chunk, (count + MAX_CHUNKS - 1) / MAX_CHUNKS);
    LONG64 generation = (claim_word >> 32) + 1;
    // A helper preempted inside claim_chunks must see a new generation before job changes, or it could claim from it.
    InterlockedExchange64(&claim_word, generation << 32 | 0x7fffffff);
    unsigned short x87;
    __asm__ volatile("fnstcw %0" : "=m"(x87));
    job = (Job){run, work, trace, count, chunk_objects, (LONG)((count + chunk_objects - 1) / chunk_objects), _mm_getcsr(), x87};
    trace_begin(&split_trace_table, trace);
    generation++;
    InterlockedExchange64(&claim_word, generation << 32 | 1);
    WakeByAddressAll((void *)&claim_word);
    run_chunk(0, generation, 0);
    claim_chunks(generation, 0);
    JobTimes times = {trace_now(&split_trace_table), 0};
    for (LONG chunk = 0; chunk < job.chunk_count; chunk++)
        while (chunk_done[chunk] != generation) _mm_pause();
    times.done = trace_now(&split_trace_table);
    return times;
}

// Mirrors the batch's instancing setup (0x114bab5b), run once as the batch does.
static DWORD prepare_instancing(BYTE *node, void *view) {
    DWORD value = (DWORD)(uintptr_t)view;
    node[0x1c9] = 1;
    ((PushBackFn)(api->engine + PUSH_BACK_RVA))(node + 0x17c, &value);
    return *(DWORD *)(node + 0x180) - 1;
}

static BOOL same_item(const BYTE *a, const BYTE *b) {
    return !memcmp(a, b, FLAGS_OFFSET) && !memcmp(a + FLAGS_OFFSET + 4, b + FLAGS_OFFSET + 4, 0x121 - FLAGS_OFFSET - 4) &&
           !memcmp(a + 0x124, b + 0x124, 0x135 - 0x124);
}

static void split_batch(Batch *batch, DWORD count) {
    LARGE_INTEGER started, ended;
    QueryPerformanceCounter(&started);
    SplitTrace *trace = &split_trace_table.traces[TRACE_BATCH];
    JobTimes times = run_job(run_batch, batch, count, chunk_min_objects, trace);
    split_stats.grown_items += finish_appends(job.chunk_count, claim_word >> 32, original_append);
    trace_end(trace, times.waiting, times.done);
    QueryPerformanceCounter(&ended);
    split_stats.split_calls++;
    split_stats.split_objects += count;
    split_stats.chunks += job.chunk_count;
    split_stats.ticks += ended.QuadPart - started.QuadPart;
}

// The engine's batch runs with its appends captured, then the split one for real; what each list gained is compared.
static void verify_batch(BYTE *node, const DWORD *handles, DWORD count, void *view, BYTE *transforms, BYTE *extras, const DWORD *groups, BYTE *a7,
                         const float *values) {
    capture_clear(&engine_capture);
    TlsSetValue(capture_slot, &engine_capture);
    original_batch(node, handles, count, view, transforms, extras, groups, a7, values);
    TlsSetValue(capture_slot, NULL);
    DWORD counts_before[MAX_LISTS];
    for (int i = 0; i < engine_capture.list_count; i++) counts_before[i] = ((const DWORD *)engine_capture.lists[i].list)[1];
    Batch batch = {node, handles, groups, view, transforms, extras, a7, values, *(DWORD *)(node + 0x180) - 1};
    split_batch(&batch, count);
    BOOL counts_differ = engine_capture.overflowed;
    for (int i = 0; i < engine_capture.list_count; i++) {
        const CapturedList *expected = &engine_capture.lists[i];
        const DWORD *list = (const DWORD *)expected->list;
        const BYTE *items = (const BYTE *)(uintptr_t)list[2] + (size_t)counts_before[i] * RENDER_ITEM_SIZE;
        DWORD added = list[1] - counts_before[i];
        counts_differ |= added != expected->count;
        for (DWORD k = 0; k < min(added, expected->count); k++)
            split_stats.mismatched_items += !same_item(items + (size_t)k * RENDER_ITEM_SIZE, expected->items + (size_t)k * RENDER_ITEM_SIZE);
        split_stats.verified_items += expected->count;
    }
    // Lists the engine's batch left alone.
    for (LONG chunk = 1; chunk < job.chunk_count; chunk++)
        for (int i = 0; i < chunk_appends[chunk].list_count; i++) {
            BOOL known = FALSE;
            for (int k = 0; k < engine_capture.list_count; k++) known |= engine_capture.lists[k].list == chunk_appends[chunk].lists[i];
            counts_differ |= !known;
        }
    split_stats.verified_calls++;
    split_stats.mismatched_counts += counts_differ;
}

// FSR redirects the loop's world call to record the group's trackers; any other redirect keeps the engine's loop.
static BOOL find_recorder(void) {
    static BYTE *found;
    BYTE *call = api->engine + LOOP_WORLD_CALL_RVA, *target = call + 5 + *(LONG *)(call + 1);
    if (target == found) return TRUE;
    found = NULL;
    record_batch = NULL;
    if (target != api->engine + WORLD_RVA) {
        HMODULE owner;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)target, &owner))
            return FALSE;
        record_batch = (RecordBatchFn)(void *)GetProcAddress(owner, "fsr_record_batch");
        if (!record_batch) return FALSE;
    }
    found = target;
    return TRUE;
}

// On the x87 as the engine does it: the control word's precision decides the last bits.
static float distance_value(const float *range, const float *distance, const float *one) {
    float value;
    __asm__("flds %1\n\tfdivrs %2\n\tfsubrs %3\n\tfstps %0" : "=m"(value) : "m"(*range), "m"(*distance), "m"(*one) : "st");
    return value;
}

// Mirrors the engine's loop (0x102b4925) over [first, end). Another class's answer may not be safe on a helper.
static void run_soldiers(void *work, int worker, LONG chunk, DWORD first, DWORD end) {
    (void)worker, (void)chunk;
    SoldierLoop *loop = work;
    const SoldierArrays *out = &loop->out;
    BYTE *engine = api->engine;
    for (DWORD i = first; i < end; i++) {
        const BYTE *tracker = loop->trackers[i], *entity = *(BYTE **)(tracker + 8);
        HasValueFn has_value = (*(HasValueFn **)entity)[0x110 / 4];
        if ((BYTE *)(void *)has_value != engine + HAS_VALUE_RVA && (BYTE *)(void *)has_value != engine + NO_VALUE_RVA) {
            loop->unknown_class = 1;
            return;
        }
        BYTE matrix[64] __attribute__((aligned(16)));
        ((WorldFn)(engine + WORLD_RVA))(tracker, matrix);
        memcpy(out->worlds + (size_t)i * WORLD_SIZE, matrix, WORLD_SIZE);
        memcpy(out->extras + (size_t)i * EXTRA_SIZE, *(BYTE **)(tracker + 0x14) + 0x24, EXTRA_SIZE);
        out->groups[i] = *(DWORD *)(tracker + 0x1d0);
        out->handles[i] = *(DWORD *)(tracker + 0xd0);
        out->masks[i][0] = out->masks[i][1] = 0;
        out->heights[i] = *(DWORD *)(tracker + 0x1c);
        DWORD place[4] __attribute__((aligned(16))) = {*(DWORD *)(matrix + 0xc), *(DWORD *)(matrix + 0x1c), *(DWORD *)(matrix + 0x2c),
                                                       *(DWORD *)(tracker + 0x1c)};
        out->shades[i] = ((ShadeFn)(engine + SHADE_RVA))(loop->display, place);
        float value = 0.0f;
        if (has_value(entity)) {
            value = loop->full_value;
            if (!entity[0xf0]) {
                value = distance_value((const float *)(engine + VALUE_RANGE_RVA), (const float *)(entity + 0x1fc), loop->one);
                value = _mm_cvtss_f32(_mm_max_ss(_mm_set_ss(value), _mm_load_ss((const float *)(engine + VALUE_FLOOR_RVA))));
            }
        }
        out->values[i] = value;
    }
}

static SoldierArrays private_arrays(DWORD count) {
    static BYTE *block;
    static DWORD capacity;
    if (count > capacity) block = realloc(block, (size_t)(capacity = count) * SOLDIER_SIZE);
    BYTE *extras = block + (size_t)count * WORLD_SIZE;
    DWORD *dwords = (DWORD *)(extras + (size_t)count * EXTRA_SIZE);
    return (SoldierArrays){.worlds = block,
                           .extras = extras,
                           .handles = dwords,
                           .groups = dwords + count,
                           .heights = dwords + 2 * count,
                           .masks = (DWORD(*)[2])(dwords + 3 * count),
                           .shades = (float *)(dwords + 5 * count),
                           .values = (float *)(dwords + 6 * count)};
}

// At the batch, once the engine's loop has filled its own arrays; the masks aren't compared, they are written in between.
static void compare_loop(void) {
    const SoldierArrays *a = &engine_arrays, *b = &verify_arrays;
    for (DWORD i = 0; i < verify_count; i++)
        loop_stats.mismatched_slots += (memcmp(a->worlds + (size_t)i * WORLD_SIZE, b->worlds + (size_t)i * WORLD_SIZE, WORLD_SIZE) != 0) +
                                       (memcmp(a->extras + (size_t)i * EXTRA_SIZE, b->extras + (size_t)i * EXTRA_SIZE, EXTRA_SIZE) != 0) +
                                       (a->handles[i] != b->handles[i]) + (a->groups[i] != b->groups[i]) + (a->heights[i] != b->heights[i]) +
                                       (memcmp(&a->shades[i], &b->shades[i], 4) != 0) + (memcmp(&a->values[i], &b->values[i], 4) != 0);
    loop_stats.verified_soldiers += verify_count;
    verify_count = 0;
}

// Called by the stub at the loop's entry; FALSE runs the engine's loop, which writes every slot again.
BOOL __attribute__((used)) split_soldier_loop(const DWORD *saved) {
    const DWORD *frame = saved + SAVED_DWORDS;
    DWORD first = frame[0x3c / 4], count = frame[0x34 / 4] - first;
    if (!*api->fix_enabled || (!soldier_loop_enabled && !loop_verify) || count < (DWORD)loop_min_soldiers || !on_main_thread()) {
        loop_stats.serial_groups++;
        return FALSE;
    }
    if (!find_recorder()) {
        loop_stats.refused_groups++;
        return FALSE;
    }
    SoldierLoop loop = {.trackers = *(BYTE *const **)(frame[0x64 / 4] + 8) + first,
                        .display = (const BYTE *)frame[0x7c / 4],
                        .one = (const float *)&frame[0xcc / 4],
                        .full_value = (float)(LONG)saved[4],
                        .out = {.worlds = *(BYTE **)(frame[0x5c / 4] + 8),
                                .extras = (BYTE *)frame[0x48 / 4],
                                .handles = (DWORD *)frame[0x60 / 4],
                                .groups = (DWORD *)frame[0x4c / 4],
                                .heights = (DWORD *)frame[0x58 / 4],
                                .masks = (DWORD(*)[2])frame[0x50 / 4],
                                .shades = (float *)frame[0x54 / 4],
                                .values = (float *)frame[0x40 / 4]}};
    verify_count = 0;
    if (loop_verify) {
        engine_arrays = loop.out;
        loop.out = verify_arrays = private_arrays(count);
    }
    LARGE_INTEGER started, ended;
    QueryPerformanceCounter(&started);
    SplitTrace *trace = &split_trace_table.traces[TRACE_LOOP];
    JobTimes times = run_job(run_soldiers, &loop, count, loop_chunk_min, trace);
    trace_end(trace, times.waiting, times.done);
    if (loop.unknown_class) {
        loop_stats.refused_groups++;
        return FALSE;
    }
    if (loop_verify) {
        verify_count = count;
        return FALSE;
    }
    if (record_batch) record_batch(loop.trackers, count);
    QueryPerformanceCounter(&ended);
    loop_stats.split_groups++;
    loop_stats.split_soldiers += count;
    loop_stats.ticks += ended.QuadPart - started.QuadPart;
    return TRUE;
}

// Enters the loop, or skips it with edi the group's end; all else the loop leaves is rewritten before it is read.
void soldier_loop_stub(void);
__asm__(".text\n.intel_syntax noprefix\n"
        ".globl _soldier_loop_stub\n"
        "_soldier_loop_stub:\n"
        "  mov [esp + 0x28], edx\n"
        "  pushad\n"
        "  mov eax, esp\n"
        "  push eax\n"
        "  call _split_soldier_loop\n"
        "  add esp, 4\n"
        "  test eax, eax\n"
        "  popad\n"
        "  jnz 1f\n"
        "  ret\n"
        "1:\n"
        "  mov edi, [esp + 0x38]\n"
        "  add esp, 4\n"
        "  jmp dword ptr [_soldier_loop_done]\n"
        ".att_syntax\n");

// Items hold their chunk's flags (+0xf4), read only without instancing or variant_rigid_sort, so split only with both.
static void __attribute__((thiscall)) batch_hook(BYTE *node, const DWORD *handles, DWORD count, void *view, BYTE *transforms, BYTE *extras,
                                                 const DWORD *groups, BYTE *a7, const float *values) {
    if (verify_count == count && engine_arrays.worlds == transforms) compare_loop();
    if (!*api->fix_enabled || (!split_enabled && !verify) || count < (DWORD)split_min_objects || busy || !on_main_thread() || !instancing_active(node) ||
        !api->engine[RIGID_SORT_RVA]) {
        split_stats.serial_calls++;
        original_batch(node, handles, count, view, transforms, extras, groups, a7, values);
        return;
    }
    busy = TRUE;
    if (verify) {
        verify_batch(node, handles, count, view, transforms, extras, groups, a7, values);
        busy = FALSE;
        return;
    }
    Batch batch = {node, handles, groups, view, transforms, extras, a7, values, prepare_instancing(node, view)};
    split_batch(&batch, count);
    busy = FALSE;
}

static void report(BOOL start) {
    if (start) {
        memset((void *)&split_stats, 0, sizeof split_stats);
        return;
    }
    volatile SplitStats *s = &split_stats;
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    api->log_line("  batchsplit: %lld split batches (%.0f objects, %.1f chunks, %.1f us each), %lld items appended one by one as their list grew, "
                  "%lld serial",
                  s->split_calls, s->split_calls ? (double)s->split_objects / s->split_calls : 0.0, s->split_calls ? (double)s->chunks / s->split_calls : 0.0,
                  s->split_calls ? 1e6 * s->ticks / frequency.QuadPart / s->split_calls : 0.0, s->grown_items, s->serial_calls);
    if (s->verified_calls)
        api->log_line("  batchsplit verify: %lld batches, %lld items, %lld differ from the engine's, %lld batches with different lists or counts",
                      s->verified_calls, s->verified_items, s->mismatched_items, s->mismatched_counts);
}

static void report_loop(BOOL start) {
    if (start) {
        memset((void *)&loop_stats, 0, sizeof loop_stats);
        return;
    }
    volatile LoopStats *s = &loop_stats;
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    api->log_line("  soldierloop: %lld split groups (%.0f soldiers, %.1f us each), %lld small or not split, %lld with an unknown class or call",
                  s->split_groups, s->split_groups ? (double)s->split_soldiers / s->split_groups : 0.0,
                  s->split_groups ? 1e6 * s->ticks / frequency.QuadPart / s->split_groups : 0.0, s->serial_groups, s->refused_groups);
    if (s->verified_soldiers)
        api->log_line("  soldierloop verify: %lld soldiers, %lld slots differ from the engine's", s->verified_soldiers, s->mismatched_slots);
}

static const char *install_soldier_loop(void) {
    const char *mismatch = S2_CHECK_ENGINE(api, soldierloop_checks);
    if (mismatch) return mismatch;
    BYTE *site = api->engine + LOOP_ENTRY_RVA, call[sizeof loop_entry] = {0xe8, 0, 0, 0, 0, 0x90};
    LONG offset = (LONG)((BYTE *)(void *)soldier_loop_stub - (site + 5));
    memcpy(call + 1, &offset, sizeof offset);
    soldier_loop_done = api->engine + LOOP_DONE_RVA;
    const char *error = api->patch(site, loop_entry, call, sizeof call);
    if (error) return error;
    api->register_switch("soldierloop", &soldier_loop_enabled, report_loop);
    api->register_switch("loopverify", &loop_verify, report_loop);
    return NULL;
}

__declspec(dllexport) const char *s2_module_main(const S2Api *host) {
    const char *mismatch = S2_CHECK_ENGINE(host, batchsplit_checks);
    if (mismatch) return mismatch;
    api = host;
    if (!s2_prologue_ready(api->engine + BATCH_RVA, batch_prologue, 3) || !s2_prologue_ready(api->engine + APPEND_RVA, append_prologue, sizeof append_prologue))
        return "the batch or the list append differs from the analysed build";
    capture_slot = TlsAlloc();
    if (capture_slot == TLS_OUT_OF_INDEXES) return "TlsAlloc failed";
    per_object = (PerObjectFn)(api->engine + PER_OBJECT_RVA);
    int helpers = helper_count(api, L"soldier_worker_threads", HELPERS);
    for (int i = 0; i < helpers; i++) {
        HANDLE thread = CreateThread(NULL, 0, helper, (LPVOID)(intptr_t)(i + 1), 0, &helper_threads[i]);
        if (!thread) return "CreateThread failed";
        CloseHandle(thread);
    }
    const char *error = api->hook(api->engine + APPEND_RVA, append_prologue, sizeof append_prologue, (const void *)append_hook, (void **)&original_append);
    if (!error)
        error = api->hook(api->engine + BATCH_RVA, batch_prologue, sizeof batch_prologue, (const void *)batch_hook, (void **)&original_batch);
    if (error) return error;
    api->register_switch("batchsplit", &split_enabled, report);
    api->register_switch("batchverify", &verify, report);
    api->end_fix(NULL);
    api->begin_fix("soldierloop");
    return install_soldier_loop();
}
