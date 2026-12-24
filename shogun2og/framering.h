#pragma once
#include <windows.h>
#include <d3d11.h>
#include <stdint.h>

// One dynamic buffer the drawing thread keeps mapped while other threads fill parts of it, never discarded: a driver
// keeps only so much memory for discarded copies. Nothing here waits for the GPU or for another thread.
#define FRAME_RING_FENCES 8
#define FRAME_RING_QUIET_MS 10000

typedef struct {
    ID3D11Query *query;
    LONG64 end;
} FrameRingFence;

typedef struct {
    const char *name;
    UINT bind_flags;
    uint32_t min_size, max_size; // powers of two
    void (*log_line)(const char *format, ...);

    // Any open can replace or drop it.
    ID3D11Buffer *buffer;
    uint32_t size, frame_bytes, peak_bytes;
    LONG missed_takes, grows, shrinks;

    // Positions only grow, across buffers too; a position's offset is its remainder by the size.
    volatile LONG64 head;
    LONG64 tail, frame_start;
    BYTE *mapped;
    volatile LONG missed_bytes;
    uint32_t frame;
    FrameRingFence fences[FRAME_RING_FENCES];
    int first_fence, fence_count;
    ULONGLONG busy_tick, retry_tick;
    uint32_t failed_size;
} FrameRing;

// Address space can run out: the next try waits, for a smaller buffer, and the owner's own path serves until then.
static inline void frame_ring_failed(FrameRing *ring, const char *what, uint32_t size, HRESULT status) {
    ring->retry_tick = GetTickCount64() + FRAME_RING_QUIET_MS;
    if (size >= ring->size && size > ring->min_size) ring->max_size = size / 2;
    if (size != ring->failed_size) ring->log_line("%s: %s of %u KB failed (0x%08lx)", ring->name, what, size / 1024, (unsigned long)status);
    ring->failed_size = size;
}

static inline void frame_ring_drop_buffer(FrameRing *ring) {
    if (ring->buffer) ring->buffer->lpVtbl->Release(ring->buffer);
    ring->buffer = NULL;
    ring->size = 0;
}

static inline BOOL frame_ring_replace(FrameRing *ring, ID3D11DeviceContext *immediate, uint32_t size) {
    if (GetTickCount64() < ring->retry_tick) return FALSE;
    ID3D11Device *device;
    ID3D11Buffer *buffer = NULL;
    D3D11_BUFFER_DESC desc = {size, D3D11_USAGE_DYNAMIC, ring->bind_flags, D3D11_CPU_ACCESS_WRITE, 0, 0};
    D3D11_QUERY_DESC event = {D3D11_QUERY_EVENT, 0};
    immediate->lpVtbl->GetDevice(immediate, &device);
    HRESULT status = device->lpVtbl->CreateBuffer(device, &desc, NULL, &buffer);
    for (int i = 0; i < FRAME_RING_FENCES && SUCCEEDED(status); i++)
        if (!ring->fences[i].query) status = device->lpVtbl->CreateQuery(device, &event, &ring->fences[i].query);
    device->lpVtbl->Release(device);
    if (FAILED(status)) {
        if (buffer) buffer->lpVtbl->Release(buffer);
        frame_ring_failed(ring, "creation", size, status);
        return FALSE;
    }
    // D3D keeps the old buffer alive for the draws that still read it.
    frame_ring_drop_buffer(ring);
    ring->buffer = buffer;
    ring->size = size;
    ring->tail = ring->head;
    ring->busy_tick = GetTickCount64();
    return TRUE;
}

static inline void frame_ring_start_frame(FrameRing *ring, ID3D11DeviceContext *immediate, uint32_t frame) {
    // What the last frame would have needed: its own parts, the missed ones and those of the frames still in flight.
    LONG64 needed = ring->head - ring->tail + ring->missed_bytes;
    BOOL missed = ring->missed_bytes != 0;
    ring->missed_bytes = 0;
    ring->frame_bytes = (uint32_t)(ring->head - ring->frame_start);
    ring->peak_bytes = max(ring->peak_bytes, ring->frame_bytes);
    ring->frame_start = ring->head;
    ring->frame = frame;
    if (!ring->buffer) {
        frame_ring_replace(ring, immediate, ring->min_size);
        return;
    }
    while (ring->fence_count) {
        FrameRingFence *oldest = &ring->fences[ring->first_fence];
        if (immediate->lpVtbl->GetData(immediate, (ID3D11Asynchronous *)oldest->query, NULL, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) break;
        // An end from before a replacement lies behind the new buffer's tail.
        ring->tail = max(ring->tail, oldest->end);
        ring->first_fence = (ring->first_fence + 1) % FRAME_RING_FENCES;
        ring->fence_count--;
    }
    // Only here have all the last frame's draws been issued. With every event in use, the next one covers this frame too.
    if (ring->fence_count < FRAME_RING_FENCES) {
        FrameRingFence *fence = &ring->fences[(ring->first_fence + ring->fence_count++) % FRAME_RING_FENCES];
        immediate->lpVtbl->End(immediate, (ID3D11Asynchronous *)fence->query);
        fence->end = ring->head;
    }
    ULONGLONG now = GetTickCount64();
    if (missed || needed >= ring->size / 4) ring->busy_tick = now;
    if (missed && ring->size < ring->max_size) {
        // At least double: a part can miss for the room lost at the buffer's end alone.
        uint32_t size = ring->size * 2;
        while (size < needed && size < ring->max_size) size *= 2;
        ring->grows += frame_ring_replace(ring, immediate, size);
    } else if (now - ring->busy_tick >= FRAME_RING_QUIET_MS && ring->size > ring->min_size) {
        ring->shrinks += frame_ring_replace(ring, immediate, ring->size / 2);
    }
}

// The drawing thread, any number of times a frame. FALSE: there is no buffer now, and every take answers NULL.
static inline BOOL frame_ring_open(FrameRing *ring, ID3D11DeviceContext *immediate, uint32_t frame) {
    if (frame != ring->frame || !ring->buffer) frame_ring_start_frame(ring, immediate, frame);
    if (!ring->buffer) return FALSE;
    D3D11_MAPPED_SUBRESOURCE mapped;
    HRESULT status = immediate->lpVtbl->Map(immediate, (ID3D11Resource *)ring->buffer, 0, D3D11_MAP_WRITE_NO_OVERWRITE, 0, &mapped);
    if (FAILED(status)) {
        frame_ring_failed(ring, "map", ring->size, status);
        frame_ring_drop_buffer(ring);
        return FALSE;
    }
    ring->mapped = mapped.pData;
    return TRUE;
}

// Any thread, between open and close. The offset is a multiple of alignment, which can be any number, as a vertex's
// size. NULL: no room this time.
static inline BYTE *frame_ring_take(FrameRing *ring, uint32_t bytes, uint32_t alignment, uint32_t *offset) {
    if (!ring->mapped) return NULL;
    // A plain 64-bit read is two reads in a 32-bit process.
    LONG64 head = InterlockedCompareExchange64(&ring->head, 0, 0);
    for (;;) {
        uint32_t at = (uint32_t)head & (ring->size - 1);
        LONG64 lap = head - at, start = lap + (at + alignment - 1) / alignment * alignment;
        if (start + bytes > lap + ring->size) start = lap + ring->size;
        if (start + bytes - ring->tail > ring->size) {
            InterlockedExchangeAdd(&ring->missed_bytes, (LONG)bytes);
            InterlockedIncrement(&ring->missed_takes);
            return NULL;
        }
        LONG64 seen = InterlockedCompareExchange64(&ring->head, start + bytes, head);
        if (seen == head) {
            *offset = (uint32_t)start & (ring->size - 1);
            return ring->mapped + *offset;
        }
        head = seen;
    }
}

// The drawing thread, once the takers are done and before the lists that read their parts execute.
static inline void frame_ring_close(FrameRing *ring, ID3D11DeviceContext *immediate) {
    if (!ring->mapped) return;
    immediate->lpVtbl->Unmap(immediate, (ID3D11Resource *)ring->buffer, 0);
    ring->mapped = NULL;
}

// Before the device goes; the next open starts anew.
static inline void frame_ring_release(FrameRing *ring) {
    frame_ring_drop_buffer(ring);
    for (int i = 0; i < FRAME_RING_FENCES; i++) {
        if (ring->fences[i].query) ring->fences[i].query->lpVtbl->Release(ring->fences[i].query);
        ring->fences[i].query = NULL;
    }
    ring->fence_count = 0;
    ring->retry_tick = ring->failed_size = 0;
}
