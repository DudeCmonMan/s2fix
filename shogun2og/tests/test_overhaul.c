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

typedef struct {
    const ID3D11BufferVtbl *lpVtbl;
    D3D11_BUFFER_DESC desc;
    int references, list;
    uint32_t end;
} TestBuffer;

static TestBuffer test_buffers[64];
static int test_buffer_count, test_list, maps_without_discard, copies;
static uint64_t copied_bytes;
static uint32_t mapped_size, mapped_offset;
static BOOL mapped_discard;
static BYTE *mapped_data;
static int unbalanced;
static uint32_t largest_map;

static ULONG STDMETHODCALLTYPE release_test_buffer(ID3D11Buffer *buffer) {
    return --((TestBuffer *)buffer)->references;
}

static void STDMETHODCALLTYPE describe_test_buffer(ID3D11Buffer *buffer, D3D11_BUFFER_DESC *desc) {
    *desc = ((TestBuffer *)buffer)->desc;
}

static const ID3D11BufferVtbl test_buffer_vtable = {.Release = release_test_buffer, .GetDesc = describe_test_buffer};

static HRESULT STDMETHODCALLTYPE create_test_buffer(ID3D11Device *self, const D3D11_BUFFER_DESC *desc, const D3D11_SUBRESOURCE_DATA *data,
                                                    ID3D11Buffer **buffer) {
    (void)self, (void)data;
    TestBuffer *made = &test_buffers[test_buffer_count++];
    *made = (TestBuffer){.lpVtbl = &test_buffer_vtable, .desc = *desc, .references = 1};
    *buffer = (ID3D11Buffer *)made;
    return S_OK;
}

typedef BYTE(__attribute__((thiscall)) *UnmapFn)(BYTE *buffer, BYTE *renderer);
typedef BYTE(__attribute__((thiscall)) *MapFn)(BYTE *buffer, BYTE *renderer, uint32_t offset, uint32_t bytes, uint32_t type, BYTE **mapped, uint32_t flags);

// The engine's ring allocator (0x113fcdc0): NO_OVERWRITE while the map fits before the end in the same frame, else a DISCARD.
static BYTE *__attribute__((thiscall)) test_ring_allocate(BYTE *holder, BYTE *span, BYTE *renderer, uint32_t bytes, uint32_t unused, uint32_t *offset,
                                                          uint32_t stride) {
    (void)renderer, (void)unused, (void)stride;
    TestBuffer *buffer = *(TestBuffer **)(*(BYTE **)(holder + 0x10) + 0x18);
    uint32_t *position = (uint32_t *)(holder + 0x1c), capacity = *(uint32_t *)(holder + 0x14);
    mapped_discard = *position + bytes >= capacity || frame_counter() != *(uint32_t *)(holder + 0x5c);
    *(uint32_t *)(holder + 0x5c) = frame_counter();
    if (mapped_discard) {
        *position = 0;
        buffer->list = test_list;
        copies++;
        copied_bytes += buffer->desc.ByteWidth;
    } else if (buffer->list != test_list || *position < buffer->end) maps_without_discard++;
    mapped_size = bytes <= capacity ? buffer->desc.ByteWidth : 0;
    BYTE *buffer_copy = *(BYTE **)(holder + 0x10);
    void **buffer_vtable = *(void ***)buffer_copy;
    mapped_data = NULL;
    if (buffer_vtable == ring_buffer_vtable) {
        ((MapFn)buffer_vtable[MAP_SLOT])(buffer_copy, renderer, *position, bytes, mapped_discard ? 4 : 5, &mapped_data, 0);
        BYTE *stack_before, *stack_after;
        __asm__ volatile("mov %%esp, %0" : "=m"(stack_before));
        ((UnmapFn)buffer_vtable[UNMAP_SLOT])(buffer_copy, renderer);
        __asm__ volatile("mov %%esp, %0" : "=m"(stack_after));
        unbalanced += stack_before != stack_after;
    }
    *offset = mapped_offset = *position;
    buffer->end = *position + bytes;
    *position = (buffer->end + 31) & ~31u;
    return span;
}

static void map_ring(BYTE *holder, uint32_t bytes) {
    BYTE span[12];
    uint32_t offset;
    ring_allocate_hook(holder, span, NULL, bytes, 0, &offset, 64);
}

static void STDMETHODCALLTYPE set_targets(ID3D11DeviceContext *self, UINT count, ID3D11RenderTargetView *const *targets, ID3D11DepthStencilView *depth) {
    (void)self, (void)count, (void)targets, (void)depth;
}

static void STDMETHODCALLTYPE set_viewports(ID3D11DeviceContext *self, UINT count, const D3D11_VIEWPORT *viewports) {
    (void)self, (void)count, (void)viewports;
}

static void STDMETHODCALLTYPE set_scissors(ID3D11DeviceContext *self, UINT count, const D3D11_RECT *scissors) {
    (void)self, (void)count, (void)scissors;
}

static ULONG STDMETHODCALLTYPE release_list_context(ID3D11DeviceContext *self) {
    (void)self;
    return 0;
}

static ID3D11DeviceContextVtbl list_vtable = {.Release = release_list_context,
                                              .OMSetRenderTargets = set_targets,
                                              .RSSetViewports = set_viewports,
                                              .RSSetScissorRects = set_scissors};
static ID3D11DeviceContext list_context = {&list_vtable};

static void next_list(Worker *worker) {
    static ViewSlot slot;
    test_list++;
    worker->context = &list_context;
    begin_command_list(worker, &slot);
}

static BYTE *test_ring(uint32_t vtable_rva, uint32_t bytes) {
    BYTE *ring = calloc(1, RING_HOLDER_SIZE), *buffer = calloc(1, VERTEX_BUFFER_SIZE);
    D3D11_BUFFER_DESC desc = {.ByteWidth = bytes, .Usage = D3D11_USAGE_DYNAMIC};
    create_test_buffer(NULL, &desc, NULL, (ID3D11Buffer **)(buffer + 0x18));
    *(BYTE **)ring = engine + vtable_rva;
    *(BYTE **)(ring + 0x10) = buffer;
    *(uint32_t *)(ring + 0x14) = bytes;
    return ring;
}

// The same maps for either switch: many small, a few large, over many lists.
static uint64_t random_lists(Worker *worker, BYTE *copy) {
    copied_bytes = 0;
    uint32_t random = 1;
    for (int list = 0; list < 2000; list++) {
        next_list(worker);
        if (list % 12 == 0) ++*(uint32_t *)(engine_object + FRAME_COUNTER_OFFSET), next_list(worker);
        for (int map = 0; map < 40; map++) {
            random = random * 1664525 + 1013904223;
            BOOL large = random >> 24 < 2;
            random = random * 1664525 + 1013904223;
            uint32_t bytes = 1 + (random >> 8) % (large ? 3 << 20 : 32 << 10);
            largest_map = max(largest_map, bytes);
            map_ring(copy, bytes);
            if (mapped_size < mapped_offset + bytes) maps_without_discard++;
        }
    }
    return copied_bytes;
}

// The driver keeps whole copies of a mapped buffer, so a ring clone must be large only for the maps that need it.
static void fitted_clones(void) {
    running = "ring clones that fit their maps";
    static ID3D11DeviceVtbl device_vtable = {.CreateBuffer = create_test_buffer};
    static ID3D11Device test_device = {&device_vtable};
    device = &test_device;
    original_ring_allocate = test_ring_allocate;
    Worker *worker = calloc(1, sizeof *worker);
    worker->thread_id = GetCurrentThreadId();
    workers[0] = worker;
    worker_count = 1;
    ranges_running = 1;
    const uint32_t kb = 1024;
    BYTE *geometry = test_ring(GEOMETRY_RING_VTABLE_RVA, 5760 * kb), *tiny = test_ring(GEOMETRY_RING_VTABLE_RVA, 40 * kb);
    BYTE *copy = clone_holder(worker, geometry), *tiny_copy = clone_holder(worker, tiny);
    check(worker->clone_count == 2 && clone_holder(worker, geometry) == copy, "a ring has one clone");

    next_list(worker);
    map_ring(copy, 10 * kb);
    check(mapped_discard && mapped_size == 256 * kb, "a list's first map discards a small buffer");
    map_ring(copy, 392 * kb);
    check(mapped_discard && mapped_size == 512 * kb && !mapped_offset, "a map that doesn't fit takes the next size that does");
    map_ring(copy, 100 * kb);
    check(!mapped_discard && mapped_size == 512 * kb && mapped_offset == 392 * kb, "a small map after it uses the rest of that buffer");
    map_ring(copy, 100 * kb);
    check(mapped_discard && mapped_size == 256 * kb, "and the next that must discard takes a small one again");
    map_ring(copy, 1500 * kb);
    check(mapped_discard && mapped_size == 2048 * kb, "sizes in between are skipped");
    next_list(worker);
    map_ring(copy, 256 * kb);
    check(mapped_discard && mapped_size == 256 * kb && !mapped_offset, "the next list starts small, and a map may fill the whole buffer");
    int made = test_buffer_count;
    map_ring(copy, 1500 * kb);
    check(mapped_size == 2048 * kb && test_buffer_count == made, "each size is made once");
    map_ring(tiny_copy, 10 * kb);
    check(mapped_discard && mapped_size == 40 * kb, "a clone is never larger than its ring needs");

    map_ring(geometry, 10 * kb);
    check(mapped_size == 5760 * kb && *(uint32_t *)(geometry + 0x14) == 5760 * kb, "a ring that isn't a clone keeps its buffer");

    maps_without_discard = 0;
    uint64_t fitted = random_lists(worker, copy);
    check(largest_map > 2048 * kb && !maps_without_discard, "every map fits, and none reuses a buffer its list hasn't discarded");
    WorkCounts *counts = &worker->work[ab_mode()];
    copies = 0, copied_bytes = 0, counts->clone_copies = counts->clone_copy_bytes = 0;
    next_list(worker);
    for (int i = 0; i < 100; i++) map_ring(copy, 20 * kb + i * 7 * kb);
    check(counts->clone_copies == (uint64_t)copies && counts->clone_copy_bytes == copied_bytes, "the report's copies are the allocator's discards");

    overhaul_fit_clones = 0;
    next_list(worker);
    map_ring(copy, 1500 * kb);
    next_list(worker);
    map_ring(copy, 10 * kb);
    check(mapped_discard && mapped_size == 2048 * kb, "switched off, a clone stays as large as its largest map");
    maps_without_discard = 0;
    uint64_t grown = random_lists(worker, copy);
    check(!maps_without_discard && fitted < grown, "and the same maps then copy more memory");
    printf("  the same maps: %.1f MB of copies fitted, %.1f MB grown\n", fitted / 1048576.0, grown / 1048576.0);
    overhaul_fit_clones = 1;

    release_worker_objects();
    int held = 0;
    for (int i = 0; i < test_buffer_count; i++) held += test_buffers[i].references;
    check(held == 2 && !worker->clone_count, "releasing the clones releases every size once, and not the engine's buffers");
    ranges_running = 0;
    worker_count = 0;
    workers[0] = NULL;
    device = NULL;
}

static ID3D11DeviceVtbl ring_device_vtable;
static ID3D11Device ring_device = {&ring_device_vtable};
static BYTE *ring_memory;
static BOOL ring_mapped, gpu_done;
static int bad_maps;

static ULONG STDMETHODCALLTYPE release_device(ID3D11Device *self) {
    (void)self;
    return 1;
}

static ULONG STDMETHODCALLTYPE release_query(ID3D11Query *self) {
    (void)self;
    return 0;
}

static HRESULT STDMETHODCALLTYPE create_query(ID3D11Device *self, const D3D11_QUERY_DESC *desc, ID3D11Query **query) {
    static ID3D11QueryVtbl query_vtable = {.Release = release_query};
    static ID3D11Query event = {&query_vtable};
    (void)self, (void)desc;
    *query = &event;
    return S_OK;
}

static void STDMETHODCALLTYPE get_device(ID3D11DeviceContext *self, ID3D11Device **out) {
    (void)self;
    *out = &ring_device;
}

static HRESULT STDMETHODCALLTYPE map_test_ring(ID3D11DeviceContext *self, ID3D11Resource *resource, UINT subresource, D3D11_MAP type, UINT flags,
                                               D3D11_MAPPED_SUBRESOURCE *mapped) {
    (void)self, (void)subresource, (void)flags;
    bad_maps += type != D3D11_MAP_WRITE_NO_OVERWRITE || ring_mapped || (ID3D11Buffer *)resource != helper_ring.buffer;
    ring_mapped = TRUE;
    mapped->pData = ring_memory;
    return S_OK;
}

static void STDMETHODCALLTYPE unmap_test_ring(ID3D11DeviceContext *self, ID3D11Resource *resource, UINT subresource) {
    (void)self, (void)resource, (void)subresource;
    ring_mapped = FALSE;
}

static HRESULT STDMETHODCALLTYPE query_done(ID3D11DeviceContext *self, ID3D11Asynchronous *query, void *data, UINT size, UINT flags) {
    (void)self, (void)query, (void)data, (void)size, (void)flags;
    return gpu_done ? S_OK : S_FALSE;
}

static void STDMETHODCALLTYPE end_query(ID3D11DeviceContext *self, ID3D11Asynchronous *query) {
    (void)self, (void)query;
}

static int lists_run, run_while_mapped;

static void STDMETHODCALLTYPE execute_list(ID3D11DeviceContext *self, ID3D11CommandList *list, BOOL restore) {
    (void)self, (void)list, (void)restore;
    lists_run++;
    run_while_mapped += ring_mapped;
}

static ULONG STDMETHODCALLTYPE release_list(ID3D11CommandList *self) {
    (void)self;
    return 0;
}

typedef struct {
    uint32_t offset, bytes;
} RingPart;

// Lists of several workers share the ring: each map has its own part until the lists run, and without room it goes to
// the worker's own buffers, discarded first.
static void shared_ring(void) {
    running = "the helpers' ring";
    enum { WORKERS = 3, MAPS = 60 };
    static ID3D11DeviceContextVtbl immediate_vtable = {
        .GetDevice = get_device, .Map = map_test_ring, .Unmap = unmap_test_ring, .GetData = query_done, .End = end_query, .ExecuteCommandList = execute_list};
    static ID3D11CommandListVtbl command_list_vtable = {.Release = release_list};
    static ID3D11CommandList command_list = {&command_list_vtable};
    static ViewSlot finished;
    static ID3D11DeviceContext immediate = {&immediate_vtable};
    ring_device_vtable = (ID3D11DeviceVtbl){.CreateBuffer = create_test_buffer, .CreateQuery = create_query, .Release = release_device};
    test_buffer_count = 0;
    device = &ring_device;
    original_ring_allocate = test_ring_allocate;
    VirtualAlloc(engine + VERTEX_BUFFER_VTABLE_RVA, sizeof ring_buffer_vtable, MEM_COMMIT, PAGE_READWRITE);
    init_helper_ring();
    ring_memory = VirtualAlloc(NULL, helper_ring.max_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    BYTE *ring = test_ring(INSTANCE_RING_VTABLE_RVA, 5 << 20), *holders[WORKERS];
    Worker *own[WORKERS];
    ranges_running = 1;
    worker_count = 1;
    for (int w = 0; w < WORKERS; w++) {
        own[w] = calloc(1, sizeof **own);
        own[w]->thread_id = GetCurrentThreadId();
        holders[w] = clone_holder(own[w], ring);
    }
    uint32_t random = 7, in_ring = 0, in_clones = 0, wrong = 0, outside = 0;
    maps_without_discard = 0;
    for (int view = 0; view < 2000; view++) {
        if (view % 5 == 0) ++*(uint32_t *)(engine_object + FRAME_COUNTER_OFFSET);
        gpu_done = view % 700 < 500;
        frame_ring_open(&helper_ring, &immediate, frame_counter());
        for (int w = 0; w < WORKERS; w++) {
            workers[0] = own[w];
            next_list(own[w]);
        }
        RingPart parts[MAPS];
        int count = 0;
        for (int map = 0; map < MAPS; map++) {
            random = random * 1664525 + 1013904223;
            int w = (random >> 16) % WORKERS;
            random = random * 1664525 + 1013904223;
            uint32_t bytes = 1 + (random >> 8) % (map % 20 ? 24 << 10 : 200 << 10);
            // A chunk's exact size, which the allocator's strict test must still accept.
            if (map % 13 == 0) bytes = RING_CHUNK_BYTES;
            workers[0] = own[w];
            int undiscarded = maps_without_discard;
            map_ring(holders[w], bytes);
            if (!mapped_data) {
                in_clones++;
                continue;
            }
            maps_without_discard = undiscarded;
            in_ring++;
            BYTE *buffer_copy = *(BYTE **)(holders[w] + 0x10);
            outside += *(ID3D11Buffer **)(buffer_copy + 0x18) != helper_ring.buffer || mapped_data != ring_memory + mapped_offset || mapped_discard ||
                       mapped_offset + bytes > helper_ring.size;
            memset(mapped_data, count, bytes);
            parts[count++] = (RingPart){mapped_offset, bytes};
        }
        for (int i = 0; i < count; i++)
            for (uint32_t at = 0; at < parts[i].bytes; at++) wrong += ring_memory[parts[i].offset + at] != i;
        finished.range_count = 2;
        finished.ranges[1] = (Range){.list = &command_list};
        execute_lists(&finished, &immediate);
    }
    check(in_ring > 10000 && !wrong && !outside, "each map in the ring keeps its own part until the lists run");
    check(!bad_maps && lists_run == 2000 && !run_while_mapped, "the ring is mapped NO_OVERWRITE only, and not while the lists run");
    check(!unbalanced, "its unmap keeps the stack as the engine's does");
    check(in_clones > 1000 && !maps_without_discard, "without room, a list discards its worker's own buffer first");
    printf("  %u maps in the ring, %u in the workers' own buffers; grown %ld times\n", in_ring, in_clones, helper_ring.grows);

    int undiscarded = maps_without_discard;
    workers[0] = own[0];
    gpu_done = TRUE;
    ++*(uint32_t *)(engine_object + FRAME_COUNTER_OFFSET);
    frame_ring_open(&helper_ring, &immediate, frame_counter());
    next_list(own[0]);
    map_ring(holders[0], 1000);
    BOOL shared = mapped_data != NULL;
    frame_ring_close(&helper_ring, &immediate);
    maps_without_discard = undiscarded;
    next_list(own[0]);
    map_ring(holders[0], 1000);
    check(shared && !mapped_data && mapped_discard && !mapped_offset && mapped_size == RING_CLONE_BYTES && !maps_without_discard,
          "with the ring closed, the next list uses its worker's own buffer from the start");

    release_device_objects();
    check(!helper_ring.buffer && !helper_ring.size, "a rebuild releases the ring");
    workers[0] = NULL;
    worker_count = 0;
    ranges_running = 0;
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
    if (!only || only == 7) fitted_clones();
    if (!only || only == 8) shared_ring();
    printf("test_overhaul: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
