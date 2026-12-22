#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <immintrin.h>
#include <stdint.h>
#include <stdio.h>
#include "batchcopy.h"

// Every list must end byte for byte as the serial appends leave it, however late a worker is, with or without room.
#define JOBS 6000
#define MOST_OBJECTS 400
#define MOST_EACH 5
#define MOST_ITEMS (MOST_OBJECTS * MOST_EACH)
#define SPARE_ITEMS 2
#define UNTOUCHED 0xa5

typedef struct {
    DWORD capacity, count;
    BYTE *items;
} List;

static List lists[MAX_LISTS], expected[MAX_LISTS];
static BYTE *rooms[MAX_LISTS], *grown[MAX_LISTS];
static volatile LONG64 claim_word, chunk_done[MAX_CHUNKS];
static LONG chunk_count;
static BOOL appends_nothing;
static DWORD objects, chunk_objects, seed, lists_used;
static volatile LONG late_worker;
static volatile LONG64 returned_from[HELPERS + 1];
static DWORD late_finishes;

static DWORD mixed(DWORD value) {
    value = (value ^ seed) * 0x9e3779b1u;
    value = (value ^ value >> 15) * 0x85ebca77u;
    return value ^ value >> 13;
}

// The room's end is the page's end, so an item past it faults.
static BYTE *room_for(BYTE *room, DWORD capacity) {
    return room + (size_t)MOST_ITEMS * RENDER_ITEM_SIZE - (size_t)capacity * RENDER_ITEM_SIZE;
}

// Grows as the engine does, at once and only when full. The old room is wiped: nothing may still need it.
static DWORD __attribute__((thiscall)) append(BYTE *to, const BYTE *item, DWORD parallel) {
    (void)parallel;
    List *list = (List *)to;
    if (list->count == list->capacity) {
        int index = (int)(list - lists);
        BYTE *old = list->items;
        list->capacity = MOST_ITEMS;
        list->items = room_for(grown[index], MOST_ITEMS);
        memcpy(list->items, old, (size_t)list->count * RENDER_ITEM_SIZE);
        memset(rooms[index], 0xdd, (size_t)MOST_ITEMS * RENDER_ITEM_SIZE);
    }
    memcpy(list->items + (size_t)list->count++ * RENDER_ITEM_SIZE, item, RENDER_ITEM_SIZE);
    return list->count - 1;
}

static void run_objects(DWORD first, DWORD end, Capture *capture, List *into) {
    BYTE item[RENDER_ITEM_SIZE];
    for (DWORD object = first; object < end; object++)
        for (DWORD k = 0, each = mixed(object) % (MOST_EACH + 1); k < each; k++) {
            DWORD number = object * MOST_EACH + k, list = mixed(number + 0x10000) % lists_used;
            for (DWORD at = 0; at < RENDER_ITEM_SIZE; at += 4) *(DWORD *)(item + at) = mixed(number * 128 + at);
            if (capture) capture_item(capture, (BYTE *)&lists[list], item);
            else append((BYTE *)&into[list], item, 0);
        }
}

static void stall(LONG worker) {
    if (late_worker == worker)
        for (int i = 0; i < 4000; i++) _mm_pause();
}

static void run_chunk(LONG chunk, LONG64 generation, int worker) {
    if (!appends_nothing) {
        Capture *capture = chunk ? capture_begin(worker, generation) : NULL;
        stall(worker);
        run_objects(chunk * chunk_objects, min((chunk + 1) * chunk_objects, objects), capture, lists);
        if (capture) capture_end(worker, capture, chunk);
    }
    InterlockedExchange64(&chunk_done[chunk], generation);
}

// As if it got no CPU until the next job has begun, or is over.
static void miss_the_end(LONG64 generation) {
    while (claim_word >> 32 < generation + 2 + (generation & 2)) _mm_pause();
}

static void claim_chunks(LONG64 generation, int worker) {
    BOOL late = worker && late_worker == worker;
    for (;;) {
        LONG64 claim = claim_word;
        if (claim >> 32 != generation || (LONG)(claim & 0xffffffff) >= chunk_count) break;
        if (InterlockedCompareExchange64(&claim_word, claim + 1, claim) != claim) continue;
        run_chunk((LONG)(claim & 0xffffffff), generation, worker);
        if (late) miss_the_end(generation);
        place_captures(worker, chunk_done);
    }
}

static DWORD WINAPI helper(LPVOID worker) {
    for (LONG64 seen = 0;;) {
        LONG64 claim = claim_word;
        if (claim >> 32 == seen) {
            _mm_pause();
            continue;
        }
        seen = claim >> 32;
        claim_chunks(seen, (int)(INT_PTR)worker);
        InterlockedExchange64(&returned_from[(INT_PTR)worker], seen);
    }
    return 0;
}

static DWORD run_job(void) {
    LONG64 generation = (claim_word >> 32) + 1;
    InterlockedExchange64(&claim_word, generation << 32 | 0x7fffffff);
    chunk_objects = max(1, (objects + MAX_CHUNKS - 1) / MAX_CHUNKS);
    chunk_count = (LONG)((objects + chunk_objects - 1) / chunk_objects);
    generation++;
    InterlockedExchange64(&claim_word, generation << 32 | 1);
    run_chunk(0, generation, 0);
    claim_chunks(generation, 0);
    for (LONG chunk = 0; chunk < chunk_count; chunk++)
        while (chunk_done[chunk] != generation) _mm_pause();
    if (appends_nothing) return 0;
    for (LONG chunk = 1; chunk < chunk_count; chunk++) late_finishes += chunk_appends[chunk].placed != generation;
    return finish_appends(chunk_count, generation, append);
}

static BOOL untouched(const BYTE *bytes, size_t size) {
    for (size_t i = 0; i < size; i++)
        if (bytes[i] != UNTOUCHED) return FALSE;
    return TRUE;
}

int main(void) {
    for (int l = 0; l < MAX_LISTS; l++) {
        size_t size = (size_t)MOST_ITEMS * RENDER_ITEM_SIZE, pages = (size + 0xfff) & ~(size_t)0xfff;
        BYTE **each[] = {&rooms[l], &grown[l], &expected[l].items};
        for (int r = 0; r < 3; r++) {
            BYTE *block = VirtualAlloc(NULL, pages + 0x1000, MEM_RESERVE, PAGE_NOACCESS);
            VirtualAlloc(block, pages, MEM_COMMIT, PAGE_READWRITE);
            *each[r] = block + pages - size;
        }
    }
    for (int w = 1; w <= HELPERS; w++) CreateThread(NULL, 0, helper, (LPVOID)(INT_PTR)w, 0, NULL);
    DWORD wrong = 0, wrong_growth = 0, grown_jobs = 0, items = 0;
    for (DWORD job = 0; job < JOBS; job++) {
        seed = job * 0x2545f491u + 1;
        objects = 1 + mixed(1) % MOST_OBJECTS;
        lists_used = 1 + mixed(2) % MAX_LISTS;
        late_worker = (LONG)(mixed(3) % (2 * HELPERS));
        for (int l = 0; l < MAX_LISTS; l++) expected[l].count = 0, expected[l].capacity = MOST_ITEMS;
        run_objects(0, objects, NULL, expected);
        BOOL short_of_room = FALSE;
        for (int l = 0; l < MAX_LISTS; l++) {
            // Exactly enough, a little more, or too little: from none to one item short.
            DWORD count = expected[l].count, kind = mixed(4 + l) % 4;
            DWORD capacity = kind == 0 ? count : kind == 1 && count ? mixed(8 + l) % count : min(count + SPARE_ITEMS, MOST_ITEMS);
            short_of_room |= capacity < count;
            lists[l] = (List){capacity, 0, room_for(rooms[l], capacity)};
            memset(lists[l].items, UNTOUCHED, (size_t)capacity * RENDER_ITEM_SIZE);
        }
        DWORD one_by_one = run_job();
        // As the soldier loop, which shares the workers: what they left behind must stay out of it.
        appends_nothing = TRUE;
        if (mixed(5) % 2) run_job();
        appends_nothing = FALSE;
        wrong_growth += !short_of_room && one_by_one;
        grown_jobs += one_by_one != 0;
        for (int l = 0; l < MAX_LISTS; l++) {
            const List *list = &lists[l];
            DWORD count = expected[l].count;
            items += count;
            wrong += list->count != count || memcmp(list->items, expected[l].items, (size_t)count * RENDER_ITEM_SIZE) ||
                     (list->capacity != MOST_ITEMS && !untouched(list->items + (size_t)count * RENDER_ITEM_SIZE, (size_t)(list->capacity - count) * RENDER_ITEM_SIZE));
        }
        for (int w = 0; w <= HELPERS; w++)
            for (int c = 0; c < MAX_CHUNKS; c++) wrong += worker_captures[w].captures[c].held;
    }
    LONG64 after_all = (claim_word >> 32) + 4;
    InterlockedExchange64(&claim_word, after_all << 32 | 0x7fffffff);
    ULONGLONG deadline = GetTickCount64() + 2000;
    int lost_helpers = 0;
    for (int w = 1; w <= HELPERS; w++) {
        while (returned_from[w] != after_all && GetTickCount64() < deadline) Sleep(1);
        lost_helpers += returned_from[w] != after_all;
    }
    printf("%d jobs, %lu items: %lu lists or buffers wrong; %lu jobs outgrew a list, %lu grew one with room; %lu chunks left to the splitting thread; %d helpers lost\n",
           JOBS, items, wrong, grown_jobs, wrong_growth, late_finishes, lost_helpers);
    BOOL failed = lost_helpers || wrong || wrong_growth || !grown_jobs || !late_finishes;
    printf("test_batchcopy: %s\n", failed ? "FAILED" : "passed");
    return failed;
}
