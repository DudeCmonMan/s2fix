#pragma once
#include <windows.h>
#include <immintrin.h>
#include "renderitem.h"
#include "spinwait.h"
#include "splittrace.h"

// Items move in place: going through a second list costs time and address space, which the game is short of.
#ifndef SORT_HELPERS
#define SORT_HELPERS 3
#endif
// The sorting thread, the helpers, and a thread that only waits for the sort.
#define SORT_WORKERS (SORT_HELPERS + 2)
#define SORT_SPIN_US 50
// Shorter lists sort about as fast on one thread.
#define SORT_SPLIT_MIN 2048
#define SORT_CHUNK_MIN 512
#define SORT_MAX_CHUNKS 128
#define SORT_CUTS 128

typedef struct {
    FullKey keys[FEW_KEYS_MAX];
    uint32_t counts[FEW_KEYS_MAX];
    uint16_t slots[FEW_KEYS_SLOTS], merged_ids[FEW_KEYS_MAX];
    uint32_t distinct;
    uint32_t *placed;
    LONG phase;
} __attribute__((aligned(64))) SortWorker;

// Returns the items it handled.
typedef uint32_t (*SortChunkFn)(uint32_t chunk, SortWorker *worker);

enum { PHASE_SCAN, PHASE_KEYS, PHASE_ORDER, PHASE_MOVE, SORT_PHASES };

typedef struct {
    LONG64 splits, fallbacks, verified, differing;
    LONG64 cycles[SORT_PHASES];
} SortSplitStats;

__declspec(dllexport) volatile SortSplitStats sort_split_stats[LISTS];
__declspec(dllexport) SplitTraceTable split_trace_table = {.count = LISTS, .traces = {{.name = "sort list A"}, {.name = "sort list B"}, {.name = "sort list C"}}};

static struct {
    ListKind list;
    int tie_grouping, words;
    uint8_t *first;
    uint32_t count, chunk_items, chunk_count, cut_shift;
    size_t capacity;
    uint32_t *order;
    uint16_t *ids;
    uint8_t chunk_worker[SORT_MAX_CHUNKS];
    uint32_t position[FEW_KEYS_MAX], cuts[SORT_CUTS];
    uint8_t held[SORT_CUTS][RENDER_ITEM_SIZE];
    SortChunkFn run;
    LONG phase, phase_chunks;
    SplitTrace *trace;
    uint64_t phased, waited;
} split;
static SortWorker sort_workers[SORT_WORKERS];
static volatile LONG chunks_left __attribute__((aligned(64))), chunks_finished __attribute__((aligned(64)));
static volatile LONG first_unsorted __attribute__((aligned(64))), too_many_keys;

static void claim_sort_chunks(int worker) {
    LONG ran = 0;
    for (LONG left = chunks_left; left; left = chunks_left) {
        if (InterlockedCompareExchange(&chunks_left, left - 1, left) != left) continue;
        // Everything is read after the claim, so one made on a count seen in an earlier phase is a chunk of this phase.
        uint64_t started = split.trace ? __builtin_ia32_rdtsc() : 0;
        uint32_t items = split.run((uint32_t)(split.phase_chunks - left), &sort_workers[worker]);
        if (started) trace_chunk(&split_trace_table, split.trace, worker, started, items);
        ran++;
    }
    if (ran) InterlockedExchangeAdd(&chunks_finished, ran);
}

// For a thread waiting until another one's sort is done.
static void help_current_sort(void) {
    if (chunks_left) claim_sort_chunks(SORT_HELPERS + 1);
}

// Workers count from 1, the sorting thread being 0.
static void help_sorts(int worker) {
    for (;;) {
        LONGLONG deadline = spin_deadline(SORT_SPIN_US);
        for (int round = 0; !chunks_left && !spin_expired(round, deadline); round++) _mm_pause();
        LONG none = 0;
        if (!chunks_left) WaitOnAddress(&chunks_left, &none, sizeof none, INFINITE);
        claim_sort_chunks(worker);
    }
}

static void run_phase(SortChunkFn run, uint32_t chunks) {
    uint64_t started = __builtin_ia32_rdtsc();
    split.run = run;
    split.phase++;
    split.phase_chunks = (LONG)chunks;
    chunks_finished = 0;
    InterlockedExchange(&chunks_left, (LONG)chunks);
    WakeByAddressAll((void *)&chunks_left);
    claim_sort_chunks(0);
    uint64_t waiting = __builtin_ia32_rdtsc();
    while (__atomic_load_n(&chunks_finished, __ATOMIC_ACQUIRE) != (LONG)chunks) _mm_pause();
    uint64_t done = __builtin_ia32_rdtsc();
    split.waited += done - waiting;
    split.phased += done - started;
}

static uint8_t *split_item(uint32_t index) {
    return split.first + (size_t)index * RENDER_ITEM_SIZE;
}

static uint32_t chunk_end(uint32_t first) {
    return min(first + split.chunk_items, split.count);
}

// The first item in [from, to) that belongs before the one ahead of it, or to.
static uint32_t scan_order(uint32_t from, uint32_t to) {
    uint64_t previous[MAX_KEY_WORDS], current[MAX_KEY_WORDS];
    item_key(split.list, split.tie_grouping, split_item(from - 1), previous);
    for (uint32_t i = from; i < to; i++) {
        item_key(split.list, split.tie_grouping, split_item(i), current);
        if (words_less(current, previous, split.words)) return i;
        memcpy(previous, current, sizeof previous);
    }
    return to;
}

static uint32_t scan_chunk(uint32_t chunk, SortWorker *worker) {
    (void)worker;
    uint32_t from = (chunk + 1) * split.chunk_items, to = chunk_end(from);
    if ((LONG)from >= first_unsorted) return 0;
    uint32_t unsorted = scan_order(from, to);
    if (unsorted < to)
        for (LONG lowest = first_unsorted; (LONG)unsorted < lowest; lowest = first_unsorted) InterlockedCompareExchange(&first_unsorted, (LONG)unsorted, lowest);
    return unsorted - from;
}

// The caller looks at the first chunk alone: an unsorted list nearly always shows there.
static uint32_t find_unsorted(void) {
    uint32_t unsorted = scan_order(1, split.chunk_items);
    if (unsorted < split.chunk_items) return unsorted;
    first_unsorted = (LONG)split.count;
    run_phase(scan_chunk, split.chunk_count - 1);
    return (uint32_t)first_unsorted;
}

static int key_id(SortWorker *worker, const uint64_t *key) {
    for (uint32_t slot = key_slot(key, split.words);; slot = (slot + 1) & (FEW_KEYS_SLOTS - 1)) {
        uint32_t id = worker->slots[slot];
        if (!id) {
            if (worker->distinct == FEW_KEYS_MAX) return -1;
            id = worker->distinct++;
            memcpy(worker->keys[id].words, key, sizeof worker->keys[id].words);
            worker->counts[id] = 0;
            worker->slots[slot] = (uint16_t)(id + 1);
            return (int)id;
        }
        const uint64_t *known = worker->keys[id - 1].words;
        int same = 1;
        for (int i = 0; i < split.words; i++) same &= known[i] == key[i];
        if (same) return (int)id - 1;
    }
}

static BOOL joins_phase(SortWorker *worker) {
    if (worker->phase == split.phase) return FALSE;
    worker->phase = split.phase;
    return TRUE;
}

static void clear_keys(SortWorker *worker) {
    memset(worker->slots, 0, sizeof worker->slots);
    worker->distinct = 0;
}

static uint32_t key_chunk(uint32_t chunk, SortWorker *worker) {
    if (too_many_keys) return 0;
    if (joins_phase(worker)) clear_keys(worker);
    split.chunk_worker[chunk] = (uint8_t)(worker - sort_workers);
    uint32_t from = chunk * split.chunk_items, to = chunk_end(from);
    for (uint32_t i = from; i < to; i++) {
        uint64_t key[MAX_KEY_WORDS] = {0};
        item_key(split.list, split.tie_grouping, split_item(i), key);
        int id = key_id(worker, key);
        if (id < 0) {
            too_many_keys = 1;
            return i - from;
        }
        split.ids[i] = (uint16_t)id;
        worker->counts[id]++;
    }
    return to - from;
}

// A merge sort of its own: qsort's calls through a pointer take longer than the rest of the ordering.
static const uint32_t *rank_keys(const SortWorker *all) {
    static uint32_t buffer[2][FEW_KEYS_MAX];
    uint32_t *sorted = buffer[0], *spare = buffer[1], count = all->distinct;
    for (uint32_t id = 0; id < count; id++) sorted[id] = id;
    for (uint32_t width = 1; width < count; width *= 2) {
        for (uint32_t start = 0; start < count; start += 2 * width) {
            uint32_t middle = min(start + width, count), end = min(start + 2 * width, count);
            for (uint32_t a = start, b = middle, out = start; out < end; out++) {
                BOOL take_b = a == middle || (b < end && words_less(all->keys[sorted[b]].words, all->keys[sorted[a]].words, split.words));
                spare[out] = sorted[take_b ? b++ : a++];
            }
        }
        uint32_t *swap = sorted;
        sorted = spare;
        spare = swap;
    }
    return sorted;
}

// Joins the workers' keys into the caller's table and gives each key its first place; FALSE when there are too many.
static BOOL place_keys(void) {
    SortWorker *all = &sort_workers[0];
    if (joins_phase(all)) clear_keys(all);
    for (uint32_t id = 0; id < all->distinct; id++) all->merged_ids[id] = (uint16_t)id;
    for (int w = 1; w < SORT_WORKERS; w++) {
        SortWorker *worker = &sort_workers[w];
        if (worker->phase != split.phase) continue;
        for (uint32_t id = 0; id < worker->distinct; id++) {
            int merged = key_id(all, worker->keys[id].words);
            if (merged < 0) return FALSE;
            worker->merged_ids[id] = (uint16_t)merged;
            all->counts[merged] += worker->counts[id];
        }
    }
    const uint32_t *ranked = rank_keys(all);
    uint32_t place = 0;
    for (uint32_t rank = 0; rank < all->distinct; rank++) {
        split.position[ranked[rank]] = place;
        place += all->counts[ranked[rank]];
    }
    return TRUE;
}

// order[i]: the item place i gets; chunks are taken in order, so ties keep theirs. Returns the items out of place.
static uint32_t build_order(void) {
    uint32_t moving = 0;
    for (uint32_t chunk = 0; chunk < split.chunk_count; chunk++) {
        const uint16_t *merged_ids = sort_workers[split.chunk_worker[chunk]].merged_ids;
        uint32_t from = chunk * split.chunk_items, to = chunk_end(from);
        for (uint32_t i = from; i < to; i++) {
            uint32_t place = split.position[merged_ids[split.ids[i]]]++;
            split.order[place] = i;
            moving += place != i;
        }
    }
    return moving;
}

// Items held aside at some places cut the cycles into segments for the threads; evenly spaced, all could miss.
static uint32_t cut_cycles(void) {
    split.cut_shift = 0;
    while ((split.count - 1) >> split.cut_shift >= SORT_CUTS) split.cut_shift++;
    uint32_t cuts = ((split.count - 1) >> split.cut_shift) + 1;
    for (uint32_t cut = 0; cut < cuts; cut++) {
        uint32_t offset = cut * 0x9e3779b1u >> (32 - split.cut_shift);
        split.cuts[cut] = min(cut << split.cut_shift | offset, split.count - 1);
        copy_item(split.held[cut], split_item(split.cuts[cut]));
    }
    return cuts;
}

static BOOL is_cut(uint32_t index) {
    return split.cuts[index >> split.cut_shift] == index;
}

static void clear_placed(SortWorker *worker) {
    memset(worker->placed, 0, (split.count / 32 + 1) * sizeof *worker->placed);
}

static uint32_t move_segment(uint32_t cut, SortWorker *worker) {
    if (joins_phase(worker)) clear_placed(worker);
    const uint32_t *order = split.order;
    uint32_t hole = split.cuts[cut], source = order[hole], ahead = source, moved = 1;
    if (source == hole) return 0;
    for (int step = 0; step < PREFETCH_DISTANCE && !is_cut(ahead); step++, ahead = order[ahead]) prefetch_item(split_item(ahead));
    for (; !is_cut(source); source = order[source], moved++) {
        if (!is_cut(ahead)) {
            prefetch_item(split_item(ahead));
            ahead = order[ahead];
        }
        copy_item(split_item(hole), split_item(source));
        worker->placed[hole / 32] |= 1u << hole % 32;
        hole = source;
    }
    copy_item(split_item(hole), split.held[source >> split.cut_shift]);
    worker->placed[hole / 32] |= 1u << hole % 32;
    return moved;
}

// The cycles no cut fell in are short, so the caller moves them.
static void move_uncut(void) {
    SortWorker *all = &sort_workers[0];
    if (joins_phase(all)) clear_placed(all);
    for (int w = 1; w < SORT_WORKERS; w++)
        if (sort_workers[w].phase == split.phase)
            for (uint32_t word = 0; word <= split.count / 32; word++) all->placed[word] |= sort_workers[w].placed[word];
    uint8_t held[RENDER_ITEM_SIZE];
    for (uint32_t start = 0; start < split.count; start++) {
        if (all->placed[start / 32] == UINT32_MAX) {
            start |= 31;
            continue;
        }
        if (split.order[start] == start || all->placed[start / 32] >> start % 32 & 1) continue;
        copy_item(held, split_item(start));
        uint32_t hole = start;
        for (uint32_t source = split.order[hole]; source != start; source = split.order[hole]) {
            copy_item(split_item(hole), split_item(source));
            all->placed[source / 32] |= 1u << source % 32;
            hole = source;
        }
        copy_item(split_item(hole), held);
    }
}

// One block for the places, key ids and placed marks; nothing in it outlives a sort.
static BOOL reserve_split(size_t count) {
    if (count <= split.capacity) return TRUE;
    size_t capacity = (count * 3 / 2 | 31) + 1, placed_words = capacity / 32 + 1;
    free(split.order);
    split.capacity = 0;
    split.order = malloc(capacity * (sizeof *split.order + sizeof *split.ids) + SORT_WORKERS * placed_words * sizeof(uint32_t));
    if (!split.order) return FALSE;
    uint32_t *placed = split.order + capacity;
    for (int w = 0; w < SORT_WORKERS; w++) sort_workers[w].placed = placed + w * placed_words;
    split.ids = (uint16_t *)(placed + SORT_WORKERS * placed_words);
    split.capacity = capacity;
    return TRUE;
}

static uint64_t phase_done(volatile SortSplitStats *stats, int phase, uint64_t started) {
    uint64_t now = __builtin_ia32_rdtsc();
    stats->cycles[phase] += (LONG64)(now - started);
    return now;
}

static long long split_sort(ListKind list, int tie_grouping, uint8_t *first, uint8_t *last, int tail_merge, int *merged) {
    volatile SortSplitStats *stats = &sort_split_stats[list];
    uint64_t started = __builtin_ia32_rdtsc(), key[MAX_KEY_WORDS];
    uint32_t count = (uint32_t)((last - first) / RENDER_ITEM_SIZE);
    split.list = list;
    split.tie_grouping = tie_grouping;
    split.words = item_key(list, tie_grouping, first, key);
    split.first = first;
    split.count = count;
    split.chunk_items = max(SORT_CHUNK_MIN, (count + SORT_MAX_CHUNKS - 1) / SORT_MAX_CHUNKS);
    split.chunk_count = (count + split.chunk_items - 1) / split.chunk_items;
    uint32_t sorted = find_unsorted();
    started = phase_done(stats, PHASE_SCAN, started);
    if (sorted == count) return 0;
    if (tail_merge && count - sorted <= TAIL_MAX && (count - sorted) * 8 <= count) {
        if (merged) *merged = 1;
        return merge_tail(list, tie_grouping, first, sorted, count);
    }
    too_many_keys = 0;
    run_phase(key_chunk, split.chunk_count);
    started = phase_done(stats, PHASE_KEYS, started);
    if (too_many_keys || !place_keys()) {
        stats->fallbacks++;
        return sort_render_items(list, tie_grouping, first, last, tail_merge, 1, merged);
    }
    uint32_t moving = build_order(), cuts = cut_cycles();
    started = phase_done(stats, PHASE_ORDER, started);
    run_phase(move_segment, cuts);
    move_uncut();
    permute_cycles += phase_done(stats, PHASE_MOVE, started) - started;
    return moving;
}

// As sort_render_items with few_keys, for a list of SORT_SPLIT_MIN items or more, from one thread at a time.
static long long split_sort_render_items(ListKind list, int tie_grouping, uint8_t *first, uint8_t *last, int tail_merge, int *merged) {
    // While few_keys backs off, this list kind has too many keys here too.
    if (few.backoff[list] || !reserve_split((last - first) / RENDER_ITEM_SIZE))
        return sort_render_items(list, tie_grouping, first, last, tail_merge, 1, merged);
    sort_split_stats[list].splits++;
    split.phased = split.waited = 0;
    split.trace = split_trace_table.enabled ? &split_trace_table.traces[list] : NULL;
    if (split.trace) trace_begin(&split_trace_table, split.trace);
    uint64_t started = __builtin_ia32_rdtsc();
    long long moved = split_sort(list, tie_grouping, first, last, tail_merge, merged);
    // The phases' waits as one, then what the caller did outside the phases.
    uint64_t alone_since = started + split.phased;
    if (split.trace) trace_end(split.trace, alone_since - split.waited, alone_since);
    return moved;
}
