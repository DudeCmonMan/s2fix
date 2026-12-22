#pragma once
#include <windows.h>
#include <stdint.h>

// Counted only while enabled is set. Worker 0 splits; each writes its own slot but for one mark a job, to disturb less.
#define TRACE_WORKERS 8
#define TRACE_CPUS 64

typedef struct {
    // late: start to first chunk; moves: jobs begun on another core than the last; shared: on a core another began on.
    LONG64 joined, chunks, units, work, late, moves, shared;
    LONG64 chunks_on_cpu[TRACE_CPUS];
    LONG64 job_seen;
    BYTE last_core;
} __attribute__((aligned(64))) TraceWorker;

typedef struct {
    char name[24];
    // wait: the splitting thread idle for the last chunks; after: what it then does alone.
    LONG64 jobs, wall, wait, after;
    volatile LONG64 started;
    volatile LONG64 last_job_on_core[TRACE_CPUS];
    TraceWorker workers[TRACE_WORKERS];
} __attribute__((aligned(64))) SplitTrace;

#define TRACE_MAX 4
typedef struct {
    volatile LONG enabled;
    LONG count;
    // Filled by whoever sets enabled.
    BYTE core_of_cpu[TRACE_CPUS];
    SplitTrace traces[TRACE_MAX];
} SplitTraceTable;

static inline void trace_begin(const SplitTraceTable *table, SplitTrace *trace) {
    if (!table->enabled) return;
    trace->jobs++;
    trace->started = __builtin_ia32_rdtsc();
}

// Around one chunk: started is trace_now() before it.
static inline uint64_t trace_now(const SplitTraceTable *table) {
    return table->enabled ? __builtin_ia32_rdtsc() : 0;
}

static inline void trace_chunk(const SplitTraceTable *table, SplitTrace *trace, int worker, uint64_t started, LONG64 units) {
    if (!started) return;
    TraceWorker *w = &trace->workers[worker];
    DWORD cpu = GetCurrentProcessorNumber() & (TRACE_CPUS - 1);
    if (w->job_seen != trace->jobs) {
        w->job_seen = trace->jobs;
        w->joined++;
        w->late += started - trace->started;
        BYTE core = table->core_of_cpu[cpu];
        w->moves += core != w->last_core;
        w->last_core = core;
        w->shared += InterlockedExchange64(&trace->last_job_on_core[core], trace->jobs) == trace->jobs;
    }
    w->chunks++;
    w->units += units;
    w->work += __builtin_ia32_rdtsc() - started;
    w->chunks_on_cpu[cpu]++;
}

// waiting: trace_now() when the splitting thread ran out of chunks; done: when the last one was finished.
static inline void trace_end(SplitTrace *trace, uint64_t waiting, uint64_t done) {
    if (!waiting || !done) return;
    uint64_t now = __builtin_ia32_rdtsc();
    trace->wait += done - waiting;
    trace->after += now - done;
    trace->wall += now - trace->started;
}
