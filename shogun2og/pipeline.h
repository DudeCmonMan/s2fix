#pragma once
#include <windows.h>
#include <stdint.h>
#include <string.h>

// The render half keeps the engine's objects, as effects and the UI's portrait point at them; the update gets shadows.

// List objects are 0x44 bytes, the body from +4 and then its lock; every lock stays with its node.
#define VARIANT_NODE_BYTES 0x21c
#define VARIANT_LISTS 0x8c
#define VARIANT_LISTS_END 0x158
#define LIST_BODY 4
#define LIST_COUNT 4
#define LIST_SUBLIST_COUNT 0x10
#define LIST_SUBLISTS 0x14
#define LIST_OFFSETS 0x18
#define LIST_MERGE_FLAG 0x24
#define LIST_STATE 0x28
#define VARIANT_POSES 0x17c
#define VARIANT_POSE_LOCK 0x1a4
#define VARIANT_POSES_END 0x1bc
#define VARIANT_BLOOD 0x1f8
#define VARIANT_BLOOD_STATE 0xc
#define VARIANT_NODE_LOCK 0x204
#define LIST_CONSTRUCTOR_RVA 0x14ac580
#define VARIANT_CLEAR_RVA 0x14bfce0
#define PUSH_BACK_RVA 0x98b40
#define ARENA_CURRENT 4
#define ARENA_SLAB_COUNT 0x24
#define ARENA_SLABS 0x28
#define ARENA_LOCK 0x2c
#define ARENA_BLOCK_USED 0xf4244
#define ENGINE_LOCK_SPIN 10000

static const DWORD variant_list_objects[3] = {0x8c, 0xd0, 0x114};

typedef void *(__attribute__((thiscall)) *PipelineListConstructorFn)(BYTE *list);
typedef void(__attribute__((thiscall)) *PipelinePushBackFn)(BYTE *vector, const DWORD *value);

static inline void pipeline_swap_bytes(BYTE *a, BYTE *b, size_t size) {
    for (size_t i = 0; i < size; i++) {
        BYTE t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}

// Taken at each handoff: the update half's adds read these on the node they are given.
static inline void pipeline_variant_shadow_refresh(BYTE *shadow, const BYTE *render) {
    memcpy(shadow, render, VARIANT_LISTS);
    memcpy(shadow + VARIANT_LISTS_END, render + VARIANT_LISTS_END, VARIANT_POSES - VARIANT_LISTS_END);
    memcpy(shadow + VARIANT_POSES_END, render + VARIANT_POSES_END, VARIANT_BLOOD - VARIANT_POSES_END);
    // The shadow's lock is taken in the render node's place, whose spin another fix may lengthen.
    ((CRITICAL_SECTION *)(shadow + VARIANT_NODE_LOCK))->SpinCount = ((const CRITICAL_SECTION *)(render + VARIANT_NODE_LOCK))->SpinCount;
}

// The per-frame state and the locks are the shadow's own, built as the engine's constructor builds them.
static inline void pipeline_variant_shadow_init(BYTE *engine, BYTE *shadow) {
    memset(shadow, 0, VARIANT_NODE_BYTES);
    for (int i = 0; i < 3; i++) ((PipelineListConstructorFn)(engine + LIST_CONSTRUCTOR_RVA))(shadow + variant_list_objects[i]);
    DWORD zero = 0;
    ((PipelinePushBackFn)(engine + PUSH_BACK_RVA))(shadow + VARIANT_POSES + LIST_OFFSETS, &zero);
    InitializeCriticalSectionAndSpinCount((CRITICAL_SECTION *)(shadow + VARIANT_POSE_LOCK), ENGINE_LOCK_SPIN);
    InitializeCriticalSectionAndSpinCount((CRITICAL_SECTION *)(shadow + VARIANT_NODE_LOCK), ENGINE_LOCK_SPIN);
}

// With nothing being drawn. The render's clear leaves rows dirty set for the next prepare, so that byte stays.
static inline void pipeline_variant_swap(BYTE *render, BYTE *shadow) {
    for (int i = 0; i < 3; i++)
        pipeline_swap_bytes(render + variant_list_objects[i] + LIST_BODY, shadow + variant_list_objects[i] + LIST_BODY, LIST_STATE);
    pipeline_swap_bytes(render + VARIANT_POSES, shadow + VARIANT_POSES, VARIANT_POSE_LOCK - VARIANT_POSES);
    pipeline_swap_bytes(render + VARIANT_BLOOD, shadow + VARIANT_BLOOD, VARIANT_BLOOD_STATE);
}

// The engine's own reset takes whatever arena the scene's getter answers; this is the same reset for a given one.
static inline void pipeline_arena_reset(BYTE *arena) {
    BYTE *first = *(BYTE **)arena;
    *(BYTE **)(arena + ARENA_CURRENT) = first;
    if (first) *(DWORD *)(first + ARENA_BLOCK_USED) = 0;
    BYTE **slabs = *(BYTE ***)(arena + ARENA_SLABS);
    for (DWORD i = 0; i < *(DWORD *)(arena + ARENA_SLAB_COUNT); i++) slabs[i] = NULL;
}
