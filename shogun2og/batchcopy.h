#pragma once
#include <windows.h>
#include <emmintrin.h>
#include <stdlib.h>
#include <string.h>

// A split job's appends, ending as the serial loop's. No worker waits for another, which may be waiting for a CPU.
#define RENDER_ITEM_SIZE 0x138
#define HELPERS 6
#define CHUNKS_PER_WORKER 4
#define MAX_CHUNKS ((HELPERS + 1) * CHUNKS_PER_WORKER)
#define MAX_LISTS 4

typedef DWORD(__attribute__((thiscall)) *AppendFn)(BYTE *list, const BYTE *item, DWORD parallel);

typedef struct {
    BYTE *list;
    DWORD count, capacity;
    BYTE *items;
} CapturedList;

typedef struct {
    CapturedList lists[MAX_LISTS];
    int list_count;
    // Free when neither is set: the chunk whose place isn't known yet, and items left for the splitting thread.
    LONG waiting_chunk;
    BOOL held, overflowed;
} __attribute__((aligned(64))) Capture;

typedef struct {
    Capture *capture;
    int list_count;
    BYTE *lists[MAX_LISTS];
    DWORD counts[MAX_LISTS];
    BOOL copied[MAX_LISTS];
    volatile LONG64 claimed, placed;
} __attribute__((aligned(64))) ChunkAppends;

typedef struct {
    Capture captures[MAX_CHUNKS];
    int waiting;
    LONG64 generation;
} __attribute__((aligned(64))) WorkerCaptures;

static WorkerCaptures worker_captures[HELPERS + 1];
static ChunkAppends chunk_appends[MAX_CHUNKS];

static void capture_item(Capture *capture, BYTE *list, const BYTE *item) {
    CapturedList *captured = NULL;
    for (int i = 0; i < capture->list_count && !captured; i++)
        if (capture->lists[i].list == list) captured = &capture->lists[i];
    if (!captured) {
        if (capture->list_count == MAX_LISTS) {
            capture->overflowed = TRUE;
            return;
        }
        captured = &capture->lists[capture->list_count++];
        captured->list = list;
        captured->count = 0;
    }
    if (captured->count == captured->capacity) {
        captured->capacity = captured->capacity ? captured->capacity * 2 : 256;
        captured->items = realloc(captured->items, (size_t)captured->capacity * RENDER_ITEM_SIZE);
    }
    memcpy(captured->items + (size_t)captured->count++ * RENDER_ITEM_SIZE, item, RENDER_ITEM_SIZE);
}

static void capture_clear(Capture *capture) {
    capture->list_count = 0;
    capture->overflowed = FALSE;
}

static Capture *capture_begin(int worker, LONG64 generation) {
    WorkerCaptures *own = &worker_captures[worker];
    if (own->generation != generation) {
        for (int i = 0; i < MAX_CHUNKS; i++) own->captures[i].waiting_chunk = 0;
        own->waiting = 0;
        own->generation = generation;
    }
    Capture *capture = own->captures;
    while (capture->waiting_chunk || capture->held) capture++;
    capture_clear(capture);
    return capture;
}

// Before the chunk is marked done: its counts are what the chunks after it wait for.
static void capture_end(int worker, Capture *capture, LONG chunk) {
    ChunkAppends *appends = &chunk_appends[chunk];
    appends->capture = capture;
    appends->list_count = capture->list_count;
    for (int i = 0; i < capture->list_count; i++) {
        appends->lists[i] = capture->lists[i].list;
        appends->counts[i] = capture->lists[i].count;
    }
    capture->waiting_chunk = chunk;
    worker_captures[worker].waiting++;
}

// list: {capacity, count, items}. A job's chunks are all claimed before it ends, so a late worker claims nothing.
static void place_chunk(LONG chunk, LONG64 generation) {
    ChunkAppends *appends = &chunk_appends[chunk];
    LONG64 claimed = appends->claimed;
    if (claimed >= generation || InterlockedCompareExchange64(&appends->claimed, generation, claimed) != claimed) return;
    Capture *capture = appends->capture;
    for (int i = 0; i < capture->list_count; i++) {
        CapturedList *captured = &capture->lists[i];
        const DWORD *list = (const DWORD *)captured->list;
        DWORD position = list[1];
        for (const ChunkAppends *before = &chunk_appends[1]; before < appends; before++)
            for (int k = 0; k < before->list_count; k++)
                if (before->lists[k] == captured->list) position += before->counts[k];
        appends->copied[i] = position + captured->count <= list[0];
        if (appends->copied[i])
            memcpy((BYTE *)(uintptr_t)list[2] + (size_t)position * RENDER_ITEM_SIZE, captured->items, (size_t)captured->count * RENDER_ITEM_SIZE);
        else capture->held = TRUE;
    }
    InterlockedExchange64(&appends->placed, generation);
}

// done: the generation each chunk last ran in.
static void place_captures(int worker, const volatile LONG64 *done) {
    WorkerCaptures *own = &worker_captures[worker];
    for (Capture *capture = own->captures; own->waiting && capture < own->captures + MAX_CHUNKS; capture++) {
        LONG before = 0;
        while (before < capture->waiting_chunk && done[before] == own->generation) before++;
        if (!capture->waiting_chunk || before < capture->waiting_chunk) continue;
        place_chunk(capture->waiting_chunk, own->generation);
        capture->waiting_chunk = 0;
        own->waiting--;
    }
}

// Items past a list's capacity go through the engine's append, which grows it. Returns how many did.
static DWORD finish_appends(LONG chunk_count, LONG64 generation, AppendFn append) {
    DWORD appended = 0;
    for (LONG chunk = 1; chunk < chunk_count; chunk++) place_chunk(chunk, generation);
    for (LONG chunk = 1; chunk < chunk_count; chunk++)
        while (chunk_appends[chunk].placed != generation) _mm_pause();
    for (LONG chunk = 1; chunk < chunk_count; chunk++) {
        ChunkAppends *appends = &chunk_appends[chunk];
        for (int i = 0; i < appends->list_count; i++) {
            if (appends->copied[i]) {
                ((DWORD *)appends->lists[i])[1] += appends->counts[i];
                continue;
            }
            for (DWORD k = 0; k < appends->counts[i]; k++) append(appends->lists[i], appends->capture->lists[i].items + (size_t)k * RENDER_ITEM_SIZE, 0);
            appended += appends->counts[i];
        }
        appends->capture->held = FALSE;
    }
    return appended;
}
