// The overhaul's own defines, which its includes below need.
#define _WIN32_WINNT 0x0A00
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <intrin.h>
#include <malloc.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>

// The overhaul against a stand-in engine whose allocations end at a no-access page: a load must leave no writer reading
// the old scene, and the library scan must skip memory that only looks like a parameter (s2fix issue 7's crashes).
static void *guarded_malloc(size_t bytes) {
    size_t rounded = (bytes + 15) & ~(size_t)15, pages = (rounded + 4095) / 4096;
    BYTE *base = VirtualAlloc(NULL, (pages + 1) * 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD protection;
    if (!base || !VirtualProtect(base + pages * 4096, 4096, PAGE_NOACCESS, &protection)) return NULL;
    return base + pages * 4096 - rounded;
}

static void *guarded_calloc(size_t count, size_t bytes) {
    return guarded_malloc(count * bytes);
}

static void guarded_free(void *block) {
    MEMORY_BASIC_INFORMATION region;
    if (block && VirtualQuery(block, &region, sizeof region)) VirtualFree(region.AllocationBase, 0, MEM_RELEASE);
}

#define malloc guarded_malloc
#define calloc guarded_calloc
#define free guarded_free
#undef _WIN32_WINNT
#undef COBJMACROS
#include "modules/overhaul.c"

#define SCENE_BYTES (LIBRARY_OFFSET + LIBRARY_SIZE)
#define UNLOCKED_SLOT 1
#define LOCKED_SLOT 3
// -0.5 as floats, and as a pointer above 2 GB, which this program can't map.
#define REUSED_BYTES 0xbf000000u
// Two shader parameter classes: one keeps a typed copy of its value pointer, one doesn't.
#define TYPED_PARAMETER_RVA 0x174942c
#define PLAIN_PARAMETER_RVA 0x17494b8

typedef struct {
    BYTE *binding, *parameter, *shadow;
} FakeBuffer;

static int failures, checks, scene_changes;
static const char *running;
static BYTE engine_object[FRAME_COUNTER_OFFSET + 4];
static void *effect_vtable[0x5c / 4];
static void **effect = effect_vtable;
static BYTE *written;

static void test_log(const char *format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    scene_changes += strstr(line, "a load replaced the scene") != NULL;
    printf("  log: %s\n", line);
}

static volatile DWORD test_main_thread, test_render_thread;
static volatile LONG test_fixes = 1, test_overlap;
static S2Api test_api = {.fix_enabled = &test_fixes, .log_line = test_log, .main_thread = &test_main_thread, .render_thread = &test_render_thread,
                         .frames_overlap = &test_overlap};

static LONG CALLBACK fault(EXCEPTION_POINTERS *exception) {
    if (exception->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    printf("FAIL %s: access violation reading 0x%lx at %p\n", running, (unsigned long)exception->ExceptionRecord->ExceptionInformation[1],
           exception->ExceptionRecord->ExceptionAddress);
    printf("test_overhaul: %d checks, %d failures before the fault\n", checks, failures);
    fflush(stdout);
    ExitProcess(1);
}

static void check(BOOL ok, const char *what) {
    checks++;
    failures += !ok;
    printf("%s %s\n", ok ? "ok" : "FAIL", what);
}

// The engine's constructor, as far as the overhaul reads it.
static BYTE *new_scene(BYTE *at) {
    memset(at, 0, SCENE_BYTES);
    *(BYTE **)(engine_object + SCENE_OFFSET) = at;
    return at;
}

// The device object and the shadow come from the heap, as the engine's do.
static FakeBuffer add_buffer(BYTE *scene, uint32_t at, uint32_t parameter_at, uint32_t bytes, uint32_t value_offset) {
    BYTE *library = scene + LIBRARY_OFFSET, *device = calloc(1, 0x40);
    FakeBuffer fake = {library + at, library + parameter_at, calloc(1, bytes)};
    *(BYTE **)(device + 0x28) = fake.shadow;
    *(uint32_t *)(device + 0x2c) = bytes;
    *(BYTE **)(fake.binding + 0x1c) = device;
    *(BYTE **)fake.parameter = engine + TYPED_PARAMETER_RVA;
    *(BYTE **)(fake.parameter + 0xc) = fake.binding;
    *(BYTE **)(fake.parameter + 0x14) = *(BYTE **)(fake.parameter + 0x24) = fake.shadow + value_offset;
    return fake;
}

static void write_parameter(void) {
    **(float **)(written + 0x14) += 1.0f;
    touch_hook(written);
}

static BYTE __attribute__((thiscall)) single_writer(BYTE *object, void *view, uint32_t id, void *k) {
    (void)object, (void)view, (void)id, (void)k;
    write_parameter();
    return 1;
}

static BYTE __attribute__((thiscall)) material_writer(BYTE *object, void *view, void *k) {
    (void)object, (void)view, (void)k;
    write_parameter();
    return 1;
}

// One split view on main, as execute_hook runs it: the fork, one writer call in main's range, the join.
static void draw_view(int slot, BYTE *parameter) {
    static ViewSlot view;
    static const WriterArguments args;
    written = parameter;
    wrap_writers(&view);
    begin_values(&main_values);
    split_thread = GetCurrentThreadId();
    values_active = 1;
    call_writer(slot, (BYTE *)&effect, &args);
    values_active = 0;
    write_back_values(&main_values);
    main_values.drawing = FALSE;
}

// After a load the old scene's memory holds other data; a locked slot must not read a buffer pointer from it.
static void stale_learned(void) {
    running = "a locked writer after a load";
    BYTE *old_scene = new_scene(VirtualAlloc(NULL, SCENE_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    FakeBuffer old_buffer = add_buffer(old_scene, 0x1000, 0x2000, 16, 0);
    draw_view(LOCKED_SLOT, old_buffer.parameter);
    int changes = scene_changes;
    WrappedClass *wrapped = wrapped_class(effect_vtable);
    check(wrapped->learned[LOCKED_SLOT][0] == old_buffer.binding, "the locked slot learned the buffer it wrote");
    BYTE *scene = new_scene(VirtualAlloc(NULL, SCENE_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    FakeBuffer buffer = add_buffer(scene, 0x1000, 0x2000, 16, 0);
    for (uint32_t *q = (uint32_t *)old_scene; q < (uint32_t *)(old_scene + SCENE_BYTES); q++) *q = REUSED_BYTES;
    draw_view(LOCKED_SLOT, buffer.parameter);
    check(wrapped->learned[LOCKED_SLOT][0] == buffer.binding && !wrapped->learned[LOCKED_SLOT][1],
          "after a load the slot knows only the new scene's buffer");
    check(*(float *)buffer.shadow == 1.0f, "the new scene's buffer holds the writer's value");
    check(scene_changes == changes + 1, "the load is logged once");
}

// A new scene over the old can put a larger buffer where a smaller one was, past the old reference copy's end.
static void stale_reference(void) {
    running = "an unlocked writer after a load";
    BYTE *region = VirtualAlloc(NULL, SCENE_BYTES + 0x800, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    BYTE *old_scene = new_scene(region);
    FakeBuffer small = add_buffer(old_scene, 0x1000, 0x2000, 16, 0);
    add_buffer(old_scene, 0x800, 0x2100, 4096, 0);
    draw_view(UNLOCKED_SLOT, small.parameter);
    int changes = scene_changes;
    BindingInfo *info = binding_info(small.binding, FALSE);
    check(info && !memcmp(info->reference, small.shadow, 16), "the unlocked slot keeps the bytes of its first write");
    BYTE *scene = new_scene(region + 0x800);
    add_buffer(scene, 0x1000, 0x2000, 16, 0);
    FakeBuffer large = add_buffer(scene, 0x800, 0x2100, 4096, 0);
    check(large.binding == small.binding, "the new scene's larger buffer sits where the old smaller one was");
    draw_view(UNLOCKED_SLOT, large.parameter);
    info = binding_info(large.binding, FALSE);
    check(info && !memcmp(info->reference, large.shadow, 4096) && binding_info_count == 1, "after a load the reference copy is the new buffer's");
    check(scene_changes == changes + 1, "the load is logged once");
}

// Library memory the scan takes for a parameter would be copied from a bogus shadow address.
static void lookalike_parameter(void) {
    running = "the shader library scan";
    BYTE *scene = new_scene(VirtualAlloc(NULL, SCENE_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)), *library = scene + LIBRARY_OFFSET;
    FakeBuffer first = add_buffer(scene, 0x1000, 0x2000, 16, 0), second = add_buffer(scene, 0x800, 0x2100, 4096, 0);
    // A float in the middle of a buffer, in a class without the typed copy: only the shadow has to be a heap pointer.
    *(BYTE **)(library + 0x2200) = engine + PLAIN_PARAMETER_RVA;
    *(BYTE **)(library + 0x2200 + 0xc) = second.binding;
    *(BYTE **)(library + 0x2200 + 0x14) = second.shadow + 20;
    *(float *)first.shadow = 3.0f;
    *(float *)(second.shadow + 20) = 7.0f;
    BYTE *holder = calloc(1, 0x40), *device = calloc(1, 0x40);
    *(BYTE **)(holder + 0x1c) = device;
    *(BYTE **)(device + 0x28) = (BYTE *)1;
    *(uint32_t *)(device + 0x2c) = 16;
    *(BYTE **)(library + 0x3000) = engine + PLAIN_PARAMETER_RVA;
    *(BYTE **)(library + 0x3000 + 0xc) = holder;
    *(BYTE **)(library + 0x3000 + 0x14) = (BYTE *)5;
    check(prepare_contexts(), "the scan finds the library's parameters");
    check(contexts.record_count == 3 && contexts.buffer_count == 2, "three parameters in two buffers, the lookalike left out");
    BOOL shadows = TRUE;
    for (uint32_t b = 0; b < contexts.buffer_count; b++) shadows &= contexts.buffers[b].shadow == first.shadow || contexts.buffers[b].shadow == second.shadow;
    check(shadows, "every buffer's values are a real shadow");
    int a = library_buffer_index(*(BYTE **)(first.binding + 0x1c)), b = library_buffer_index(*(BYTE **)(second.binding + 0x1c));
    check(a >= 0 && b >= 0 && *(float *)(contexts.snapshot + contexts.buffers[a].data_offset) == 3.0f &&
              *(float *)(contexts.snapshot + contexts.buffers[b].data_offset + 20) == 7.0f,
          "the snapshot holds the shadows' values");
    uint32_t epoch = contexts.epoch;
    *(BYTE **)(library + 0x2200 + 0x14) = second.shadow + 24;
    check(prepare_contexts() && contexts.epoch == epoch, "the parameters are checked once a frame");
    ++*(uint32_t *)(engine_object + FRAME_COUNTER_OFFSET);
    check(prepare_contexts() && contexts.epoch == epoch + 1, "a parameter that moved is found once the frame counter has");
}

static BYTE borrows_flag;

static BYTE __attribute__((thiscall)) borrows(BYTE *object) {
    (void)object;
    return borrows_flag;
}

static BYTE __attribute__((thiscall)) answers_two(BYTE *object) {
    (void)object;
    return 2;
}

// As the pass execute calls it: eax the effect's vtable, ecx the effect.
static BYTE call_query_stub(void (*stub)(void), void **vtable, BYTE *object) {
    uint32_t result;
    __asm__ volatile("call *%3" : "=a"(result), "+c"(object) : "0"(vtable), "r"(stub) : "edx", "memory", "cc");
    return (BYTE)result;
}

static BYTE *fake_streams(uint32_t offset, BYTE *holder, BYTE *instances) {
    BYTE *streams = calloc(1, STREAMS_SIZE), *entries = calloc(1, STREAM_ENTRY_SIZE);
    *(BYTE **)entries = holder;
    *(BYTE **)streams = entries;
    *(uint32_t *)(streams + 0x4) = 1;
    *(BYTE **)(streams + 0x8) = instances;
    *(uint32_t *)(streams + 0xc) = offset;
    return streams;
}

static BYTE *fake_ring(uint32_t vtable_rva) {
    BYTE *ring = calloc(1, 0x10);
    *(BYTE **)ring = engine + vtable_rva;
    return ring;
}

static BYTE *fake_index_stream(uint32_t start) {
    BYTE *index_stream = calloc(1, INDEX_STREAM_SIZE);
    *(uint32_t *)(index_stream + 0x4) = start;
    return index_stream;
}

// An effect that borrows draws with another item's streams, which on a worker were the engine's shared rings (s2fix
// issue 12): the private item carries the source's streams instead, and the engine's query then says no on workers.
static void borrowed_streams(void) {
    running = "a worker's item whose effect borrows streams";
    static void *borrowing_vtable[0x78 / 4];
    borrowing_vtable[BORROW_STREAMS_SLOT / 4] = borrowing_vtable[BORROW_INDEX_SLOT / 4] = (void *)borrows;
    BYTE *effect = calloc(1, 0x60), *source = calloc(1, 0x40), *chunker = calloc(1, 0x18);
    BYTE *own_holder = fake_ring(GEOMETRY_RING_VTABLE_RVA), *their_holder = fake_ring(GEOMETRY_RING_VTABLE_RVA), *instances = fake_ring(INSTANCE_RING_VTABLE_RVA);
    BYTE *own_copy = calloc(1, 0x10), *their_copy = calloc(1, 0x10), *instances_copy = calloc(1, 0x10);
    BYTE *item = calloc(1, DRAW_ITEM_SIZE), *source_item = calloc(1, DRAW_ITEM_SIZE);
    *(void ***)effect = borrowing_vtable;
    *(BYTE **)(effect + BORROWED_STREAMS_SOURCE) = *(BYTE **)(effect + BORROWED_INDEX_SOURCE) = source;
    *(BYTE **)(source + SOURCE_ITEM) = source_item;
    *(BYTE **)chunker = engine + CHUNKER_VTABLE_RVA;
    *(BYTE **)(item + 0x8) = effect;
    *(BYTE **)(item + 0xc) = chunker;
    *(BYTE **)(item + 0x10) = fake_streams(1, own_holder, instances);
    *(BYTE **)(item + 0x14) = fake_index_stream(10);
    *(BYTE **)(source_item + 0x10) = fake_streams(2, their_holder, instances);
    *(BYTE **)(source_item + 0x14) = fake_index_stream(20);
    Worker *worker = calloc(1, sizeof *worker);
    worker->clones[0] = (Clone){.original = own_holder, .copy = own_copy};
    worker->clones[1] = (Clone){.original = their_holder, .copy = their_copy};
    worker->clones[2] = (Clone){.original = instances, .copy = instances_copy};
    worker->clone_count = 3;
    BYTE *group = item;
    Job job = {.object = (BYTE *)&group, .kind = JOB_BATCH};

    borrows_flag = 1;
    prepare_private_item(worker, &job);
    BYTE *streams = *(BYTE **)(worker->item + 0x10), *index_stream = *(BYTE **)(worker->item + 0x14);
    check(streams == worker->streams && *(uint32_t *)(streams + 0xc) == 2 && **(BYTE ***)streams == their_holder && *(BYTE **)(streams + 0x8) == instances_copy,
          "a borrowing item's private copy carries the source item's vertex streams: its vertices as they are, its instances in the worker's ring");
    check(index_stream == worker->index_stream && *(uint32_t *)(index_stream + 0x4) == 20, "and the source item's index stream");

    borrows_flag = 0;
    prepare_private_item(worker, &job);
    check(*(uint32_t *)(worker->streams + 0xc) == 1 && *(BYTE **)worker->stream_entries == own_copy && *(BYTE **)(worker->streams + 0x8) == instances_copy &&
              *(uint32_t *)(worker->index_stream + 0x4) == 10,
          "an item that doesn't borrow keeps its own streams, its rings the worker's");

    borrows_flag = 1;
    *(BYTE **)(source + SOURCE_ITEM) = NULL;
    prepare_private_item(worker, &job);
    check(*(uint32_t *)(worker->streams + 0xc) == 1 && *(uint32_t *)(worker->index_stream + 0x4) == 10, "a source with no draw item yet leaves its own, as the engine does");

    worker->thread_id = GetCurrentThreadId();
    workers[0] = worker;
    worker_count = 1;
    ranges_running = 1;
    check(!call_query_stub(overhaul_borrow_streams_stub, borrowing_vtable, effect) && !call_query_stub(overhaul_borrow_index_stub, borrowing_vtable, effect),
          "on a worker both borrow queries answer no");
    ranges_running = 0;
    check(call_query_stub(overhaul_borrow_streams_stub, borrowing_vtable, effect) && call_query_stub(overhaul_borrow_index_stub, borrowing_vtable, effect),
          "elsewhere they are the effect's own answer");
    borrowing_vtable[BORROW_INDEX_SLOT / 4] = (void *)answers_two;
    check(call_query_stub(overhaul_borrow_streams_stub, borrowing_vtable, effect) == 1 && call_query_stub(overhaul_borrow_index_stub, borrowing_vtable, effect) == 2,
          "each stub asks its own slot");
    worker_count = 0;
    workers[0] = NULL;
}

static int counted_resets;

static void __attribute__((thiscall)) counted_reset(BYTE *context) {
    (void)context;
    counted_resets++;
}

static DWORD WINAPI reset_on_thread(LPVOID context) {
    reset_buckets_hook(context);
    return 0;
}

// The record ahead is the drawing thread's: main, or the render thread while one draws.
static void record_ahead_thread(void) {
    running = "the record ahead's thread";
    static BYTE view, context;
    original_reset_buckets = counted_reset;
    test_main_thread = GetCurrentThreadId();
    ahead.view = &view;
    ahead.skip_reset = TRUE;
    reset_buckets_hook(&context);
    check(!counted_resets && !ahead.skip_reset, "with no render thread, main skips the first reset after a record ahead");
    DWORD id;
    HANDLE thread = CreateThread(NULL, 0, reset_on_thread, &context, CREATE_SUSPENDED, &id);
    test_render_thread = id;
    ahead.skip_reset = TRUE;
    reset_buckets_hook(&context);
    check(counted_resets == 1 && ahead.skip_reset, "while a render thread draws, main's reset runs and leaves the record ahead alone");
    ahead.skip_reset = TRUE;
    ResumeThread(thread);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    check(counted_resets == 1 && !ahead.skip_reset, "the render thread skips it");
    test_render_thread = 0;
    ahead.view = NULL;
}

static void __attribute__((thiscall)) view_updated(BYTE *battle_view, void *argument) {
    (void)battle_view, (void)argument;
}

// Getting ready for a frame's early prepares empties their list; a node of another class then has none.
static BOOL early_prepare_starts(void) {
    static BYTE other_node[8];
    early.count = 1;
    frame_nodes[0] = other_node, frame_node_count = 1;
    prepared_after = update_sequence;
    battle_view_update_hook(NULL, NULL);
    return !early.count;
}

static void early_prepare_and_overlap(void) {
    running = "the early prepare";
    original_battle_view_update = view_updated;
    test_main_thread = GetCurrentThreadId();
    overhaul_early_prepare = 1;
    enabled_frames = WARMUP_FRAMES;
    check(early_prepare_starts(), "the early prepare starts after the update while frames are drawn in turn");
    test_overlap = 1;
    check(!early_prepare_starts(), "while frames overlap it doesn't: its nodes are still being drawn");
    test_overlap = 0;
    check(early_prepare_starts(), "and starts again after");
    overhaul_early_prepare = 0;
}

int main(int argc, char **argv) {
    int only = argc > 1 ? atoi(argv[1]) : 0;
    AddVectoredExceptionHandler(1, fault);
    api = &test_api;
    test_api.drawing_slot = TlsAlloc();
    engine = VirtualAlloc(NULL, ENGINE_RVA + 4, MEM_RESERVE, PAGE_NOACCESS);
    VirtualAlloc(engine + ENGINE_RVA, 4, MEM_COMMIT, PAGE_READWRITE);
    *(BYTE **)(engine + ENGINE_RVA) = engine_object;
    WrappedClass *wrapped = wrapped_class(effect_vtable);
    wrapped->vtable = effect_vtable;
    wrapped->original[UNLOCKED_SLOT] = (void *)single_writer;
    wrapped->original[LOCKED_SLOT] = (void *)material_writer;
    wrapped->writes[LOCKED_SLOT] = 1;
    wrapped_class_count = 1;
    if (!only || only == 1) stale_learned();
    if (!only || only == 2) stale_reference();
    if (!only || only == 3) lookalike_parameter();
    if (!only || only == 4) borrowed_streams();
    if (!only || only == 5) record_ahead_thread();
    if (!only || only == 6) early_prepare_and_overlap();
    printf("test_overhaul: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
