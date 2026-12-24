#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ULONGLONG test_clock;
#define GetTickCount64() test_clock
#include "framering.h"

// The buffer's parts must never be handed out again before the GPU is done with them: checked on a device context whose
// events finish when the test says, then on a software device whose lists copy the parts out while threads fill others.
#define THREADS 7
#define KB 1024u
#define FRAME_MS 16
#define TAKES 40
#define CROSSINGS 10000

static int failures, log_lines;

#define CHECK(condition, ...) do { if (!(condition)) { if (failures++ < 12) { printf("FAILED: "); printf(__VA_ARGS__); printf("\n"); } } } while (0)

static void count_log(const char *format, ...) {
    (void)format;
    log_lines++;
}

static uint32_t next_random(uint32_t *state) {
    *state ^= *state << 13;
    *state ^= *state >> 17;
    return *state ^= *state << 5;
}

// Threads that run one job together with the caller.
static HANDLE go[THREADS], done[THREADS];
static void (*job)(int thread);

static DWORD WINAPI helper(void *argument) {
    int thread = (int)(intptr_t)argument;
    while (WaitForSingleObject(go[thread], INFINITE) == WAIT_OBJECT_0) {
        job(thread);
        SetEvent(done[thread]);
    }
    return 0;
}

static void start_helpers(void) {
    for (int i = 1; i < THREADS; i++) {
        go[i] = CreateEventW(NULL, FALSE, FALSE, NULL);
        done[i] = CreateEventW(NULL, FALSE, FALSE, NULL);
        CloseHandle(CreateThread(NULL, 0, helper, (void *)(intptr_t)i, 0, NULL));
    }
}

static void run_job(void (*work)(int thread)) {
    job = work;
    for (int i = 1; i < THREADS; i++) SetEvent(go[i]);
    work(0);
    WaitForMultipleObjects(THREADS - 1, done + 1, TRUE, INFINITE);
}

// The hand-driven device. Each executed list and ended event gets the next serial; the GPU has done those up to gpu_done.
typedef struct {
    void *vtable;
    LONG refs;
    int id;
    uint32_t size;
    BOOL mapped, ended;
    LONG64 serial;
} FakeObject;

static BYTE fake_memory[16];
static LONG64 issued, gpu_done;
static int live_objects, next_id, create_calls;
static uint32_t create_limit = UINT32_MAX, map_limit = UINT32_MAX;
static int queries_left = INT32_MAX;

static ULONG STDMETHODCALLTYPE fake_release(void *object) {
    FakeObject *fake = object;
    CHECK(!fake->mapped, "a mapped buffer was released");
    if (--fake->refs) return (ULONG)fake->refs;
    live_objects--;
    free(fake);
    return 0;
}

static ID3D11BufferVtbl buffer_vtable = {.Release = (void *)fake_release};
static ID3D11QueryVtbl query_vtable = {.Release = (void *)fake_release};

static FakeObject *fake_object(void *vtable) {
    FakeObject *fake = calloc(1, sizeof *fake);
    fake->vtable = vtable;
    fake->refs = 1;
    fake->id = ++next_id;
    live_objects++;
    return fake;
}

static HRESULT STDMETHODCALLTYPE fake_create_buffer(ID3D11Device *device, const D3D11_BUFFER_DESC *desc, const D3D11_SUBRESOURCE_DATA *data,
                                                    ID3D11Buffer **buffer) {
    (void)device, (void)data;
    create_calls++;
    if (desc->ByteWidth > create_limit) return E_OUTOFMEMORY;
    FakeObject *fake = fake_object(&buffer_vtable);
    fake->size = desc->ByteWidth;
    *buffer = (ID3D11Buffer *)fake;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE fake_create_query(ID3D11Device *device, const D3D11_QUERY_DESC *desc, ID3D11Query **query) {
    (void)device, (void)desc;
    if (!queries_left) return E_OUTOFMEMORY;
    queries_left--;
    *query = (ID3D11Query *)fake_object(&query_vtable);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE fake_device_release(ID3D11Device *device) {
    (void)device;
    return 1;
}

static ID3D11DeviceVtbl device_vtable = {.CreateBuffer = fake_create_buffer, .CreateQuery = fake_create_query, .Release = fake_device_release};
static ID3D11Device fake_device = {&device_vtable};

static void STDMETHODCALLTYPE fake_get_device(ID3D11DeviceContext *context, ID3D11Device **device) {
    (void)context;
    *device = &fake_device;
}

static HRESULT STDMETHODCALLTYPE fake_map(ID3D11DeviceContext *context, ID3D11Resource *resource, UINT part, D3D11_MAP type, UINT flags,
                                          D3D11_MAPPED_SUBRESOURCE *mapped) {
    (void)context, (void)part, (void)flags;
    FakeObject *fake = (FakeObject *)resource;
    if (fake->size > map_limit) return E_OUTOFMEMORY;
    CHECK(!fake->mapped && type == D3D11_MAP_WRITE_NO_OVERWRITE, "map: mapped already, or type %d", type);
    fake->mapped = TRUE;
    mapped->pData = fake_memory;
    return S_OK;
}

static void STDMETHODCALLTYPE fake_unmap(ID3D11DeviceContext *context, ID3D11Resource *resource, UINT part) {
    (void)context, (void)part;
    ((FakeObject *)resource)->mapped = FALSE;
}

static void STDMETHODCALLTYPE fake_end(ID3D11DeviceContext *context, ID3D11Asynchronous *query) {
    (void)context;
    FakeObject *fake = (FakeObject *)query;
    CHECK(!fake->ended, "an event was ended again before it was seen finished");
    fake->ended = TRUE;
    fake->serial = ++issued;
}

static HRESULT STDMETHODCALLTYPE fake_get_data(ID3D11DeviceContext *context, ID3D11Asynchronous *query, void *data, UINT size, UINT flags) {
    (void)context, (void)data, (void)size;
    FakeObject *fake = (FakeObject *)query;
    CHECK(fake->ended && flags == D3D11_ASYNC_GETDATA_DONOTFLUSH, "an event was polled that never ended, or with a flush");
    if (fake->serial > gpu_done) return S_FALSE;
    fake->ended = FALSE;
    return S_OK;
}

static ID3D11DeviceContextVtbl context_vtable = {
    .GetDevice = fake_get_device, .Map = fake_map, .Unmap = fake_unmap, .End = fake_end, .GetData = fake_get_data};
static ID3D11DeviceContext fake_context = {&context_vtable};

typedef struct {
    int buffer;
    uint32_t from, to;
    LONG64 serial;
} Part;

#define MAX_PARTS 40000
#define NOT_EXECUTED INT64_MAX
static Part parts[MAX_PARTS], taken[THREADS][256];
static int part_count, taken_count[THREADS];
static int parts_checked;
static FrameRing ring;
static uint32_t random_state = 12345;

static void new_ring(uint32_t min_size, uint32_t max_size) {
    frame_ring_release(&ring);
    CHECK(!live_objects, "%d objects left after a release", live_objects);
    ring = (FrameRing){.name = "test", .bind_flags = D3D11_BIND_VERTEX_BUFFER, .min_size = min_size, .max_size = max_size, .log_line = count_log};
    log_lines = create_calls = part_count = 0;
    issued = gpu_done = 0;
}

static BOOL take_part(uint32_t bytes, uint32_t alignment, Part *part) {
    uint32_t offset;
    BYTE *data = frame_ring_take(&ring, bytes, alignment, &offset);
    if (!data) return FALSE;
    CHECK(data == fake_memory + offset && !(offset % alignment) && offset + bytes <= ring.size, "a part at %u of %u bytes, aligned to %u, buffer %u",
          offset, bytes, alignment, ring.size);
    *part = (Part){((FakeObject *)ring.buffer)->id, offset, offset + bytes, NOT_EXECUTED};
    return TRUE;
}

static void add_part(Part part) {
    int kept = 0;
    for (int i = 0; i < part_count; i++) {
        if (parts[i].serial <= gpu_done) continue;
        CHECK(parts[i].buffer != part.buffer || parts[i].to <= part.from || part.to <= parts[i].from,
              "part %u..%u overlaps %u..%u, still in use (%lld, the GPU is at %lld)", part.from, part.to, parts[i].from, parts[i].to,
              (long long)parts[i].serial, (long long)gpu_done);
        parts[kept++] = parts[i];
    }
    parts[kept++] = part;
    part_count = kept;
    parts_checked++;
}

static void execute_view(void) {
    CHECK(!ring.buffer || !((FakeObject *)ring.buffer)->mapped, "the lists executed while the buffer was mapped");
    issued++;
    for (int i = 0; i < part_count; i++)
        if (parts[i].serial == NOT_EXECUTED) parts[i].serial = issued;
}

static void test_random_frames(void) {
    static const uint32_t alignments[] = {32, 64, 256, 28, 48};
    int stalled = 0, longest_stall = 0;
    new_ring(64 * KB, 1024 * KB);
    for (uint32_t frame = 1; frame <= 30000; frame++) {
        uint32_t views = next_random(&random_state) % 5, load = 1 + (frame / 1500) % 5 * 3;
        for (uint32_t view = 0; view < views; view++) {
            CHECK(frame_ring_open(&ring, &fake_context, frame), "open failed at frame %u", frame);
            for (uint32_t i = next_random(&random_state) % (4 * load); i; i--) {
                Part part;
                uint32_t bytes = 1 + next_random(&random_state) % (load * 2 * KB);
                if (take_part(bytes, alignments[next_random(&random_state) % 5], &part)) add_part(part);
            }
            frame_ring_close(&ring, &fake_context);
            execute_view();
        }
        if (!stalled && next_random(&random_state) % 60 == 0) stalled = 1 + (int)(next_random(&random_state) % 20), longest_stall = max(longest_stall, stalled);
        if (stalled) stalled--;
        else gpu_done += next_random(&random_state) % (uint32_t)(issued - gpu_done + 1);
        test_clock += FRAME_MS;
        if (frame % 7000 == 0) frame_ring_release(&ring);
    }
    CHECK(ring.grows > 5 && ring.shrinks > 5 && ring.missed_takes > 100, "too little was exercised");
    printf("frame ring, events by hand: %d parts, GPU up to %d frames late, %ld missed, %ld grows, %ld shrinks\n", parts_checked, longest_stall,
           ring.missed_takes, ring.grows, ring.shrinks);
}

static void draw_frame(uint32_t frame, uint32_t count, uint32_t bytes) {
    if (frame_ring_open(&ring, &fake_context, frame))
        for (uint32_t i = 0; i < count; i++) {
            Part part;
            if (take_part(bytes, 32, &part)) add_part(part);
        }
    frame_ring_close(&ring, &fake_context);
    execute_view();
    test_clock += FRAME_MS;
}

static void test_sizes(void) {
    uint32_t frame = 1;
    new_ring(64 * KB, 1024 * KB);
    // One frame's misses are enough to know the size, and a GPU two frames behind has its room too.
    for (; frame <= 2; frame++) draw_frame(frame, 100, 4 * KB);
    CHECK(ring.grows == 1 && ring.size == 512 * KB, "400 KB a frame: %ld grows, %u KB", ring.grows, ring.size / KB);
    LONG64 done_after[3] = {0};
    LONG missed = 0;
    for (; frame <= 200; frame++) {
        if (frame == 20) missed = ring.missed_takes;
        draw_frame(frame, 50, 4 * KB);
        gpu_done = done_after[frame % 3];
        done_after[frame % 3] = issued;
    }
    CHECK(ring.missed_takes == missed, "a steady load still misses: %ld", ring.missed_takes - missed);
    for (ULONGLONG end = test_clock + 60000; test_clock < end; frame++) {
        draw_frame(frame, 1, 4 * KB);
        gpu_done = issued;
    }
    CHECK(ring.size == 64 * KB, "after a quiet minute the buffer is %u KB", ring.size / KB);
    LONG shrinks = ring.shrinks;
    // A part over half the size can miss in an empty buffer.
    draw_frame(frame++, 1, 40 * KB);
    for (int i = 0; i < 2; i++) gpu_done = issued, draw_frame(frame++, 0, 0);
    for (int i = 0; i < 3; i++) draw_frame(frame++, 1, 60 * KB), gpu_done = issued;
    missed = ring.missed_takes;
    for (int i = 0; i < 100; i++) draw_frame(frame++, 1, 60 * KB), gpu_done = issued;
    CHECK(ring.missed_takes == missed && ring.shrinks == shrinks, "one large part a frame still misses");
}

static void test_counters(void) {
    new_ring(64 * KB, 64 * KB);
    // Two views of three 1000-byte parts, 24 bytes lost to the alignment before each but the first.
    draw_frame(1, 3, 1000), draw_frame(1, 3, 1000);
    draw_frame(2, 2, KB);
    CHECK(ring.frame_bytes == 6 * KB - 24 && ring.peak_bytes == 6 * KB - 24, "frame 1: %u bytes, peak %u", ring.frame_bytes, ring.peak_bytes);
    draw_frame(3, 0, 0);
    CHECK(ring.frame_bytes == 2 * KB + 24 && ring.peak_bytes == 6 * KB - 24, "frame 2: %u bytes, peak %u", ring.frame_bytes, ring.peak_bytes);
}

// More frames in flight than events: a frame without its own is free only when the next event finishes.
static void test_late_events(void) {
    for (int finished = 0; finished < 20; finished++) {
        LONG64 frame_done[20];
        new_ring(64 * KB, 64 * KB);
        for (uint32_t frame = 0; frame < 20; frame++) {
            draw_frame(frame + 1, 1, 2 * KB);
            frame_done[frame] = issued;
        }
        gpu_done = frame_done[finished];
        for (uint32_t frame = 21; frame < 24; frame++) draw_frame(frame, 64, KB);
        for (uint32_t frame = 24; frame < 27; frame++) gpu_done = issued, draw_frame(frame, 0, 0);
        int before = parts_checked;
        draw_frame(27, 64, KB);
        CHECK(parts_checked - before == 64, "with every event finished only %d of 64 KB are free", parts_checked - before);
    }
}

static uint32_t draw_seconds(uint32_t frame, int seconds, uint32_t count) {
    for (ULONGLONG end = test_clock + (ULONGLONG)seconds * 1000; test_clock < end; frame++) draw_frame(frame, count, 4 * KB), gpu_done = issued;
    return frame;
}

// 600 KB a frame asks for 1 MB, then 512 KB, and only 256 KB works.
static void test_settling(uint32_t *limit, const char *what) {
    new_ring(64 * KB, 1024 * KB);
    *limit = 256 * KB;
    uint32_t frame = draw_seconds(1, 25, 150);
    int tries = create_calls, before = parts_checked;
    draw_seconds(frame, 25, 150);
    CHECK(ring.size == 256 * KB && log_lines == 2 && create_calls == tries, "%s above 256 KB fails: %u KB, %d lines, %d late tries", what, ring.size / KB,
          log_lines, create_calls - tries);
    CHECK(parts_checked - before > 25 * 1000 / FRAME_MS * 30, "%s above 256 KB fails: only %d parts", what, parts_checked - before);
    *limit = UINT32_MAX;
}

static void test_failures(void) {
    uint32_t offset, frame = 1;
    new_ring(64 * KB, 1024 * KB);
    create_limit = 0;
    for (; frame <= 100; frame++) draw_frame(frame, 4, KB), draw_frame(frame, 4, KB);
    CHECK(!ring.buffer && !frame_ring_take(&ring, 32, 32, &offset) && create_calls == 1, "no buffer: %d tries", create_calls);
    frame = draw_seconds(frame, 25, 1);
    CHECK(create_calls == 3 && log_lines == 1, "no buffer for 25 s more: %d tries, %d lines", create_calls, log_lines);
    create_limit = UINT32_MAX;
    frame = draw_seconds(frame, 10, 1);
    CHECK(ring.buffer, "no buffer after the wait");

    // A growth that fails keeps the buffer it has.
    create_limit = create_calls = 0;
    int before = parts_checked;
    for (int i = 0; i < 50; i++) draw_frame(frame++, 40, 4 * KB), gpu_done = issued;
    CHECK(ring.size == 64 * KB && parts_checked - before >= 50 * 7 && !ring.grows && create_calls == 1, "failed growth: %u KB, %d parts, %d tries",
          ring.size / KB, parts_checked - before, create_calls);
    create_limit = UINT32_MAX;

    new_ring(64 * KB, 1024 * KB);
    draw_frame(1, 4, KB);
    map_limit = 0;
    for (frame = 2; frame <= 100; frame++) draw_frame(frame, 4, KB), draw_frame(frame, 4, KB);
    CHECK(!ring.buffer && log_lines == 1 && create_calls == 1, "map failing: %d lines, %d buffers", log_lines, create_calls);
    map_limit = UINT32_MAX;
    frame = draw_seconds(frame, 10, 1);
    before = parts_checked;
    for (int i = 0; i < 20; i++) draw_frame(frame++, 4, KB), gpu_done = issued;
    CHECK(parts_checked - before == 80, "%d of 80 parts after the map works again", parts_checked - before);

    test_settling(&create_limit, "creation");
    test_settling(&map_limit, "map");

    // Three events, then two more at the next try: those made are kept, the buffers are not.
    new_ring(64 * KB, 1024 * KB);
    queries_left = 3;
    frame = draw_seconds(1, 5, 1);
    CHECK(!ring.buffer && live_objects == 3, "no fourth event: %d objects", live_objects);
    queries_left = 2;
    frame = draw_seconds(frame, 10, 1);
    CHECK(!ring.buffer && live_objects == 5 && log_lines == 1, "no sixth event: %d objects, %d lines", live_objects, log_lines);
    queries_left = INT32_MAX;
    draw_seconds(frame, 10, 1);
    CHECK(ring.buffer && live_objects == 1 + FRAME_RING_FENCES, "events work again: %d objects", live_objects);
    printf("frame ring, failing creation, map and events: checked\n");
}

static void take_together(int thread) {
    uint32_t state = random_state + (uint32_t)thread * 7919;
    taken_count[thread] = 0;
    for (int i = 0; i < TAKES; i++)
        if (take_part(32 + next_random(&state) % 256, 32, &taken[thread][taken_count[thread]])) taken_count[thread]++;
}

static void test_threads(void) {
    new_ring(64 * KB, 64 * KB);
    parts_checked = 0;
    for (uint32_t frame = 1; frame <= 3000; frame++) {
        next_random(&random_state);
        frame_ring_open(&ring, &fake_context, frame);
        run_job(take_together);
        for (int t = 0; t < THREADS; t++)
            for (int i = 0; i < taken_count[t]; i++) add_part(taken[t][i]);
        frame_ring_close(&ring, &fake_context);
        execute_view();
        if (frame % 3 == 0) gpu_done = issued;
    }
    printf("frame ring, %d threads taking at once: %d parts, %ld missed\n", THREADS, parts_checked, ring.missed_takes);
}

// With room for all, no take may fail: positions pass a multiple of 4 GB while every thread reads them.
static void test_positions(void) {
    new_ring(256 * KB, 256 * KB);
    parts_checked = 0;
    for (uint32_t frame = 1; frame <= CROSSINGS; frame++) {
        next_random(&random_state);
        ring.head = ring.tail = ring.frame_start = ((LONG64)frame << 32) - 16 * KB;
        frame_ring_open(&ring, &fake_context, frame);
        run_job(take_together);
        for (int t = 0; t < THREADS; t++)
            for (int i = 0; i < taken_count[t]; i++) add_part(taken[t][i]);
        frame_ring_close(&ring, &fake_context);
        execute_view();
        gpu_done = issued;
    }
    CHECK(!ring.missed_takes && parts_checked == CROSSINGS * THREADS * TAKES, "with room for all, %ld missed and %d of %d taken", ring.missed_takes, parts_checked,
          CROSSINGS * THREADS * TAKES);
    printf("frame ring, past multiples of 4 GB: %d parts, %ld missed\n", parts_checked, ring.missed_takes);
}

// The software device.
#define SLOTS 5
#define MAX_COPIES 64
#define THREAD_BYTES (1024 * KB)
#define LARGEST_PART (16 * KB)

typedef struct {
    uint32_t at, bytes, seed;
} Copy;

static ID3D11Device *d3d;
static ID3D11DeviceContext *immediate, *deferred[THREADS];
static ID3D11CommandList *lists[THREADS];
static ID3D11Buffer *read_back[SLOTS], *fallback[THREADS], *slow[2];
static Copy copies[SLOTS][THREADS][MAX_COPIES];
static int copy_count[SLOTS][THREADS], slot;
static uint32_t thread_random[THREADS], view_parts, largest_part;
static volatile LONG next_seed, fallbacks;
static int copies_checked, copies_wrong;

static ID3D11Buffer *make_buffer(uint32_t bytes, D3D11_USAGE usage, UINT bind, UINT access) {
    D3D11_BUFFER_DESC desc = {bytes, usage, bind, access, 0, 0};
    ID3D11Buffer *buffer;
    if (FAILED(ID3D11Device_CreateBuffer(d3d, &desc, NULL, &buffer))) printf("no buffer\n"), exit(1);
    return buffer;
}

static uint32_t pattern(uint32_t seed, uint32_t i) {
    return (seed ^ i) * 0x9e3779b1u;
}

static void record_view(int thread) {
    ID3D11DeviceContext *context = deferred[thread];
    uint32_t *state = &thread_random[thread];
    int *count = &copy_count[slot][thread];
    for (uint32_t i = 0; i < view_parts && *count < MAX_COPIES; i++) {
        uint32_t offset = 0, bytes = 32 * (1 + next_random(state) % (largest_part / 32));
        ID3D11Buffer *source = ring.buffer;
        BYTE *data = frame_ring_take(&ring, bytes, 32, &offset);
        if (!data) {
            D3D11_MAPPED_SUBRESOURCE mapped;
            source = fallback[thread];
            if (FAILED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)source, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) printf("no fallback\n"), exit(1);
            data = mapped.pData;
            InterlockedIncrement(&fallbacks);
        }
        Copy *copy = &copies[slot][thread][(*count)++];
        *copy = (Copy){(uint32_t)thread * THREAD_BYTES + (uint32_t)(copy - copies[slot][thread]) * LARGEST_PART, bytes, (uint32_t)InterlockedIncrement(&next_seed)};
        for (uint32_t k = 0; k < bytes / 4; k++) ((uint32_t *)data)[k] = pattern(copy->seed, k);
        if (source == fallback[thread]) ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)source, 0);
        D3D11_BOX box = {offset, 0, 0, offset + bytes, 1, 1};
        ID3D11DeviceContext_CopySubresourceRegion(context, (ID3D11Resource *)read_back[slot], 0, copy->at, 0, 0, (ID3D11Resource *)source, 0, &box);
    }
    if (FAILED(ID3D11DeviceContext_FinishCommandList(context, FALSE, &lists[thread]))) printf("no list\n"), exit(1);
}

static void check_slot(void) {
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (FAILED(ID3D11DeviceContext_Map(immediate, (ID3D11Resource *)read_back[slot], 0, D3D11_MAP_READ, 0, &mapped))) printf("no read\n"), exit(1);
    for (int t = 0; t < THREADS; t++) {
        for (int i = 0; i < copy_count[slot][t]; i++) {
            const Copy *copy = &copies[slot][t][i];
            const uint32_t *got = (const uint32_t *)((BYTE *)mapped.pData + copy->at);
            uint32_t k = 0;
            while (k < copy->bytes / 4 && got[k] == pattern(copy->seed, k)) k++;
            copies_wrong += k < copy->bytes / 4;
            copies_checked++;
        }
        copy_count[slot][t] = 0;
    }
    ID3D11DeviceContext_Unmap(immediate, (ID3D11Resource *)read_back[slot], 0);
}

static void test_software_device(void) {
    HRESULT status = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, D3D11_CREATE_DEVICE_DEBUG, NULL, 0, D3D11_SDK_VERSION, &d3d, NULL, &immediate);
    BOOL debug = SUCCEEDED(status);
    if (!debug && FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &d3d, NULL, &immediate))) printf("no device\n"), exit(1);
    for (int i = 0; i < SLOTS; i++) read_back[i] = make_buffer(THREADS * THREAD_BYTES, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ);
    for (int i = 0; i < 2; i++) slow[i] = make_buffer(8 * 1024 * KB, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0);
    for (int i = 0; i < THREADS; i++) {
        if (FAILED(ID3D11Device_CreateDeferredContext(d3d, 0, &deferred[i]))) printf("no deferred context\n"), exit(1);
        fallback[i] = make_buffer(LARGEST_PART, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE);
        thread_random[i] = 1000 + (uint32_t)i;
    }
    new_ring(128 * KB, 2048 * KB);
    uint32_t largest_size = 0;
    for (uint32_t frame = 1; frame <= 3500; frame++) {
        // Light, more than the most it may hold, then light until it has shrunk back, then anything.
        uint32_t phase = frame <= 300 ? 0 : frame <= 700 ? 1 : frame <= 3000 ? 0 : 2;
        if (frame == 3000) CHECK(ring.size <= 256 * KB && ring.shrinks >= 3, "%u KB and %ld shrinks after the quiet part", ring.size / KB, ring.shrinks);
        slot = (int)(frame % SLOTS);
        check_slot();
        // Something slow first, so that the parts are still in use when the next frames begin.
        if (frame % 8 == 0) ID3D11DeviceContext_CopyResource(immediate, (ID3D11Resource *)slow[0], (ID3D11Resource *)slow[1]);
        for (uint32_t views = next_random(&random_state) % 4; views; views--) {
            view_parts = phase == 1 ? 8 + next_random(&random_state) % 12 : 1 + next_random(&random_state) % (phase ? 16 : 2);
            largest_part = phase ? LARGEST_PART : KB;
            CHECK(frame_ring_open(&ring, immediate, frame), "open failed at frame %u", frame);
            run_job(record_view);
            frame_ring_close(&ring, immediate);
            for (int t = 0; t < THREADS; t++) {
                ID3D11DeviceContext_ExecuteCommandList(immediate, lists[t], FALSE);
                ID3D11CommandList_Release(lists[t]);
            }
        }
        ID3D11DeviceContext_Flush(immediate);
        largest_size = max(largest_size, ring.size);
        test_clock += FRAME_MS;
        if (frame == 3250) frame_ring_release(&ring);
    }
    for (slot = 0; slot < SLOTS; slot++) check_slot();
    CHECK(!copies_wrong, "%d of %d parts read back wrong", copies_wrong, copies_checked);
    CHECK(largest_size == 2048 * KB && fallbacks, "the buffer never filled up: %u KB, %ld fallbacks", largest_size / KB, fallbacks);
    CHECK(!log_lines, "%d failures logged", log_lines);
    UINT64 messages = 0;
    ID3D11InfoQueue *queue;
    if (debug && SUCCEEDED(ID3D11Device_QueryInterface(d3d, &IID_ID3D11InfoQueue, (void **)&queue))) {
        messages = ID3D11InfoQueue_GetNumStoredMessages(queue);
        for (UINT64 i = 0; i < messages && i < 5; i++) {
            SIZE_T size = 0;
            ID3D11InfoQueue_GetMessage(queue, i, NULL, &size);
            D3D11_MESSAGE *message = malloc(size);
            if (SUCCEEDED(ID3D11InfoQueue_GetMessage(queue, i, message, &size))) printf("D3D11: %s\n", message->pDescription);
            free(message);
        }
    }
    CHECK(!messages, "%llu D3D11 messages", (unsigned long long)messages);
    printf("frame ring, software device: %d parts read back, %d wrong, %ld through the fallback; %ld grows, %ld shrinks; %llu D3D11 messages%s\n", copies_checked,
           copies_wrong, fallbacks, ring.grows, ring.shrinks, (unsigned long long)messages, debug ? "" : " (no debug layer)");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    start_helpers();
    test_random_frames();
    test_sizes();
    test_counters();
    test_late_events();
    test_failures();
    test_threads();
    test_positions();
    test_software_device();
    if (failures) printf("frame ring: %d checks FAILED\n", failures);
    return failures != 0;
}
