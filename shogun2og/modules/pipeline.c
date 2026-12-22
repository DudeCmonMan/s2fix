#define _WIN32_WINNT 0x0A00
#include "../s2module.h"
#include "../checks/pipeline.h"
#include "../pipeline.h"
#include "../spinwait.h"
#include <d3d11.h>
#include <stdint.h>
#include <wchar.h>
#include <xmmintrin.h>

// Main updates frame N+1, writing to shadows, while a render thread draws frame N from the engine's own objects.
#define SCENE_OFFSET 0x1c
#define SCENE_ARENA 0x2e0
#define SCENE_QUEUE_COUNT 0x428
#define SCENE_QUEUES 0x42c
#define RUN_FRAME_SLOT_RVA 0x17547f8
#define APP_RVA 0x17c755c
#define APP_HANDLER_COUNT 0x38
#define APP_HANDLERS 0x3c
#define VARIANT_VTABLE_RVA 0x1769914
#define LIST_BYTES 0x44
#define LIST_RESET_RVA 0x14bf490
#define RIGID_VTABLE_RVA 0x176aa68
#define RIGID_EXTERNAL_COUNT 0x23c
#define RIGID_EXTERNALS 0x240
#define EXTERNAL_INTERFACE 0x44
#define DYNAMIC_VTABLE_RVA 0x176c118
#define DYNAMIC_BYTES 0x2c4
#define DYNAMIC_POINTER 0x278
#define DYNAMIC_POINTER_COUNT 0x27c
#define CLOTH_VERTEX_BYTES 0x20
#define ROPE_VERTEX_BYTES 0x30
#define ROPE_GATHER_SLOT_RVA 0x176ba68
#define ROPE_MESH_LIST 0x6c
#define ROPE_MESH_ITEM 0x70
#define ROPE_LIST_ITEMS 0xc
#define ROPE_ITEM_BYTES 0x4c
#define ROPE_ITEM_VERTICES 0x4
#define CLOTH_MESH_VERTICES 0x8c
#define ARENA_ALLOCATE_RVA 0x134a3f0
// A frame arena block's data; the next block's address follows it.
#define ARENA_BLOCK_NEXT 0xf4240
#define OUTLINE_VTABLE_RVA 0x176526c
#define OUTLINE_LIST 0x7c
#define PROJECTILE_VTABLE_RVA 0x1762088
#define PROJECTILE_BYTES 0x22c
#define PROJECTILE_OBJECT 0x50
#define PROJECTILE_VECTORS 0x54
#define PROJECTILE_VECTORS_BYTES 0x24
#define PROJECTILE_TIME 0x228
#define LIGHTING_VTABLE_RVA 0x1760ed8
#define LIGHTING_BYTES 0xd8
#define LIGHTING_LISTS 0x9c
#define LIGHTING_LISTS_BYTES 0x18
#define VEGETATION_VTABLE_RVA 0x1761bd0
#define VEGETATION_TYPE_COUNT 0x8c
#define VEGETATION_TYPES 0x90
#define TREE_TYPE_BYTES 0x144
#define TREE_INSTANCES 0x10c
#define TREE_LOCK 0x12c
#define INDICATOR_VTABLE_RVA 0x17555dc
#define SPRITES_VTABLE_RVA 0x1757538
#define SPRITES_BYTES 0x398
// What the sprite adds read through the node's UI effect (+0x170, its getter vtbl+0xd4, then +0x24).
#define SPRITES_DRAWN 0x200
#define SPRITE_VECTOR 0x34
#define TERRAIN_VTABLE_RVA 0x1769f58
#define TERRAIN_DISPLAY 0x58
#define DISPLAY_CULLED 0x50
#define DISPLAY_REGIONS 0x58
#define DISPLAY_CULL_OUTPUTS 0x138
#define DISPLAY_LINES 0x15c
#define DISPLAY_QUADS 0x168
#define LINE_BYTES 0x48
#define LINE_DESTROY_RVA 0x14ac380
#define MAX_VECTOR_PAIRS 512
#define IMPOSTERS_VTABLE_RVA 0x17636c8
#define IMPOSTER_ATLAS_COUNT 0x9c
#define IMPOSTER_ATLASES 0xa0
#define ATLAS_MESH_QUADS 0x6c
#define IMPOSTER_BYTES 0x340124
#define IMPOSTER_HEADER 0x110
#define IMPOSTER_RANGES 0x110
#define IMPOSTER_SLOTS 0x80110
#define IMPOSTER_ENTRIES 0x80114
#define IMPOSTER_RESERVED 0x340114
#define IMPOSTER_ENTRY_BYTES 0x2c
#define IMPOSTER_CAPACITY 0x10000
#define SCENE_CAMERA 0x14
#define SCENE_CAMERA_END 0x2e0
#define SCENE_FRUSTUM 0x14c
#define SCENE_TIMES 0x324
#define SCENE_TIMES_END 0x33d
#define SCENE_SHADOW_VIEW 0x378
#define SCENE_LIGHTING 0x480
// +0x90..+0xd8, the atlas sizes and viewports between the outputs, belong to the view's resource creation.
#define SHADOW_VIEW_BYTES 0x950
#define SHADOW_SPLITS 0x7c
#define SHADOW_SPLITS_END 0x90
#define SHADOW_CASCADES 0xd8
#define SHADOW_CASCADES_END 0x93c
// Every gather finds its effects node through the mesh (+0x34..+0x40, one in use).
#define EFFECTS_VTABLE_RVA 0x1764190
#define SEA_VTABLE_RVA 0x1756adc
#define EFFECTS_OWNER 0x50
#define OWNER_NODE_COUNT 0xcc
#define OWNER_NODES 0xd0
#define EFFECT_NODE_BYTES 0x5c
#define NODE_INSTANCES 0x20
#define NODE_INSTANCE_COUNT 0x24
#define NODE_INSTANCE_DATA 0x28
#define NODE_MESHES 0x34
#define MESH_NODE 0x5c
#define EFFECT_SUBMIT_SLOT_RVA 0x1764278
#define EFFECT_MESHES_SLOT_RVA 0x17642b8
#define INSTANCE_COPY_BYTES 0x20
#define INSTANCE_EMITTER 0x1c
#define EMITTER_DRAWN 0x20
#define EMITTER_PARTICLES 0x28
#define RING_EMITTER_BYTES 0x60
#define RING_RANGES 0x48
#define RING_PARTICLE_BYTES 0x28
#define RIBBON_VTABLE_RVA 0x17643a8
#define RIBBON_EMITTER_BYTES 0x48
#define RIBBON_COUNT 0x2c
#define RIBBON_PARTICLE_BYTES 0x78
#define RIBBON_SEGMENTS 0x6c
#define SEGMENT_BYTES 0x60
#define MAX_EFFECT_NODES 1024
#define COPY_CHUNK_BYTES 0x100000
#define MAX_LIST_PAIRS 1024
// Rigid's six, Dynamic's five and Outline's one take the rest.
#define MAX_EXTERNALS (MAX_LIST_PAIRS - 12)
#define LIST_MAP_BITS 12
#define LIST_MAP_SIZE (1 << LIST_MAP_BITS)
#define ENGINE_RVA 0x1c9a920
#define ENGINE_FRAME_COUNTER 0x69ccc
#define ENGINE_PAUSED 0x6986e
#define ENGINE_RECOVERY 0x69872
#define SETTINGS_RVA 0x1c9a924
#define PRESENT_SLOT_RVA 0x1754800
#define DECAL_ADD_SLOT_RVA 0x1769fbc
#define TILE_VIEW_ADD_SLOT_RVA 0x1769fc0
// The settings' setter writes the device's windowed flag along with its own.
#define DEVICE_RVA 0x1c9a93c
#define DEVICE_READY 0x70
#define DEVICE_D3D 0xb8
#define DEVICE_SWAP_CHAIN 0xbc
#define DEVICE_WINDOWED 0x1bf0
#define SETTINGS_WINDOWED 0x1c
#define TEB_TLS_SLOTS 0xe10
#define TEB_TLS_EXPANSION 0xf94
#define TEB_SLOT_COUNT 64
#define QUADS_TASK_VTABLE_RVA 0x17670e4
#define QUADS_TASK_RUN_RVA 0x146b0c0
#define REGION_TASK_VTABLE_RVA 0x176b7d4
#define REGION_TASK_RUN_RVA 0x14c5380
#define LOADING_DRAW_SLOT_RVA 0x1752500
#define SET_FULLSCREEN_SLOT_RVA 0x1766738
#define CALL_ARGUMENTS 7
// tbb::task_scheduler_init::initialize(int) and terminate(), thiscall on its 4-byte object.
#define TBB_INITIALIZE_SLOT_RVA 0x15a199c
#define TBB_TERMINATE_SLOT_RVA 0x15a1990
// As TBB's workers', whose tasks its waits can take.
#define RENDER_THREAD_STACK 0x200000
#define RENDER_SPIN_US 50
#define STALL_MS 1000

static const DWORD arena_getter_slots[2] = {0x1754134, 0x1754138};
// Reached only from their nodes' writers. A kind's shadows keep one element type, so the terrain's quads are their own.
enum { VECTOR_POINTS, VECTOR_QUADS, VECTOR_SPRITES, VECTOR_REGIONS, VECTOR_LINES, PUSHES, VECTOR_TERRAIN_QUADS = PUSHES, VECTOR_KINDS };
static const DWORD push_rvas[PUSHES] = {0x1403850, 0x1403a70, 0x1403770, 0x14da8c0, 0x14db190};
static const BYTE push_prologues[PUSHES][6] = {{0x51, 0x56, 0x57, 0x8b, 0xf9}, {0x56, 0x8b, 0xf1, 0x8b, 0x46, 0x04}, {0x56, 0x8b, 0xf1, 0x8b, 0x56, 0x04},
                                                     {0x56, 0x8b, 0xf1, 0x8b, 0x46, 0x04}, {0x83, 0xec, 0x08, 0x53, 0x55}};
static const BYTE push_prologue_sizes[PUSHES] = {5, 6, 6, 6, 5};
// Per marker vector: its count's offset (the data follows), each object's per-frame vector, that vector's kind.
static const DWORD indicator_objects[3][3] = {{0x74, 0x44, VECTOR_POINTS}, {0x80, 0x44, VECTOR_POINTS}, {0x8c, 0x40, VECTOR_QUADS}};
static const DWORD sprite_objects[2] = {0x5c, 0x68};
// Held for the handoff: they write what the render half reads.
enum { CALL_TILE_LIST, CALL_FLAG, CALL_TILE_FLAG, CALL_TILE_RECT, CALL_TILE_POINT, CALL_CULL, CALL_SPRITE_ACTIVE, CALL_SPRITE_COUNT, CALL_SATURATION, DEFERRED_KINDS, CALL_DECAL = DEFERRED_KINDS };
static const DWORD deferred_slots[DEFERRED_KINDS] = {0x1769fc4, 0x1769fd0, 0x1769fd4, 0x1769fd8, 0x1769fe4, 0x1769fe8, 0x1757590, 0x1757598, 0x17541e0};
// Slots are swapped, not the functions hooked: other classes share several of them.
enum { SLOT_CAMERA, SLOT_FRUSTUM, SLOT_TIMES, SLOT_TIME, SLOT_DELTA, SLOT_VIEWPORT, SLOT_VIEWPORT_2, SLOT_CASCADES, SLOT_TEST_A, SLOT_TEST_B, SLOT_TEST_C,
       SLOT_WEATHER, SLOT_SPRITE_ADD_A, SLOT_SPRITE_ADD_B, SLOTS };
static const DWORD slots[SLOTS] = {0x175414c, 0x1754148, 0x1754144, 0x17541f4, 0x17541f8, 0x175419c, 0x17541fc, 0x1756348, 0x1756380,
                                   0x1756384, 0x1756388, 0x1763038, 0x17575b4, 0x17575b8};
static const DWORD battle_handler_vtables[2] = {0x15c4c38, 0x15c822c};
static const DWORD thunk_rvas[3] = {0x14bc670, 0x14bb480, 0x14bc680};
static const DWORD rigid_lists[6] = {0xa0, 0xe4, 0x128, 0x16c, 0x1b0, 0x1f4};
static const DWORD dynamic_lists[5] = {0x70, 0xb4, 0xf8, 0x13c, 0x180};
// Rigid's six, the external lists', Dynamic's and Outline's.
#define LIST_APPENDS 9
static const DWORD list_append_rvas[LIST_APPENDS] = {0x14da380, 0x14da000, 0x14d9c80, 0x14d9e40, 0x14da540, 0x14da1c0, 0x14d9ac0, 0x14ec600, 0x148a250};
// The Lighting node's writers with 3 arguments: E's and D's.
static const DWORD lighting_writer_rvas[2] = {0x1454220, 0x14534c0};
static const BYTE thunk_prologues[3][6] = {{0x8b, 0x81, 0x8c, 0x00, 0x00, 0x00}, {0x8b, 0x81, 0xd0, 0x00, 0x00, 0x00}, {0x8b, 0x81, 0x14, 0x01, 0x00, 0x00}};
static const BYTE list_append_prologue[] = {0x83, 0xec, 0x1c, 0x80, 0x7c, 0x24, 0x24, 0x00};
static const BYTE lighting_writer_prologue[] = {0x83, 0xec, 0x1c, 0x8b, 0x44, 0x24, 0x20};

typedef BYTE(__attribute__((thiscall)) *RunFrameFn)(BYTE *engine);
typedef BYTE *(__attribute__((thiscall)) *ArenaGetterFn)(BYTE *scene);
typedef void(__attribute__((thiscall)) *ClearFn)(BYTE *object);
typedef void(__attribute__((thiscall)) *AddFn)(BYTE *node, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, DWORD a8, DWORD a9, DWORD a10,
                                               DWORD a11, DWORD a12);
typedef void(__attribute__((thiscall)) *AddLockedFn)(BYTE *node, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, DWORD a8, DWORD a9,
                                                     DWORD a10);
typedef void(__attribute__((thiscall)) *BatchFn)(BYTE *node, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, DWORD a8);
typedef DWORD(__attribute__((thiscall)) *AppendFn)(BYTE *node, const BYTE *item, DWORD parallel);
typedef DWORD(__attribute__((thiscall)) *Call0Fn)(BYTE *object);
typedef DWORD(__attribute__((thiscall)) *Call1Fn)(BYTE *object, DWORD a1);
typedef DWORD(__attribute__((thiscall)) *Call2Fn)(BYTE *object, DWORD a1, DWORD a2);
typedef DWORD(__attribute__((thiscall)) *Call3Fn)(BYTE *object, DWORD a1, DWORD a2, DWORD a3);
typedef DWORD(__attribute__((thiscall)) *Call5Fn)(BYTE *object, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5);
typedef DWORD(__attribute__((thiscall)) *Call4Fn)(BYTE *object, DWORD a1, DWORD a2, DWORD a3, DWORD a4);
typedef float(__attribute__((thiscall)) *FloatFn)(BYTE *object);
typedef DWORD(__attribute__((thiscall)) *Call7Fn)(BYTE *object, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7);
typedef DWORD(__attribute__((thiscall)) *Call9Fn)(BYTE *object, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, DWORD a8, DWORD a9);
typedef DWORD(__attribute__((thiscall)) *Call11Fn)(BYTE *object, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, DWORD a8, DWORD a9,
                                                   DWORD a10, DWORD a11);
typedef BYTE(__attribute__((thiscall)) *TestFn)(BYTE *object);
typedef BYTE *(*ArenaAllocateFn)(size_t size, BYTE *arena);
typedef DWORD(__attribute__((thiscall)) *Call8Fn)(BYTE *object, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, DWORD a8);
typedef void(__attribute__((thiscall)) *UiDrawFn)(BYTE *engine_object, DWORD renderer);
typedef void(__attribute__((thiscall)) *TbbInitializeFn)(void **scheduler_init, int threads);
typedef void(__attribute__((thiscall)) *TbbTerminateFn)(void **scheduler_init);

__declspec(dllexport) volatile LONG pipeline_enabled = 1;
// Keeps the halves apart but draws on main after the update, to tell a copy's fault from the overlap's.
__declspec(dllexport) volatile LONG pipeline_in_turn;
__declspec(dllexport) volatile LONG pipeline_handoffs, pipeline_leaks, pipeline_retakes;

enum {
    LEAK_LISTS,
    LEAK_POSES,
    LEAK_BLOOD,
    LEAK_ARENA,
    LEAK_HEADER,
    LEAK_RIGID,
    LEAK_DYNAMIC,
    LEAK_OUTLINE,
    LEAK_PROJECTILE,
    LEAK_LIGHTING,
    LEAK_IMPOSTERS,
    LEAK_VEGETATION,
    LEAK_INDICATOR,
    LEAK_SPRITES,
    LEAK_TERRAIN,
    LEAK_PARTICLES,
    LEAK_CLOTH,
    LEAK_THREAD,
    LEAK_KINDS
};
__declspec(dllexport) const char *const pipeline_leak_names[LEAK_KINDS + 1] = {"variant lists", "variant poses", "variant blood", "render arena", "variant header", "rigid", "dynamic", "outline",
                                             "projectile", "lighting", "imposters", "vegetation", "markers", "sprites", "terrain", "particles", "cloth", "drawing thread", NULL};

static const S2Api *api;
static ArenaGetterFn original_arena_getter;
static ClearFn original_scene_destructor;
static AddFn original_add;
static AddLockedFn original_add_locked;
static BatchFn original_batch;
static AppendFn original_thunks[3], original_list_appends[LIST_APPENDS];
static Call2Fn original_dynamic_pointer, original_lighting_d;
static Call4Fn original_cloth_add;
static Call3Fn original_rope_add;
static Call1Fn original_cloth_gather, original_rope_gather;
static Call3Fn original_lighting_writers[2], original_tree_append;
static Call1Fn original_pushes[PUSHES];
static Call7Fn original_quad_request;
static void *deferred_originals[DEFERRED_KINDS];
static Call1Fn original_projectile_add, original_projectile_time, original_imposter_reserve, original_imposter_end;
static Call0Fn original_imposter_begin;
static Call7Fn original_imposter_add;
static void *run_frame_trampoline, *present_trampoline;
static void *originals[SLOTS];
static Call4Fn original_cascade_cull, original_caster_cull;
static Call1Fn original_shadow_distance;
static Call0Fn original_lighting_recompute;
static Call1Fn original_effect_submit;

// redirecting: the update half's writes go to the shadows; drawing_copies: the frame being drawn has its copies.
__declspec(dllexport) volatile BOOL redirecting;
static volatile BOOL drawing_copies;
static BYTE *scene, *spare_arena;
static BYTE *volatile render_arena, *volatile update_arena;
static DWORD taken_queue_count, taken_external_count;
static BYTE *taken_externals;
static BYTE *variant, *rigid, *dynamic, *outline, *projectile, *projectile_object, *lighting, *imposters, *vegetation;
static DWORD taken_type_count;
static BYTE *taken_types;
static BYTE *indicator, *sprites, *terrain, *display, *effects, *sea;
// The radar's 16 bytes as the last frame left them.
static BYTE sprites_drawn[16];
// Until the next scene: what it has more of than the tables here hold.
static const char *too_large;
// The object vectors the vector pairs were made from (count, data), to find them changed.
static DWORD taken_objects[5][2];

// movable: its object can come and go, so a frame that links the scene again must not swap it.
typedef struct {
    BYTE *engine_vector, *shadow_vector;
    BOOL movable;
} VectorPair;

static VectorPair vector_pairs[MAX_VECTOR_PAIRS];
static int vector_pair_count;
static BYTE *vector_shadows[VECTOR_KINDS][MAX_VECTOR_PAIRS];
static DWORD vector_shadow_counts[VECTOR_KINDS];
static DWORD terrain_outputs[6];

// The update half's calls on the terrain display and the radar, in order, for the handoff.
typedef struct {
    int kind;
    BYTE *object;
    DWORD a[CALL_ARGUMENTS];
    float point[3];
} DeferredCall;

static DeferredCall *deferred_calls;
static DWORD deferred_count, deferred_capacity;
static SRWLOCK deferred_lock = SRWLOCK_INIT;
// Built once, at the first scene taken, as building them calls the engine.
static BYTE *variant_shadow, *rigid_shadow_lists, *dynamic_shadow, *outline_shadow_list, *projectile_shadow, *lighting_shadow, *imposter_shadow;
static BYTE *external_shadows[MAX_EXTERNALS], *tree_shadows[MAX_EXTERNALS];
static DWORD external_shadow_count, tree_shadow_count;
__declspec(dllexport) volatile LONG pipeline_leaks_by_kind[LEAK_KINDS];
static DWORD imposter_end_time, imposter_copied_slots, imposter_copied_reserved, imposter_drawn_quads;
static BOOL imposter_end_pending;
// Laid out and aligned as the engine's own, whose camera code uses the same offsets.
static BYTE *render_scene, *render_scene_memory, *shadow_view, *shadow_clone, *shadow_clone_memory;
static BYTE *weather_node;
static float weather_wind[2];
static BOOL weather_pending;

// Appends on any update thread read it, so it changes only at a handoff.
typedef struct {
    BYTE *engine_body, *shadow_body;
} ListPair;

static ListPair pairs[MAX_LIST_PAIRS];
static int pair_count;

typedef struct {
    BYTE *keys[LIST_MAP_SIZE], *values[LIST_MAP_SIZE];
} PointerMap;
static PointerMap shadow_map, effect_map;

// The effects nodes copied at this frame's handoff and their copies, mapped from the nodes for the submit.
static BYTE *effect_nodes[MAX_EFFECT_NODES], effect_copies[MAX_EFFECT_NODES][EFFECT_NODE_BYTES];
static DWORD effect_count;
static BOOL effects_copied;

// The copies' memory: chunks kept from frame to frame and filled again from the first at each handoff.
typedef struct CopyChunk {
    struct CopyChunk *next;
    size_t size;
    BYTE pad[8];
} CopyChunk;

static CopyChunk *copy_chunks, *copy_chunk;
__declspec(dllexport) volatile LONG pipeline_copy_chunks;
static size_t copy_used;

// ---- the half a thread is in ----

// Main's half, and that of every thread not marked as only drawing: the engine's task workers run main's tasks.
static volatile BOOL main_draws;

// TlsGetValue would clear the game's last error.
static void *thread_local_value(DWORD slot) {
    if (slot < TEB_SLOT_COUNT) return (void *)__readfsdword(TEB_TLS_SLOTS + slot * 4);
    void **expansion = (void **)__readfsdword(TEB_TLS_EXPANSION);
    return expansion ? expansion[slot - TEB_SLOT_COUNT] : NULL;
}

static BOOL thread_draws(void) {
    return thread_local_value(api->drawing_slot) || main_draws;
}

static BOOL redirect_now(void) {
    return redirecting && !thread_draws();
}

static void count_leak(int kind);

// A drawing thread here runs a task of the update half's, whose writes would reach the frame being drawn.
static void check_update_call(void) {
    if (redirecting && thread_local_value(api->drawing_slot)) count_leak(LEAK_THREAD);
}

// pause waits out the views, for changes to what they draw; drop ends the frame unpresented, for teardowns.
static volatile BOOL in_flight;
static void pause_render(void);
static void drop_frame(void);

static BYTE *redirect(BYTE *object, const BYTE *engine_object, BYTE *shadow_object) {
    return redirect_now() && object == engine_object ? shadow_object : object;
}

static unsigned map_slot(const BYTE *key) {
    return (uint32_t)(uintptr_t)key * 2654435761u >> (32 - LIST_MAP_BITS);
}

static void map_add(PointerMap *map, BYTE *key, BYTE *value) {
    unsigned i = map_slot(key);
    while (map->keys[i]) i = (i + 1) & (LIST_MAP_SIZE - 1);
    map->keys[i] = key;
    map->values[i] = value;
}

static BYTE *map_find(const PointerMap *map, const BYTE *key) {
    for (unsigned i = map_slot(key); map->keys[i]; i = (i + 1) & (LIST_MAP_SIZE - 1))
        if (map->keys[i] == key) return map->values[i];
    return NULL;
}

static BYTE *update_body(BYTE *body) {
    BYTE *shadow = redirect_now() ? map_find(&shadow_map, body) : NULL;
    return shadow ? shadow : body;
}

static void __attribute__((thiscall)) add_hook(BYTE *node, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, DWORD a8, DWORD a9,
                                               DWORD a10, DWORD a11, DWORD a12) {
    check_update_call();
    original_add(redirect(node, variant, variant_shadow), a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
}

static void __attribute__((thiscall)) add_locked_hook(BYTE *node, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, DWORD a8, DWORD a9,
                                                      DWORD a10) {
    check_update_call();
    original_add_locked(redirect(node, variant, variant_shadow), a1, a2, a3, a4, a5, a6, a7, a8, a9, a10);
}

static void __attribute__((thiscall)) batch_hook(BYTE *node, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, DWORD a8) {
    check_update_call();
    original_batch(redirect(node, variant, variant_shadow), a1, a2, a3, a4, a5, a6, a7, a8);
}

// The emission appends through the variant object's node, not the add's this.
static DWORD __attribute__((thiscall)) thunk_a_hook(BYTE *node, const BYTE *item, DWORD parallel) {
    return original_thunks[0](redirect(node, variant, variant_shadow), item, parallel);
}

static DWORD __attribute__((thiscall)) thunk_b_hook(BYTE *node, const BYTE *item, DWORD parallel) {
    return original_thunks[1](redirect(node, variant, variant_shadow), item, parallel);
}

static DWORD __attribute__((thiscall)) thunk_c_hook(BYTE *node, const BYTE *item, DWORD parallel) {
    return original_thunks[2](redirect(node, variant, variant_shadow), item, parallel);
}

#define LIST_APPEND_HOOK(n)                                                                                                    \
    static DWORD __attribute__((thiscall)) list_append_hook_##n(BYTE *body, const BYTE *item, DWORD parallel) {               \
        return original_list_appends[n](update_body(body), item, parallel);                                                     \
    }
LIST_APPEND_HOOK(0)
LIST_APPEND_HOOK(1)
LIST_APPEND_HOOK(2)
LIST_APPEND_HOOK(3)
LIST_APPEND_HOOK(4)
LIST_APPEND_HOOK(5)
LIST_APPEND_HOOK(6)
LIST_APPEND_HOOK(7)
LIST_APPEND_HOOK(8)
static void *const list_append_hooks[LIST_APPENDS] = {(void *)list_append_hook_0, (void *)list_append_hook_1, (void *)list_append_hook_2,
                                                      (void *)list_append_hook_3, (void *)list_append_hook_4, (void *)list_append_hook_5,
                                                      (void *)list_append_hook_6, (void *)list_append_hook_7, (void *)list_append_hook_8};

static DWORD __attribute__((thiscall)) dynamic_pointer_hook(BYTE *node, DWORD pointer, DWORD count) {
    return original_dynamic_pointer(redirect(node, dynamic, dynamic_shadow), pointer, count);
}

static const BYTE *copy_vertices(const BYTE *vertices, DWORD bytes) {
    return memcpy(((ArenaAllocateFn)(api->engine + ARENA_ALLOCATE_RVA))(bytes, update_arena), vertices, bytes);
}

// The gather copies as many vertices as the mesh's item registered, which is the count the add gets.
static DWORD __attribute__((thiscall)) cloth_add_hook(BYTE *node, DWORD index, const BYTE *vertices, DWORD count, DWORD pair) {
    if (redirect_now() && node == dynamic) vertices = copy_vertices(vertices, count * CLOTH_VERTEX_BYTES);
    return original_cloth_add(node, index, (DWORD)(uintptr_t)vertices, count, pair);
}

// From the soldier tasks too, for which the engine has threaded the arena.
static DWORD __attribute__((thiscall)) rope_add_hook(BYTE *node, const BYTE *vertices, DWORD count, DWORD pair) {
    if (redirect_now() && node == dynamic) vertices = copy_vertices(vertices, count * ROPE_VERTEX_BYTES);
    return original_rope_add(node, (DWORD)(uintptr_t)vertices, count, pair);
}

static DWORD __attribute__((thiscall)) projectile_add_hook(BYTE *object, DWORD record) {
    return original_projectile_add(redirect(object, projectile_object, projectile_shadow + PROJECTILE_OBJECT), record);
}

static DWORD __attribute__((thiscall)) projectile_time_hook(BYTE *node, DWORD time) {
    return original_projectile_time(redirect(node, projectile, projectile_shadow), time);
}

// The sun light that the frame's drawing appends stays in the engine's node.
static DWORD __attribute__((thiscall)) lighting_d_hook(BYTE *node, DWORD a1, DWORD a2) {
    return original_lighting_d(redirect(node, lighting, lighting_shadow), a1, a2);
}

static DWORD __attribute__((thiscall)) lighting_writer_hook_0(BYTE *node, DWORD a1, DWORD a2, DWORD a3) {
    return original_lighting_writers[0](redirect(node, lighting, lighting_shadow), a1, a2, a3);
}

static DWORD __attribute__((thiscall)) lighting_writer_hook_1(BYTE *node, DWORD a1, DWORD a2, DWORD a3) {
    return original_lighting_writers[1](redirect(node, lighting, lighting_shadow), a1, a2, a3);
}
static void *const lighting_writer_hooks[2] = {(void *)lighting_writer_hook_0, (void *)lighting_writer_hook_1};

// A tree type's instances, from the vegetation tasks (each under the type's lock when the engine asks for it).
static DWORD __attribute__((thiscall)) tree_append_hook(BYTE *type, DWORD instance, DWORD position, DWORD lock) {
    check_update_call();
    return original_tree_append(update_body(type), instance, position, lock);
}

#define PUSH_HOOK(n)                                                                                                           \
    static DWORD __attribute__((thiscall)) push_hook_##n(BYTE *vector, DWORD element) {                                         \
        return original_pushes[n](update_body(vector), element);                                                                \
    }
PUSH_HOOK(0)
PUSH_HOOK(1)
PUSH_HOOK(2)
PUSH_HOOK(3)
PUSH_HOOK(4)
static void *const push_hooks[PUSHES] = {(void *)push_hook_0, (void *)push_hook_1, (void *)push_hook_2, (void *)push_hook_3, (void *)push_hook_4};

// It pushes straight into this+0x168..+0x173 (the quads queue) and touches nothing else of the display.
static DWORD __attribute__((thiscall)) quad_request_hook(BYTE *asked, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7) {
    BYTE *queue = update_body(asked + DISPLAY_QUADS);
    return original_quad_request(queue - DISPLAY_QUADS, a1, a2, a3, a4, a5, a6, a7);
}

static BOOL defer_call(int kind, BYTE *object, const BYTE *owner, const DWORD *a, const float *point) {
    if (!redirect_now() || object != owner) return FALSE;
    AcquireSRWLockExclusive(&deferred_lock);
    if (deferred_count == deferred_capacity) {
        deferred_capacity = deferred_capacity ? 2 * deferred_capacity : 256;
        deferred_calls = realloc(deferred_calls, deferred_capacity * sizeof *deferred_calls);
    }
    DeferredCall *call = &deferred_calls[deferred_count++];
    call->kind = kind, call->object = object;
    memcpy(call->a, a, sizeof call->a);
    if (point) memcpy(call->point, point, sizeof call->point);
    ReleaseSRWLockExclusive(&deferred_lock);
    return TRUE;
}

static DWORD __attribute__((thiscall)) tile_list_hook(BYTE *node, DWORD a1, DWORD a2) {
    DWORD a[CALL_ARGUMENTS] = {a1, a2};
    return defer_call(CALL_TILE_LIST, node, terrain, a, NULL) ? 0 : ((Call2Fn)deferred_originals[CALL_TILE_LIST])(node, a1, a2);
}

static DWORD __attribute__((thiscall)) flag_hook(BYTE *node, DWORD a1) {
    DWORD a[CALL_ARGUMENTS] = {a1};
    return defer_call(CALL_FLAG, node, terrain, a, NULL) ? 0 : ((Call1Fn)deferred_originals[CALL_FLAG])(node, a1);
}

static DWORD __attribute__((thiscall)) tile_flag_hook(BYTE *node, DWORD a1, DWORD a2) {
    DWORD a[CALL_ARGUMENTS] = {a1, a2};
    return defer_call(CALL_TILE_FLAG, node, terrain, a, NULL) ? 0 : ((Call2Fn)deferred_originals[CALL_TILE_FLAG])(node, a1, a2);
}

static DWORD __attribute__((thiscall)) tile_rect_hook(BYTE *node, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5) {
    DWORD a[CALL_ARGUMENTS] = {a1, a2, a3, a4, a5};
    if (defer_call(CALL_TILE_RECT, node, terrain, a, NULL)) return 0;
    return ((Call5Fn)deferred_originals[CALL_TILE_RECT])(node, a1, a2, a3, a4, a5);
}

// Its second argument points at a float3 on the caller's stack: the values are kept.
static DWORD __attribute__((thiscall)) tile_point_hook(BYTE *node, DWORD a1, const float *point) {
    DWORD a[CALL_ARGUMENTS] = {a1};
    return defer_call(CALL_TILE_POINT, node, terrain, a, point) ? 0 : ((Call2Fn)deferred_originals[CALL_TILE_POINT])(node, a1, (DWORD)(uintptr_t)point);
}

static DWORD __attribute__((thiscall)) cull_hook(BYTE *node) {
    DWORD a[CALL_ARGUMENTS] = {0};
    return defer_call(CALL_CULL, node, terrain, a, NULL) ? 0 : ((Call0Fn)deferred_originals[CALL_CULL])(node);
}

static DWORD __attribute__((thiscall)) sprite_active_hook(BYTE *node) {
    DWORD a[CALL_ARGUMENTS] = {0};
    return defer_call(CALL_SPRITE_ACTIVE, node, sprites, a, NULL) ? 0 : ((Call0Fn)deferred_originals[CALL_SPRITE_ACTIVE])(node);
}

static DWORD __attribute__((thiscall)) sprite_count_hook(BYTE *node) {
    DWORD a[CALL_ARGUMENTS] = {0};
    return defer_call(CALL_SPRITE_COUNT, node, sprites, a, NULL) ? 0 : ((Call0Fn)deferred_originals[CALL_SPRITE_COUNT])(node);
}

static DWORD __attribute__((thiscall)) saturation_hook(BYTE *s, DWORD value) {
    DWORD a[CALL_ARGUMENTS] = {value};
    return defer_call(CALL_SATURATION, s, scene, a, NULL) ? 0 : ((Call1Fn)deferred_originals[CALL_SATURATION])(s, value);
}

static void *const deferred_hooks[DEFERRED_KINDS] = {(void *)tile_list_hook, (void *)flag_hook,       (void *)tile_flag_hook,   (void *)tile_rect_hook,
                                                     (void *)tile_point_hook, (void *)cull_hook, (void *)sprite_active_hook, (void *)sprite_count_hook,
                                                     (void *)saturation_hook};

// From the battle's tasks too: the ring recycles decals the render walks. Nobody reads its result.
static Call7Fn original_decal_ring;
static DWORD __attribute__((thiscall)) decal_ring_hook(BYTE *ring, DWORD a1, const float *position, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7) {
    DWORD a[CALL_ARGUMENTS] = {a1, 0, a3, a4, a5, a6, a7};
    float kept[3] = {position[0], position[1]};
    check_update_call();
    return defer_call(CALL_DECAL, ring, ring, a, kept) ? 0 : original_decal_ring(ring, a1, (DWORD)(uintptr_t)position, a3, a4, a5, a6, a7);
}

// The ring's owner, the battle's terrain display.
static Call0Fn original_terrain_display_destructor;
static DWORD __attribute__((thiscall)) terrain_display_destructor_hook(BYTE *destroyed) {
    drop_frame();
    DWORD kept = 0;
    for (DWORD i = 0; i < deferred_count; i++)
        if (deferred_calls[i].object != destroyed) deferred_calls[kept++] = deferred_calls[i];
    deferred_count = kept;
    return original_terrain_display_destructor(destroyed);
}

static void replay_calls(void) {
    for (DWORD i = 0; i < deferred_count; i++) {
        DeferredCall *call = &deferred_calls[i];
        void *original = call->kind == CALL_DECAL ? NULL : deferred_originals[call->kind];
        DWORD *a = call->a;
        switch (call->kind) {
        case CALL_DECAL: original_decal_ring(call->object, a[0], (DWORD)(uintptr_t)call->point, a[2], a[3], a[4], a[5], a[6]); break;
        case CALL_TILE_LIST:
        case CALL_TILE_FLAG: ((Call2Fn)original)(call->object, a[0], a[1]); break;
        case CALL_SATURATION:
        case CALL_FLAG: ((Call1Fn)original)(call->object, a[0]); break;
        case CALL_TILE_RECT: ((Call5Fn)original)(call->object, a[0], a[1], a[2], a[3], a[4]); break;
        case CALL_TILE_POINT: ((Call2Fn)original)(call->object, a[0], (DWORD)(uintptr_t)call->point); break;
        default: ((Call0Fn)original)(call->object);
        }
    }
    deferred_count = 0;
}

// The adds write nothing on the node itself, so a copy on the caller's stack serves.
static BYTE *sprites_for_update(BYTE *node, BYTE *copy) {
    if (!redirect_now() || node != sprites) return node;
    memcpy(copy, node, SPRITES_BYTES);
    memcpy(copy + SPRITES_DRAWN, sprites_drawn, sizeof sprites_drawn);
    return copy;
}

static DWORD __attribute__((thiscall)) sprite_add_a_hook(BYTE *node, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, DWORD a8,
                                                         DWORD a9) {
    BYTE copy[SPRITES_BYTES];
    return ((Call9Fn)originals[SLOT_SPRITE_ADD_A])(sprites_for_update(node, copy), a1, a2, a3, a4, a5, a6, a7, a8, a9);
}

static DWORD __attribute__((thiscall)) sprite_add_b_hook(BYTE *node, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, DWORD a8,
                                                         DWORD a9, DWORD a10, DWORD a11) {
    BYTE copy[SPRITES_BYTES];
    return ((Call11Fn)originals[SLOT_SPRITE_ADD_B])(sprites_for_update(node, copy), a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11);
}

// The render's record ends with the same reset (a tail jump here), on the engine's manager.
static DWORD __attribute__((thiscall)) imposter_begin_hook(BYTE *manager) {
    return original_imposter_begin(redirect(manager, imposters, imposter_shadow));
}

static DWORD __attribute__((thiscall)) imposter_reserve_hook(BYTE *manager, DWORD count) {
    check_update_call();
    return original_imposter_reserve(redirect(manager, imposters, imposter_shadow), count);
}

static DWORD __attribute__((thiscall)) imposter_add_hook(BYTE *manager, DWORD slot, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7) {
    check_update_call();
    return original_imposter_add(redirect(manager, imposters, imposter_shadow), slot, a2, a3, a4, a5, a6, a7);
}

// It moves the atlases' quad counts into their meshes, which the render half draws: at the handoff instead.
static DWORD __attribute__((thiscall)) imposter_end_hook(BYTE *manager, DWORD time) {
    if (!redirect_now() || manager != imposters) return original_imposter_end(manager, time);
    imposter_end_time = time;
    imposter_end_pending = TRUE;
    return 0;
}

static BOOL render_copy(const BYTE *asked) {
    return drawing_copies && asked == scene && thread_draws();
}

static BYTE *__attribute__((thiscall)) camera_getter(BYTE *asked) {
    return render_copy(asked) ? render_scene + SCENE_CAMERA : (BYTE *)((Call0Fn)originals[SLOT_CAMERA])(asked);
}

static BYTE *__attribute__((thiscall)) frustum_getter(BYTE *asked) {
    return render_copy(asked) ? render_scene + SCENE_FRUSTUM : (BYTE *)((Call0Fn)originals[SLOT_FRUSTUM])(asked);
}

static DWORD __attribute__((thiscall)) times_getter(BYTE *asked, DWORD time, DWORD delta) {
    return ((Call2Fn)originals[SLOT_TIMES])(render_copy(asked) ? render_scene : asked, time, delta);
}

static float __attribute__((thiscall)) time_getter(BYTE *asked) {
    return ((FloatFn)originals[SLOT_TIME])(render_copy(asked) ? render_scene : asked);
}

static float __attribute__((thiscall)) delta_getter(BYTE *asked) {
    return ((FloatFn)originals[SLOT_DELTA])(render_copy(asked) ? render_scene : asked);
}

// Both read only the override's rectangle and flag from this (else the device's viewport).
static DWORD __attribute__((thiscall)) viewport_getter(BYTE *asked, DWORD rect) {
    return ((Call1Fn)originals[SLOT_VIEWPORT])(render_copy(asked) ? render_scene : asked, rect);
}

static DWORD __attribute__((thiscall)) viewport_getter_2(BYTE *asked, DWORD rect) {
    return ((Call1Fn)originals[SLOT_VIEWPORT_2])(render_copy(asked) ? render_scene : asked, rect);
}

static BYTE *update_view(BYTE *view) {
    return redirect(view, shadow_view, shadow_clone);
}

// The view's settings (the cascade count among them) as they are now: an options change can come during the update half.
static DWORD __attribute__((thiscall)) cascades_hook(BYTE *view) {
    BYTE *computing = update_view(view);
    if (computing != view) {
        memcpy(computing, view, SHADOW_SPLITS);
        memcpy(computing + SHADOW_SPLITS_END, view + SHADOW_SPLITS_END, SHADOW_CASCADES - SHADOW_SPLITS_END);
        memcpy(computing + SHADOW_CASCADES_END, view + SHADOW_CASCADES_END, SHADOW_VIEW_BYTES - SHADOW_CASCADES_END);
    }
    return ((Call0Fn)originals[SLOT_CASCADES])(computing);
}

static DWORD __attribute__((thiscall)) test_a_hook(BYTE *view, DWORD a1, DWORD a2) {
    return ((Call2Fn)originals[SLOT_TEST_A])(update_view(view), a1, a2);
}

static DWORD __attribute__((thiscall)) test_b_hook(BYTE *view, DWORD a1, DWORD a2) {
    return ((Call2Fn)originals[SLOT_TEST_B])(update_view(view), a1, a2);
}

static DWORD __attribute__((thiscall)) test_c_hook(BYTE *view, DWORD a1, DWORD a2) {
    return ((Call2Fn)originals[SLOT_TEST_C])(update_view(view), a1, a2);
}

static DWORD __attribute__((thiscall)) cascade_cull_hook(BYTE *view, DWORD a1, DWORD a2, DWORD a3, DWORD a4) {
    return original_cascade_cull(update_view(view), a1, a2, a3, a4);
}

// The shadow casters' cull (SCENE vtbl+0x78), from the battle displays' tasks.
static DWORD __attribute__((thiscall)) caster_cull_hook(BYTE *view, DWORD a1, DWORD a2, DWORD a3, DWORD a4) {
    return original_caster_cull(update_view(view), a1, a2, a3, a4);
}

static DWORD __attribute__((thiscall)) shadow_distance_hook(BYTE *view, DWORD distance) {
    return original_shadow_distance(update_view(view), distance);
}

// Kept for the handoff: it writes the node, the wind values (not atomically) and the lighting the render half reads.
static DWORD __attribute__((thiscall)) weather_hook(BYTE *node, const float *wind) {
    if (!redirect_now()) return ((Call1Fn)originals[SLOT_WEATHER])(node, (DWORD)(uintptr_t)wind);
    weather_node = node;
    weather_wind[0] = wind[0], weather_wind[1] = wind[1];
    weather_pending = TRUE;
    return 0;
}

// Stays dirty until the handoff when asked for during the update half, as the cascade setup does.
static DWORD __attribute__((thiscall)) lighting_recompute_hook(BYTE *environment) {
    if (redirect_now() && scene && environment == scene + SCENE_LIGHTING) return 0;
    return original_lighting_recompute(environment);
}

// A scene this module hasn't taken over (a load made a new one) keeps its own arena until the next handoff.
static BYTE *__attribute__((thiscall)) arena_getter(BYTE *asked) {
    if (asked != scene) return original_arena_getter(asked);
    return redirect_now() ? update_arena : render_arena;
}

// ---- what waits for the drawing or ends it ----

// Whether the last frame drew a battle's scene, which still stands.
static volatile BOOL battle_drawn;

#define GUARDED_0(name, guard)                                                                                                 \
    static Call0Fn original_##name;                                                                                            \
    static DWORD __attribute__((thiscall)) name##_hook(BYTE *self) {                                                           \
        guard();                                                                                                               \
        return original_##name(self);                                                                                          \
    }
#define GUARDED_1(name, guard)                                                                                                 \
    static Call1Fn original_##name;                                                                                            \
    static DWORD __attribute__((thiscall)) name##_hook(BYTE *self, DWORD a1) {                                                 \
        guard();                                                                                                               \
        return original_##name(self, a1);                                                                                      \
    }
#define GUARDED_2(name, guard)                                                                                                 \
    static Call2Fn original_##name;                                                                                            \
    static DWORD __attribute__((thiscall)) name##_hook(BYTE *self, DWORD a1, DWORD a2) {                                       \
        guard();                                                                                                               \
        return original_##name(self, a1, a2);                                                                                  \
    }
#define GUARDED_3(name, guard)                                                                                                 \
    static Call3Fn original_##name;                                                                                            \
    static DWORD __attribute__((thiscall)) name##_hook(BYTE *self, DWORD a1, DWORD a2, DWORD a3) {                             \
        guard();                                                                                                               \
        return original_##name(self, a1, a2, a3);                                                                              \
    }
#define GUARDED_4(name, guard)                                                                                                 \
    static Call4Fn original_##name;                                                                                            \
    static DWORD __attribute__((thiscall)) name##_hook(BYTE *self, DWORD a1, DWORD a2, DWORD a3, DWORD a4) {                   \
        guard();                                                                                                               \
        return original_##name(self, a1, a2, a3, a4);                                                                          \
    }
#define GUARDED_5(name, guard)                                                                                                 \
    static Call5Fn original_##name;                                                                                            \
    static DWORD __attribute__((thiscall)) name##_hook(BYTE *self, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5) {         \
        guard();                                                                                                               \
        return original_##name(self, a1, a2, a3, a4, a5);                                                                      \
    }
#define GUARDED_7(name, guard)                                                                                                 \
    static Call7Fn original_##name;                                                                                            \
    static DWORD __attribute__((thiscall)) name##_hook(BYTE *self, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7) { \
        guard();                                                                                                               \
        return original_##name(self, a1, a2, a3, a4, a5, a6, a7);                                                              \
    }
#define GUARDED_8(name, guard)                                                                                                 \
    static Call8Fn original_##name;                                                                                            \
    static DWORD __attribute__((thiscall)) name##_hook(BYTE *self, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, \
                                                       DWORD a8) {                                                             \
        guard();                                                                                                               \
        return original_##name(self, a1, a2, a3, a4, a5, a6, a7, a8);                                                          \
    }
GUARDED_1(queue_node, drop_frame)
GUARDED_1(add_view, drop_frame)
GUARDED_0(scene_unload, drop_frame)
GUARDED_0(wm_size, drop_frame)
// Every size change calls it first.
GUARDED_1(set_fullscreen, drop_frame)
GUARDED_1(options_apply, drop_frame)
GUARDED_0(device_create, drop_frame)
// Before the handler switches or at the game's exit: the battle's displays go before its scene.
GUARDED_0(delete_views, drop_frame)
// An effects node's meshes made again: its copy would draw the freed ones.
GUARDED_0(effect_meshes, drop_frame)
// The loading screen draws and presents on main, from inside loads and the options' rebuild.
GUARDED_0(loading_draw, drop_frame)
GUARDED_2(add_item, pause_render)
GUARDED_1(remove_effect, pause_render)
GUARDED_2(imposter_generate, pause_render)
GUARDED_1(stream_in, pause_render)
// An add can move their tables while the render half indexes them.
GUARDED_3(register_texture, pause_render)
GUARDED_2(lod_add, pause_render)
GUARDED_8(decal_add, pause_render)
GUARDED_5(tile_view_add, pause_render)
// The device context is the render half's while it draws.
GUARDED_7(texture_map, pause_render)
GUARDED_4(movie_draw, pause_render)

// The app's handler switch: a battle's load or exit, whose teardown and loading screen aren't the battle's.
static Call0Fn original_open_handler;
static DWORD __attribute__((thiscall)) open_handler_hook(BYTE *self) {
    drop_frame();
    battle_drawn = FALSE;
    return original_open_handler(self);
}

// A node's registration of a model's object, in the vector the adds and records index.
static Call3Fn original_register_object;
static DWORD __attribute__((thiscall)) register_object_hook(BYTE *node, DWORD index, DWORD key, DWORD object) {
    pause_render();
    DWORD result = original_register_object(node, index, key, object);
    // The vector may have moved: the shadow's adds index it too.
    if (redirecting && node == variant) pipeline_variant_shadow_refresh(variant_shadow, variant);
    return result;
}

// ---- the scene, its nodes and their shadows ----

// A load or the exit destroys the scene with its nodes; the shadows' frame goes with them, unswapped.
static void __attribute__((thiscall)) scene_destructor_hook(BYTE *destroyed) {
    if (destroyed == scene) {
        drop_frame();
        redirecting = FALSE;
        battle_drawn = FALSE;
        scene = NULL;
        variant = rigid = dynamic = outline = projectile = projectile_object = lighting = imposters = vegetation = shadow_view = NULL;
        indicator = sprites = terrain = display = effects = sea = NULL;
        imposter_end_pending = weather_pending = effects_copied = FALSE;
        deferred_count = 0;
    }
    original_scene_destructor(destroyed);
}

static BOOL in_battle(void) {
    BYTE *app = *(BYTE **)(api->engine + APP_RVA);
    BYTE *handler = (*(BYTE ***)(app + APP_HANDLERS))[*(LONG *)(app + APP_HANDLER_COUNT) - 1];
    BYTE *vtable = handler ? *(BYTE **)handler : NULL;
    return vtable == api->engine + battle_handler_vtables[0] || vtable == api->engine + battle_handler_vtables[1];
}

static BYTE *find_node(BYTE *s, DWORD vtable_rva) {
    BYTE **queues = *(BYTE ***)(s + SCENE_QUEUES);
    for (DWORD i = 0; i < *(DWORD *)(s + SCENE_QUEUE_COUNT); i++)
        if (queues[i] && *(BYTE **)queues[i] == api->engine + vtable_rva) return queues[i];
    return NULL;
}

// The render half's clear leaves a list (and the poses, which share the layout) empty with no merge pending.
static BOOL list_empty(const BYTE *body) {
    if (*(DWORD *)(body + LIST_COUNT) || body[LIST_MERGE_FLAG]) return FALSE;
    const DWORD *sublists = *(DWORD **)(body + LIST_SUBLISTS);
    for (DWORD t = 0; t < *(DWORD *)(body + LIST_SUBLIST_COUNT); t++)
        if (sublists[3 * t + 1]) return FALSE;
    return TRUE;
}

static int variant_leak(const BYTE *node) {
    for (int i = 0; i < 3; i++)
        if (!list_empty(node + variant_list_objects[i] + LIST_BODY)) return LEAK_LISTS;
    if (!list_empty(node + VARIANT_POSES)) return LEAK_POSES;
    if (*(DWORD *)(node + VARIANT_BLOOD + LIST_COUNT)) return LEAK_BLOOD;
    return -1;
}

static BOOL arena_leak(const BYTE *arena) {
    const BYTE *first = *(BYTE **)arena;
    if (*(BYTE **)(arena + ARENA_CURRENT) != first || (first && *(DWORD *)(first + ARENA_BLOCK_USED))) return TRUE;
    BYTE **slabs = *(BYTE ***)(arena + ARENA_SLABS);
    for (DWORD i = 0; i < *(DWORD *)(arena + ARENA_SLAB_COUNT); i++)
        if (slabs[i]) return TRUE;
    return FALSE;
}

// Also from the threads executing the render's passes.
static void count_leak(int kind) {
    InterlockedIncrement(&pipeline_leaks);
    if (InterlockedIncrement(&pipeline_leaks_by_kind[kind]) == 1) api->log_line("pipeline: %s: shared by the frame being drawn and the next one, which may flicker", pipeline_leak_names[kind]);
}

static BOOL arena_holds(const BYTE *arena, const BYTE *address) {
    for (const BYTE *block = *(BYTE **)arena; block; block = *(BYTE **)(block + ARENA_BLOCK_NEXT))
        if (address >= block && address < block + ARENA_BLOCK_NEXT) return TRUE;
    return FALSE;
}

// A cloth the render half draws from anything but the update half's copy. Unseen while another fix's gather holds the slot.
static DWORD __attribute__((thiscall)) cloth_gather_hook(BYTE *mesh, DWORD mapped) {
    if (drawing_copies && !arena_holds(render_arena, *(BYTE **)(mesh + CLOTH_MESH_VERTICES))) count_leak(LEAK_CLOTH);
    return original_cloth_gather(mesh, mapped);
}

// Checked after the engine's gather, which merges the list first.
static DWORD __attribute__((thiscall)) rope_gather_hook(BYTE *mesh, DWORD mapped) {
    DWORD result = original_rope_gather(mesh, mapped);
    const BYTE *item = *(BYTE **)(*(BYTE **)(mesh + ROPE_MESH_LIST) + ROPE_LIST_ITEMS) + ROPE_ITEM_BYTES * *(DWORD *)(mesh + ROPE_MESH_ITEM);
    if (drawing_copies && !arena_holds(render_arena, *(BYTE **)(item + ROPE_ITEM_VERTICES))) count_leak(LEAK_CLOTH);
    return result;
}

static BYTE *construct_list(BYTE *list) {
    ((PipelineListConstructorFn)(api->engine + LIST_CONSTRUCTOR_RVA))(list);
    return list;
}

static void build_shadows(void) {
    variant_shadow = calloc(1, VARIANT_NODE_BYTES);
    pipeline_variant_shadow_init(api->engine, variant_shadow);
    rigid_shadow_lists = calloc(6, LIST_BYTES);
    for (int i = 0; i < 6; i++) construct_list(rigid_shadow_lists + i * LIST_BYTES);
    dynamic_shadow = calloc(1, DYNAMIC_BYTES);
    for (int i = 0; i < 5; i++) construct_list(dynamic_shadow + dynamic_lists[i]);
    outline_shadow_list = construct_list(calloc(1, LIST_BYTES));
    projectile_shadow = calloc(1, PROJECTILE_BYTES);
    lighting_shadow = calloc(1, LIGHTING_BYTES);
    imposter_shadow = VirtualAlloc(NULL, IMPOSTER_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}

static void add_pair(BYTE *engine_list, BYTE *shadow_list) {
    ((ClearFn)(api->engine + LIST_RESET_RVA))(shadow_list + LIST_BODY);
    pairs[pair_count++] = (ListPair){engine_list + LIST_BODY, shadow_list + LIST_BODY};
    map_add(&shadow_map, engine_list + LIST_BODY, shadow_list + LIST_BODY);
}

// A shadow tree type holds only what the append writes: the instance vector and the lock it takes.
static BYTE *new_tree_shadow(void) {
    BYTE *type = calloc(1, TREE_TYPE_BYTES);
    InitializeCriticalSectionAndSpinCount((CRITICAL_SECTION *)(type + TREE_LOCK), ENGINE_LOCK_SPIN);
    return type;
}

typedef void (*LineDestroyFn)(BYTE *line);

static BOOL room_for_pair(void) {
    if (vector_pair_count < MAX_VECTOR_PAIRS) return TRUE;
    too_large = "more markers and trees than there are copies for";
    return FALSE;
}

static void add_vector_pair(BYTE *engine_vector, BYTE *shadow_vector, BOOL movable) {
    vector_pairs[vector_pair_count++] = (VectorPair){engine_vector, shadow_vector, movable};
}

// A line owns its path and points, which the render's drain would have freed. FALSE once the pairs are full.
static BOOL pair_vector(BYTE *engine_vector, int kind, BOOL movable, DWORD *used) {
    if (!room_for_pair()) return FALSE;
    if (used[kind] == vector_shadow_counts[kind]) vector_shadows[kind][vector_shadow_counts[kind]++] = calloc(1, 12);
    BYTE *shadow = vector_shadows[kind][used[kind]++];
    if (kind == VECTOR_LINES)
        for (DWORD i = 0; i < *(DWORD *)(shadow + 4); i++) ((LineDestroyFn)(api->engine + LINE_DESTROY_RVA))(*(BYTE **)(shadow + 8) + i * LINE_BYTES);
    *(DWORD *)(shadow + 4) = 0;
    add_vector_pair(engine_vector, shadow, movable);
    map_add(&shadow_map, engine_vector, shadow);
    return TRUE;
}

// The markers' three (count, data), then the radar's two.
static void object_vectors(DWORD out[5][2]) {
    memset(out, 0, 5 * sizeof *out);
    for (int i = 0; indicator && i < 3; i++) memcpy(out[i], indicator + indicator_objects[i][0], 8);
    for (int i = 0; sprites && i < 2; i++) memcpy(out[3 + i], sprites + sprite_objects[i], 8);
}

// One shadow per object, kept by kind: each kind has its own element type.
static void pair_vectors(void) {
    DWORD used[VECTOR_KINDS] = {0};
    vector_pair_count = 0;
    object_vectors(taken_objects);
    BOOL room = TRUE;
    for (int v = 0; v < 5; v++) {
        int kind = v < 3 ? (int)indicator_objects[v][2] : VECTOR_SPRITES;
        DWORD offset = v < 3 ? indicator_objects[v][1] : SPRITE_VECTOR;
        BYTE **objects = (BYTE **)(uintptr_t)taken_objects[v][1];
        for (DWORD i = 0; i < taken_objects[v][0] && room; i++) room = pair_vector(objects[i] + offset, kind, TRUE, used);
    }
    if (display && room) {
        pair_vector(display + DISPLAY_REGIONS, VECTOR_REGIONS, FALSE, used);
        pair_vector(display + DISPLAY_LINES, VECTOR_LINES, FALSE, used);
        pair_vector(display + DISPLAY_QUADS, VECTOR_TERRAIN_QUADS, FALSE, used);
    }
}

// The external lists all hold one item type, so their shadows are reused in any order.
static void pair_lists(void) {
    pair_count = 0;
    memset(&shadow_map, 0, sizeof shadow_map);
    if (rigid) {
        for (int i = 0; i < 6; i++) add_pair(rigid + rigid_lists[i], rigid_shadow_lists + i * LIST_BYTES);
        BYTE **externals = *(BYTE ***)(rigid + RIGID_EXTERNALS);
        for (DWORD i = 0; i < taken_external_count; i++) {
            if (i == external_shadow_count) external_shadows[external_shadow_count++] = construct_list(calloc(1, LIST_BYTES));
            add_pair(externals[i] - EXTERNAL_INTERFACE, external_shadows[i]);
        }
    }
    if (dynamic)
        for (int i = 0; i < 5; i++) add_pair(dynamic + dynamic_lists[i], dynamic_shadow + dynamic_lists[i]);
    if (outline) add_pair(outline + OUTLINE_LIST, outline_shadow_list);
    pair_vectors();
    BYTE **types = vegetation ? *(BYTE ***)(vegetation + VEGETATION_TYPES) : NULL;
    for (DWORD i = 0; i < taken_type_count && room_for_pair(); i++) {
        if (i == tree_shadow_count) tree_shadows[tree_shadow_count++] = new_tree_shadow();
        *(DWORD *)(tree_shadows[i] + TREE_INSTANCES + 4) = 0;
        add_vector_pair(types[i] + TREE_INSTANCES, tree_shadows[i] + TREE_INSTANCES, TRUE);
        map_add(&shadow_map, types[i], tree_shadows[i]);
    }
}

// At every handoff: an update half that sets no projectile time then hands the engine's back unchanged.
static void refresh_shadows(void) {
    if (shadow_view) memcpy(shadow_clone, shadow_view, SHADOW_VIEW_BYTES);
    if (variant) pipeline_variant_shadow_refresh(variant_shadow, variant);
    if (projectile) *(float *)(projectile_shadow + PROJECTILE_TIME) = *(float *)(projectile + PROJECTILE_TIME);
    if (imposters) memcpy(imposter_shadow, imposters, IMPOSTER_HEADER);
}

// The markers', sprites' and tree types' objects, which can come and go.
static BOOL objects_moved(void) {
    DWORD objects[5][2];
    object_vectors(objects);
    if (memcmp(objects, taken_objects, sizeof objects)) return TRUE;
    return vegetation && (*(DWORD *)(vegetation + VEGETATION_TYPE_COUNT) != taken_type_count || *(BYTE **)(vegetation + VEGETATION_TYPES) != taken_types);
}

static BOOL links_changed(BYTE *s) {
    if (*(DWORD *)(s + SCENE_QUEUE_COUNT) != taken_queue_count || *(BYTE **)(s + SCENE_SHADOW_VIEW) != shadow_view || objects_moved()) return TRUE;
    if (terrain && *(BYTE **)(terrain + TERRAIN_DISPLAY) != display) return TRUE;
    return rigid && (*(DWORD *)(rigid + RIGID_EXTERNAL_COUNT) != taken_external_count || *(BYTE **)(rigid + RIGID_EXTERNALS) != taken_externals);
}

// A copy laid out at base's alignment (memory has 16 bytes to spare): its +offset is 16-byte aligned where base's is.
static BYTE *aligned_like(BYTE *memory, const BYTE *base) {
    return memory + (((uintptr_t)base - (uintptr_t)memory) & 15);
}

// An update half writes a list it doesn't know straight into the engine's, so that frame stays whole.
static void link_scene(BYTE *s) {
    taken_queue_count = *(DWORD *)(s + SCENE_QUEUE_COUNT);
    render_scene = aligned_like(render_scene_memory, s);
    shadow_view = *(BYTE **)(s + SCENE_SHADOW_VIEW);
    shadow_clone = shadow_view ? aligned_like(shadow_clone_memory, shadow_view) : NULL;
    variant = find_node(s, VARIANT_VTABLE_RVA);
    rigid = find_node(s, RIGID_VTABLE_RVA);
    dynamic = find_node(s, DYNAMIC_VTABLE_RVA);
    outline = find_node(s, OUTLINE_VTABLE_RVA);
    projectile = find_node(s, PROJECTILE_VTABLE_RVA);
    projectile_object = projectile ? projectile + PROJECTILE_OBJECT : NULL;
    lighting = find_node(s, LIGHTING_VTABLE_RVA);
    imposters = find_node(s, IMPOSTERS_VTABLE_RVA);
    vegetation = find_node(s, VEGETATION_VTABLE_RVA);
    indicator = find_node(s, INDICATOR_VTABLE_RVA);
    sprites = find_node(s, SPRITES_VTABLE_RVA);
    terrain = find_node(s, TERRAIN_VTABLE_RVA);
    display = terrain ? *(BYTE **)(terrain + TERRAIN_DISPLAY) : NULL;
    effects = find_node(s, EFFECTS_VTABLE_RVA);
    sea = find_node(s, SEA_VTABLE_RVA);
    taken_type_count = vegetation ? *(DWORD *)(vegetation + VEGETATION_TYPE_COUNT) : 0;
    taken_types = vegetation ? *(BYTE **)(vegetation + VEGETATION_TYPES) : NULL;
    if (taken_type_count > MAX_EXTERNALS) {
        too_large = "more kinds of trees than there are copies for";
        vegetation = NULL;
        taken_type_count = 0;
    }
    taken_external_count = rigid ? *(DWORD *)(rigid + RIGID_EXTERNAL_COUNT) : 0;
    taken_externals = rigid ? *(BYTE **)(rigid + RIGID_EXTERNALS) : NULL;
    if (taken_external_count > MAX_EXTERNALS) {
        too_large = "more undergrowth than there are copies for";
        rigid = NULL;
    }
    if (!variant_shadow) build_shadows();
    refresh_shadows();
    if (variant) ((ClearFn)(api->engine + VARIANT_CLEAR_RVA))(variant_shadow);
    pair_lists();
    *(DWORD *)(dynamic_shadow + DYNAMIC_POINTER_COUNT) = 0;
    for (int v = 0; v < 3; v++) *(DWORD *)(projectile_shadow + PROJECTILE_VECTORS + 12 * v + 4) = 0;
    *(DWORD *)(lighting_shadow + LIGHTING_LISTS + 4) = *(DWORD *)(lighting_shadow + LIGHTING_LISTS + 16) = 0;
    *(DWORD *)(imposter_shadow + IMPOSTER_SLOTS) = *(DWORD *)(imposter_shadow + IMPOSTER_RESERVED) = 0;
}

// Nothing is swapped: the scene's destruction stopped the redirects, so the update half wrote the engine's objects.
static void take_scene(BYTE *s) {
    scene = s;
    render_arena = s + SCENE_ARENA;
    update_arena = spare_arena;
    pipeline_arena_reset(spare_arena);
    imposter_copied_slots = imposter_copied_reserved = 0;
    too_large = NULL;
    link_scene(s);
}

// The display's visible-tile lists (counts and data) as the cull left them.
static void cull_outputs(DWORD out[6]) {
    static const DWORD fields[6] = {0x4, 0x8, 0x10, 0x14, 0x1c, 0x20};
    for (int i = 0; i < 6; i++) out[i] = *(DWORD *)(display + DISPLAY_CULL_OUTPUTS + fields[i]);
}

// The quad counts the atlas meshes draw, which only the imposters' end of frame writes.
static DWORD imposter_quads(void) {
    DWORD quads = 0;
    BYTE **atlases = *(BYTE ***)(imposters + IMPOSTER_ATLASES);
    for (DWORD i = 0; i < *(DWORD *)(imposters + IMPOSTER_ATLAS_COUNT); i++) quads = quads * 31 + *(DWORD *)(*(BYTE **)atlases[i] + ATLAS_MESH_QUADS);
    return quads;
}

// The engine's lists are walked from their nodes, so a list the pairing missed counts too.
static void verify(void) {
    if (variant) {
        int kind = variant_leak(variant);
        if (kind >= 0) count_leak(kind);
        if (memcmp(variant_shadow, variant, VARIANT_LISTS)) count_leak(LEAK_HEADER);
    }
    if (arena_leak(render_arena)) count_leak(LEAK_ARENA);
    if (rigid) {
        for (int i = 0; i < 6; i++)
            if (!list_empty(rigid + rigid_lists[i] + LIST_BODY)) count_leak(LEAK_RIGID);
        BYTE **externals = *(BYTE ***)(rigid + RIGID_EXTERNALS);
        for (DWORD i = 0; i < *(DWORD *)(rigid + RIGID_EXTERNAL_COUNT); i++)
            if (!list_empty(externals[i] - EXTERNAL_INTERFACE + LIST_BODY)) count_leak(LEAK_RIGID);
    }
    for (int i = 0; dynamic && i < 5; i++)
        if (!list_empty(dynamic + dynamic_lists[i] + LIST_BODY)) count_leak(LEAK_DYNAMIC);
    if (outline && !list_empty(outline + OUTLINE_LIST + LIST_BODY)) count_leak(LEAK_OUTLINE);
    if (dynamic && *(DWORD *)(dynamic + DYNAMIC_POINTER_COUNT)) count_leak(LEAK_DYNAMIC);
    BYTE **types = vegetation ? *(BYTE ***)(vegetation + VEGETATION_TYPES) : NULL;
    for (DWORD i = 0; vegetation && i < *(DWORD *)(vegetation + VEGETATION_TYPE_COUNT); i++)
        if (*(DWORD *)(types[i] + TREE_INSTANCES + 4)) count_leak(LEAK_VEGETATION);
    // From the nodes' own objects, so an object the pairing missed counts too.
    DWORD objects[5][2];
    object_vectors(objects);
    for (int v = 0; v < 5; v++)
        for (DWORD i = 0; i < objects[v][0]; i++) {
            BYTE *vector = ((BYTE **)(uintptr_t)objects[v][1])[i] + (v < 3 ? indicator_objects[v][1] : SPRITE_VECTOR);
            if (*(DWORD *)(vector + 4)) count_leak(v < 3 ? LEAK_INDICATOR : LEAK_SPRITES);
        }
    if (display && (*(DWORD *)(display + DISPLAY_REGIONS + 4) || *(DWORD *)(display + DISPLAY_LINES + 4) || *(DWORD *)(display + DISPLAY_QUADS + 4)))
        count_leak(LEAK_TERRAIN);
    // The render's prepare clears the cull flag; the cull's outputs are as the render left them.
    if (display) {
        DWORD outputs[6];
        cull_outputs(outputs);
        if (display[DISPLAY_CULLED] || memcmp(outputs, terrain_outputs, sizeof outputs)) count_leak(LEAK_TERRAIN);
    }
    for (int v = 0; projectile && v < 3; v++)
        if (*(DWORD *)(projectile + PROJECTILE_VECTORS + 12 * v + 4)) count_leak(LEAK_PROJECTILE);
    if (lighting && (*(DWORD *)(lighting + LIGHTING_LISTS + 4) || *(DWORD *)(lighting + LIGHTING_LISTS + 16))) count_leak(LEAK_LIGHTING);
    // The render's record resets the counters; a frame without one leaves our last copy.
    if (imposters) {
        DWORD slots = *(DWORD *)(imposters + IMPOSTER_SLOTS), reserved = *(DWORD *)(imposters + IMPOSTER_RESERVED);
        if ((slots || reserved) && (slots != imposter_copied_slots || reserved != imposter_copied_reserved)) count_leak(LEAK_IMPOSTERS);
        if (imposter_quads() != imposter_drawn_quads) count_leak(LEAK_IMPOSTERS);
    }
}

static void imposter_handoff(void) {
    DWORD slots = *(DWORD *)(imposter_shadow + IMPOSTER_SLOTS), reserved = *(DWORD *)(imposter_shadow + IMPOSTER_RESERVED);
    memcpy(imposters + IMPOSTER_RANGES, imposter_shadow + IMPOSTER_RANGES, 8 * min(slots, IMPOSTER_CAPACITY));
    memcpy(imposters + IMPOSTER_ENTRIES, imposter_shadow + IMPOSTER_ENTRIES, IMPOSTER_ENTRY_BYTES * min(reserved, IMPOSTER_CAPACITY));
    *(DWORD *)(imposters + IMPOSTER_SLOTS) = imposter_copied_slots = slots;
    *(DWORD *)(imposters + IMPOSTER_RESERVED) = imposter_copied_reserved = reserved;
    if (imposter_end_pending) original_imposter_end(imposters, imposter_end_time);
    imposter_end_pending = FALSE;
}

// 16-byte aligned: the gathers take their inline copy when source, destination and size all are.
static BYTE *copy_alloc(size_t size) {
    size = (size + 15) & ~(size_t)15;
    while (!copy_chunk || copy_used + size > copy_chunk->size) {
        CopyChunk **next = copy_chunk ? &copy_chunk->next : &copy_chunks;
        if (!*next) {
            size_t bytes = size > COPY_CHUNK_BYTES ? size : COPY_CHUNK_BYTES;
            *next = VirtualAlloc(NULL, sizeof(CopyChunk) + bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            (*next)->size = bytes;
            pipeline_copy_chunks++;
        }
        copy_chunk = *next;
        copy_used = 0;
    }
    BYTE *at = (BYTE *)(copy_chunk + 1) + copy_used;
    copy_used += size;
    return at;
}

static BYTE *copy_bytes(const BYTE *from, size_t size) {
    return memcpy(copy_alloc(size), from, size);
}

typedef struct {
    DWORD start, count;
    BYTE valid, pad[3];
} RingRange;

// The render reads only an instance's emitter, so a stand-in instance holds the copied one.
static BYTE *copy_instance(const BYTE *emitter) {
    BYTE *instance = copy_alloc(INSTANCE_COPY_BYTES + RING_EMITTER_BYTES), *copy = instance + INSTANCE_COPY_BYTES;
    *(BYTE **)(instance + INSTANCE_EMITTER) = copy;
    if (*(BYTE **)emitter == api->engine + RIBBON_VTABLE_RVA) {
        memcpy(copy, emitter, RIBBON_EMITTER_BYTES);
        DWORD count = *(DWORD *)(copy + RIBBON_COUNT);
        BYTE *particles = copy_bytes(*(BYTE **)(copy + EMITTER_PARTICLES), count * RIBBON_PARTICLE_BYTES);
        for (DWORD i = 0; i < count; i++) {
            BYTE *segments = particles + i * RIBBON_PARTICLE_BYTES + RIBBON_SEGMENTS;
            *(BYTE **)segments = copy_bytes(*(BYTE **)segments, *(DWORD *)(segments + 4) * SEGMENT_BYTES);
        }
        *(BYTE **)(copy + EMITTER_PARTICLES) = particles;
        return instance;
    }
    memcpy(copy, emitter, RING_EMITTER_BYTES);
    RingRange *ranges = (RingRange *)(copy + RING_RANGES);
    DWORD total = 0;
    for (int r = 0; r < 2; r++) total += ranges[r].valid ? ranges[r].count : 0;
    const BYTE *from = *(BYTE **)(copy + EMITTER_PARTICLES);
    BYTE *to = copy_alloc(total * RING_PARTICLE_BYTES);
    DWORD at = 0;
    for (int r = 0; r < 2; r++) {
        if (!ranges[r].valid) continue;
        memcpy(to + at * RING_PARTICLE_BYTES, from + ranges[r].start * RING_PARTICLE_BYTES, ranges[r].count * RING_PARTICLE_BYTES);
        ranges[r].start = at;
        at += ranges[r].count;
    }
    *(BYTE **)(copy + EMITTER_PARTICLES) = to;
    return instance;
}

// Only the drawn instances: the walk records the same ones in the same order, and its indices only index this list.
static void copy_effect(const BYTE *node, BYTE *copy) {
    memcpy(copy, node, EFFECT_NODE_BYTES);
    DWORD count = *(DWORD *)(node + NODE_INSTANCE_COUNT), drawn = 0;
    BYTE **instances = *(BYTE ***)(node + NODE_INSTANCE_DATA), **copies = (BYTE **)copy_alloc(4 * count);
    for (DWORD i = 0; i < count; i++) {
        BYTE *emitter = *(BYTE **)(instances[i] + INSTANCE_EMITTER);
        if (((TestFn)(*(void ***)emitter)[EMITTER_DRAWN / 4])(emitter)) copies[drawn++] = copy_instance(emitter);
    }
    *(DWORD *)(copy + NODE_INSTANCES) = *(DWORD *)(copy + NODE_INSTANCE_COUNT) = drawn;
    *(BYTE ***)(copy + NODE_INSTANCE_DATA) = copies;
    for (int m = 0; m < 4; m++) {
        BYTE *mesh = ((BYTE **)(copy + NODE_MESHES))[m];
        if (mesh) *(BYTE **)(mesh + MESH_NODE) = copy;
    }
}

// With the meshes on copies until the render ends, the update half may free and reallocate the live nodes.
static void copy_effects(void) {
    effect_count = 0;
    BYTE *owner = effects ? *(BYTE **)(effects + EFFECTS_OWNER) : NULL;
    if (!owner) return;
    DWORD count = *(DWORD *)(owner + OWNER_NODE_COUNT);
    if (count > MAX_EFFECT_NODES) {
        too_large = "more particle effects than there are copies for";
        return;
    }
    copy_chunk = NULL;
    memset(&effect_map, 0, sizeof effect_map);
    BYTE **nodes = *(BYTE ***)(owner + OWNER_NODES);
    for (DWORD i = 0; i < count; i++) {
        effect_nodes[i] = nodes[i];
        copy_effect(nodes[i], effect_copies[i]);
        map_add(&effect_map, nodes[i], effect_copies[i]);
    }
    effect_count = count;
    effects_copied = TRUE;
}

// A node without a copy that isn't one was read live.
static BYTE *render_effect(BYTE *node) {
    if (!effects_copied) return node;
    BYTE *copy = map_find(&effect_map, node);
    if (copy) return copy;
    if ((uintptr_t)node - (uintptr_t)effect_copies >= sizeof effect_copies) count_leak(LEAK_PARTICLES);
    return node;
}

// The views' records submit each effects node (vtable +4), whose walk records its drawn instances on its mesh.
static DWORD __attribute__((thiscall)) effect_submit_hook(BYTE *node, DWORD view) {
    return original_effect_submit(render_effect(node), view);
}

// Nothing outside the render may meet a copy; a mesh no longer on its copy had its gathers read the live node.
static void restore_effects(void) {
    for (DWORD i = 0; effects_copied && i < effect_count; i++) {
        for (int m = 0; m < 4; m++) {
            BYTE *mesh = ((BYTE **)(effect_copies[i] + NODE_MESHES))[m];
            if (!mesh) continue;
            if (*(BYTE **)(mesh + MESH_NODE) != effect_copies[i]) count_leak(LEAK_PARTICLES);
            *(BYTE **)(mesh + MESH_NODE) = effect_nodes[i];
        }
    }
    effects_copied = FALSE;
}

// With nothing being drawn.
static void copy_frame(void) {
    if (weather_pending) ((Call1Fn)originals[SLOT_WEATHER])(weather_node, (DWORD)(uintptr_t)weather_wind);
    weather_pending = FALSE;
    if (shadow_view && *(BYTE **)(scene + SCENE_SHADOW_VIEW) == shadow_view) {
        memcpy(shadow_view + SHADOW_SPLITS, shadow_clone + SHADOW_SPLITS, SHADOW_SPLITS_END - SHADOW_SPLITS);
        memcpy(shadow_view + SHADOW_CASCADES, shadow_clone + SHADOW_CASCADES, SHADOW_CASCADES_END - SHADOW_CASCADES);
    }
    memcpy(render_scene + SCENE_CAMERA, scene + SCENE_CAMERA, SCENE_CAMERA_END - SCENE_CAMERA);
    memcpy(render_scene + SCENE_TIMES, scene + SCENE_TIMES, SCENE_TIMES_END - SCENE_TIMES);
    copy_effects();
}

// When the objects moved, no object's vector is swapped: the object may be gone; its pushes this frame are dropped.
static void swap_frame(BOOL moved) {
    if (variant) pipeline_variant_swap(variant, variant_shadow);
    for (int i = 0; i < pair_count; i++) pipeline_swap_bytes(pairs[i].engine_body, pairs[i].shadow_body, LIST_STATE);
    if (dynamic) pipeline_swap_bytes(dynamic + DYNAMIC_POINTER, dynamic_shadow + DYNAMIC_POINTER, 8);
    if (projectile) {
        pipeline_swap_bytes(projectile + PROJECTILE_VECTORS, projectile_shadow + PROJECTILE_VECTORS, PROJECTILE_VECTORS_BYTES);
        *(float *)(projectile + PROJECTILE_TIME) = *(float *)(projectile_shadow + PROJECTILE_TIME);
    }
    if (lighting) pipeline_swap_bytes(lighting + LIGHTING_LISTS, lighting_shadow + LIGHTING_LISTS, LIGHTING_LISTS_BYTES);
    for (int i = 0; i < vector_pair_count; i++)
        if (!moved || !vector_pairs[i].movable) pipeline_swap_bytes(vector_pairs[i].engine_vector, vector_pairs[i].shadow_vector, 12);
    if (imposters) imposter_handoff();
    BYTE *drawn = update_arena;
    update_arena = render_arena;
    render_arena = drawn;
}

__declspec(dllexport) volatile LONG pipeline_overlap_relinks;

static void handoff(BYTE *engine_object) {
    drawing_copies = FALSE;
    BYTE *s = *(BYTE **)(engine_object + SCENE_OFFSET);
    if (!s) return;
    if (s != scene) {
        take_scene(s);
        return;
    }
    // A list made during the update half holds that frame's items unredirected: no verify then.
    BOOL changed = links_changed(s);
    if (changed && *api->frames_overlap) InterlockedIncrement(&pipeline_overlap_relinks);
    if (redirecting) {
        if (!changed) verify();
        copy_frame();
        swap_frame(changed && objects_moved());
        // After the swap: the radar's sprite count reads the sprites the render half will draw.
        replay_calls();
        // The weather's lightning changes the light, and the update half reads the sun's direction beside the render.
        original_lighting_recompute(s + SCENE_LIGHTING);
        drawing_copies = TRUE;
        InterlockedIncrement(&pipeline_handoffs);
    }
    if (changed) {
        InterlockedIncrement(&pipeline_retakes);
        link_scene(s);
    }
    refresh_shadows();
}

// ---- the render thread ----

__declspec(dllexport) volatile LONG pipeline_overlapped_frames, pipeline_dropped_frames, pipeline_pauses;
__declspec(dllexport) volatile DWORD pipeline_render_thread_id;

// Whose turn the frame is: GO and UI_DONE the render thread's, UI_ASKED and DONE main's.
enum { STAGE_IDLE, STAGE_GO, STAGE_UI_ASKED, STAGE_UI_DONE, STAGE_DONE, STAGE_QUIT };
static volatile LONG stage;
static HANDLE render_thread;
static UiDrawFn original_ui_draw;
static BYTE *volatile frame_engine, *volatile ui_engine;
static volatile DWORD ui_renderer;
static LONGLONG waited_ticks;

typedef struct {
    WORD x87;
    DWORD mxcsr;
} FloatModes;
static FloatModes frame_modes;

static FloatModes get_modes(void) {
    FloatModes modes;
    __asm__ volatile("fnstcw %0" : "=m"(modes.x87));
    modes.mxcsr = _mm_getcsr();
    return modes;
}

static void set_modes(FloatModes modes) {
    __asm__ volatile("fldcw %0" : : "m"(modes.x87));
    _mm_setcsr(modes.mxcsr);
}

// The floating-point modes go with the frame, as they would on one thread.
static void hand_over(LONG next) {
    frame_modes = get_modes();
    InterlockedExchange(&stage, next);
    WakeByAddressAll((void *)&stage);
}

// Main has waited a second more: where the render thread is, and whether a message sent to main waits unanswered.
static void log_stall(LONG seen) {
    CONTEXT context = {.ContextFlags = CONTEXT_CONTROL};
    SuspendThread(render_thread);
    GetThreadContext(render_thread, &context);
    ResumeThread(render_thread);
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(api->engine + ((const IMAGE_DOS_HEADER *)api->engine)->e_lfanew);
    DWORD offset = context.Eip - (DWORD)(uintptr_t)api->engine;
    BOOL in_engine = offset < nt->OptionalHeader.SizeOfImage;
    api->log_line("pipeline: main has waited 1 s more for the render thread: stage %ld, its EIP %s0x%08lx, %s message sent to main waiting", seen,
                  in_engine ? "engine " : "", in_engine ? offset + 0x10000000 : context.Eip, GetQueueStatus(QS_SENDMESSAGE) >> 16 & QS_SENDMESSAGE ? "a" : "no");
}

// Spins briefly, then sleeps on the stage word until it holds want or also.
static LONG watch_stage(LONG want, LONG also, DWORD timeout) {
    LONGLONG deadline = spin_deadline(RENDER_SPIN_US);
    LONG seen;
    for (int round = 0; seen = __atomic_load_n(&stage, __ATOMIC_ACQUIRE), seen != want && seen != also; round++) {
        if (!spin_expired(round, deadline)) _mm_pause();
        else if (!WaitOnAddress(&stage, &seen, sizeof seen, timeout)) log_stall(seen);
    }
    return seen;
}

// The frame is this thread's from then on.
static LONG await_stage(LONG want, LONG also, DWORD timeout) {
    LONG seen = watch_stage(want, also, timeout);
    set_modes(frame_modes);
    return seen;
}

static BOOL on_render_thread(void) {
    return GetCurrentThreadId() == pipeline_render_thread_id;
}

// On main: the 2D walk calls Lua and shares statics with its UI update. The GPU state stays as the render left it.
static void __attribute__((thiscall)) ui_draw_hook(BYTE *engine_object, DWORD renderer) {
    if (!on_render_thread()) {
        original_ui_draw(engine_object, renderer);
        return;
    }
    ui_engine = engine_object, ui_renderer = renderer;
    hand_over(STAGE_UI_ASKED);
    await_stage(STAGE_UI_DONE, STAGE_UI_DONE, INFINITE);
}

// A thread waiting in TBB runs any queued task, the update half's too: a grain of the whole range queues none.
static void (*original_quads_loop)(const DWORD *range, const DWORD *body, const void *partitioner);
static void quads_loop_hook(const DWORD *range, const DWORD *body, const void *partitioner) {
    if (!on_render_thread()) {
        original_quads_loop(range, body, partitioner);
        return;
    }
    if (range[1] >= range[0]) return;
    DWORD task[12] = {(DWORD)(uintptr_t)(api->engine + QUADS_TASK_VTABLE_RVA), range[0], range[1], range[0] - range[1]};
    memcpy(task + 4, body, 7 * sizeof *body);
    ((Call0Fn)(api->engine + QUADS_TASK_RUN_RVA))((BYTE *)task);
}

static void (*original_region_loop)(const DWORD *range, void *body, const void *partitioner);
static void region_loop_hook(const DWORD *range, void *body, const void *partitioner) {
    if (!on_render_thread()) {
        original_region_loop(range, body, partitioner);
        return;
    }
    if (range[1] >= range[0]) return;
    DWORD task[6] = {(DWORD)(uintptr_t)(api->engine + REGION_TASK_VTABLE_RVA), (DWORD)(uintptr_t)body, range[0], range[1], range[0] - range[1]};
    ((Call0Fn)(api->engine + REGION_TASK_RUN_RVA))((BYTE *)task);
}

// The render half spawns TBB root tasks, whose allocation reads the thread's scheduler unchecked.
static DWORD WINAPI render_thread_main(LPVOID unused) {
    (void)unused;
    s2_thread_draws(api);
    void *scheduler_init = NULL;
    ((TbbInitializeFn)*(void **)(api->engine + TBB_INITIALIZE_SLOT_RVA))(&scheduler_init, -1);
    while (await_stage(STAGE_GO, STAGE_QUIT, INFINITE) == STAGE_GO) {
        ((RunFrameFn)run_frame_trampoline)(frame_engine);
        hand_over(STAGE_DONE);
    }
    ((TbbTerminateFn)*(void **)(api->engine + TBB_TERMINATE_SLOT_RVA))(&scheduler_init);
    return 0;
}

typedef HRESULT(WINAPI *SetThreadDescriptionFn)(HANDLE thread, PCWSTR description);
static BOOL render_thread_ready(void) {
    if (render_thread) return TRUE;
    render_thread = CreateThread(NULL, RENDER_THREAD_STACK, render_thread_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, (DWORD *)&pipeline_render_thread_id);
    if (render_thread) {
        // For captures and crash reports; older Windows lack it.
        SetThreadDescriptionFn describe = (SetThreadDescriptionFn)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription");
        if (describe) describe(render_thread, L"pipeline");
        return TRUE;
    }
    api->log_line("pipeline: no render thread (%lu): battles are drawn on the main thread", GetLastError());
    pipeline_enabled = 0;
    return FALSE;
}

// TBB's workers stop only with the last thread's scheduler: left running, they would use locks the exit destroys.
static Call0Fn original_end_scheduler;
static DWORD __attribute__((thiscall)) end_scheduler_hook(BYTE *scheduler) {
    if (render_thread) {
        hand_over(STAGE_QUIT);
        WaitForSingleObject(render_thread, INFINITE);
    }
    return original_end_scheduler(scheduler);
}

// ---- when frames overlap ----

// The sea's waves are stepped in both halves. In exclusive fullscreen DXGI can wait on messages main isn't pumping.
static const char *lasting_obstacle(BYTE *device) {
    if (too_large) return too_large;
    if (sea) return "a battle at sea";
    ID3D11Device *d3d = *(ID3D11Device **)(device + DEVICE_D3D);
    if (d3d->lpVtbl->GetCreationFlags(d3d) & D3D11_CREATE_DEVICE_SINGLETHREADED) return "a single-threaded graphics device (multithreaded_rendering in s2prof.ini)";
    BYTE *settings = *(BYTE **)(api->engine + SETTINGS_RVA);
    IDXGISwapChain *swap_chain = *(IDXGISwapChain **)(device + DEVICE_SWAP_CHAIN);
    BOOL exclusive = !settings[SETTINGS_WINDOWED] || !device[DEVICE_WINDOWED];
    // Only the swap chain's own state shows Alt+Enter.
    if (!exclusive && swap_chain) swap_chain->lpVtbl->GetFullscreenState(swap_chain, &exclusive, NULL);
    return exclusive ? "exclusive fullscreen" : NULL;
}

// A rebuild is main's, and a minimized or paused game draws nothing, which would leave the update's lists full.
static BOOL can_overlap(BYTE *engine_object) {
    if (!battle_drawn || !in_battle() || engine_object[ENGINE_PAUSED] || engine_object[ENGINE_RECOVERY] || api->graphics_reset_pending()) return FALSE;
    BYTE *device = *(BYTE **)(api->engine + DEVICE_RVA);
    if (!((TestFn)(*(void ***)device)[DEVICE_READY / 4])(device)) return FALSE;
    static const char *logged;
    const char *obstacle = lasting_obstacle(device);
    if (obstacle != logged)
        api->log_line("pipeline: battles are drawn on %s%s", obstacle ? "the main thread: " : "the render thread again", obstacle ? obstacle : "");
    logged = obstacle;
    return !obstacle;
}

static BOOL will_overlap(BYTE *engine_object) {
    return pipeline_enabled && *api->fix_enabled && can_overlap(engine_object) && render_thread_ready();
}

// The switch takes effect between two update halves, so each is kept apart entirely or not at all.
static void begin_update(BYTE *engine_object) {
    battle_drawn = scene && in_battle();
    redirecting = variant && will_overlap(engine_object);
    main_draws = FALSE;
}

static void take_outputs(void) {
    if (imposters) imposter_drawn_quads = imposter_quads();
    if (display) cull_outputs(terrain_outputs);
}

// With the frame drawn: what the update half and the next handoff take from it. The UI's draw writes the radar's bytes.
static void render_done(void) {
    restore_effects();
    take_outputs();
    if (sprites) memcpy(sprites_drawn, sprites + SPRITES_DRAWN, sizeof sprites_drawn);
}

// Main is the drawing thread for the UI (the general's portrait is a 3D pass). The frame keeps its own float modes.
static void finish_render(BOOL with_ui) {
    FloatModes own = get_modes();
    LONGLONG started = spin_now(), drawing = 0;
    while (await_stage(STAGE_UI_ASKED, STAGE_DONE, STALL_MS) == STAGE_UI_ASKED) {
        if (with_ui) {
            LONGLONG ui_started = spin_now();
            *api->render_thread = GetCurrentThreadId();
            original_ui_draw(ui_engine, ui_renderer);
            *api->render_thread = pipeline_render_thread_id;
            drawing += spin_now() - ui_started;
        }
        hand_over(STAGE_UI_DONE);
    }
    *api->render_thread = 0;
    waited_ticks += spin_now() - started - drawing;
    set_modes(own);
    in_flight = FALSE;
    render_done();
}

static void pause_render(void) {
    if (!in_flight || thread_draws() || stage == STAGE_UI_ASKED || stage == STAGE_DONE) return;
    watch_stage(STAGE_UI_ASKED, STAGE_DONE, STALL_MS);
    InterlockedIncrement(&pipeline_pauses);
}

static void drop_frame(void) {
    if (!in_flight || thread_draws()) return;
    if (GetCurrentThreadId() != *api->main_thread) {
        pause_render();
        return;
    }
    finish_render(FALSE);
    // As its present would: caches name what they made for a frame by this number.
    ++*(DWORD *)(*(BYTE **)(api->engine + ENGINE_RVA) + ENGINE_FRAME_COUNTER);
    InterlockedIncrement(&pipeline_dropped_frames);
}

// ---- the tick ----

// A frame drawn on main waits for the engine's present, the render thread's for ours; starting: it is yet to be drawn.
static BOOL drawn_on_main, unpresented, starting;

static BYTE draw_on_main(BYTE *engine_object) {
    BYTE result = ((RunFrameFn)run_frame_trampoline)(engine_object);
    render_done();
    begin_update(engine_object);
    drawn_on_main = TRUE;
    return result;
}

static BYTE present(BYTE *engine_object) {
    return ((RunFrameFn)present_trampoline)(engine_object);
}

static void present_drawn(BYTE *engine_object) {
    if (unpresented) present(engine_object);
    unpresented = FALSE;
}

static BYTE __attribute__((thiscall)) run_frame_hook(BYTE *engine_object) {
    main_draws = TRUE;
    if (in_flight) finish_render(TRUE), unpresented = TRUE;
    starting = redirecting && !pipeline_in_turn && will_overlap(engine_object);
    if (starting) return TRUE;
    present_drawn(engine_object);
    *api->frames_overlap = FALSE;
    handoff(engine_object);
    return draw_on_main(engine_object);
}

// FALSE when the next update can't be kept apart after all: this frame is then drawn on main before it.
static BOOL start_render(BYTE *engine_object) {
    *api->frames_overlap = TRUE;
    // Before the lists swap: a fix's helpers may still be preparing them.
    api->frame_handoff();
    handoff(engine_object);
    begin_update(engine_object);
    if (!redirecting) {
        main_draws = TRUE;
        draw_on_main(engine_object);
        return FALSE;
    }
    in_flight = TRUE;
    InterlockedIncrement(&pipeline_overlapped_frames);
    frame_engine = engine_object;
    *api->render_thread = pipeline_render_thread_id;
    hand_over(STAGE_GO);
    return TRUE;
}

// Part of the render half, as it can lose the device; the loading screen also presents through it in the update half.
static BYTE __attribute__((thiscall)) present_hook(BYTE *engine_object) {
    if (starting) {
        starting = FALSE;
        present_drawn(engine_object);
        if (start_render(engine_object)) return 0;
    }
    if (!drawn_on_main) {
        drop_frame();
        return present(engine_object);
    }
    drawn_on_main = FALSE;
    main_draws = TRUE;
    BYTE result = present(engine_object);
    main_draws = FALSE;
    return result;
}

// Run as the render half: it draws imposters from poses it then frees, which the next frame would otherwise draw.
typedef DWORD(__cdecl *ReleaseFn)(int first, int mask);
typedef DWORD(__cdecl *MakeFn)(DWORD argument);
static ReleaseFn original_release_resources;
static DWORD __cdecl release_resources_hook(int first, int mask) {
    drop_frame();
    return original_release_resources(first, mask);
}

static MakeFn original_make_resources;
static DWORD __cdecl make_resources_hook(DWORD argument) {
    BOOL drew = main_draws, copies = drawing_copies;
    main_draws = TRUE;
    drawing_copies = FALSE;
    DWORD result = original_make_resources(argument);
    drawing_copies = copies;
    main_draws = drew;
    take_outputs();
    return result;
}

// ---- the install ----

static void report(BOOL start) {
    static LONG overlapped, dropped, pauses, leaks;
    static LONGLONG waited;
    if (!start) {
        LONG frames = pipeline_overlapped_frames - overlapped;
        api->log_line("  pipeline: %ld frames on the render thread, main waited %.3f ms for each; %ld dropped, %ld pauses, %ld leaks", frames,
                      frames ? (double)(waited_ticks - waited) / spin_ticks_per_us / 1000 / frames : 0.0, pipeline_dropped_frames - dropped,
                      pipeline_pauses - pauses, pipeline_leaks - leaks);
        return;
    }
    overlapped = pipeline_overlapped_frames, dropped = pipeline_dropped_frames, pauses = pipeline_pauses, leaks = pipeline_leaks;
    waited = waited_ticks;
}

// s2prof.ini is two folders up from fixes\pipeline.dll.
static BOOL enabled_in_ini(void) {
    wchar_t path[MAX_PATH];
    HMODULE self = NULL;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)enabled_in_ini, &self);
    if (!GetModuleFileNameW(self, path, MAX_PATH)) return TRUE;
    for (int up = 0; up < 2; up++) {
        wchar_t *slash = wcsrchr(path, L'\\');
        if (slash) *slash = 0;
    }
    wcscat(path, L"\\s2prof.ini");
    return GetPrivateProfileIntW(L"pipeline", L"battle_render_thread", 1, path) != 0;
}

// The original first: the game's threads may call the slot at once.
static const char *swap_slot(DWORD slot_rva, void *replacement, void *original) {
    DWORD *slot = (DWORD *)(api->engine + slot_rva), file_value = *slot - (DWORD)(uintptr_t)api->engine + 0x10000000;
    *(DWORD *)original = *slot;
    return api->patch((BYTE *)slot, (const BYTE *)&file_value, (const BYTE *)&replacement, 4);
}

static const char *hook(DWORD rva, const BYTE *prologue, size_t size, void *replacement, void *original) {
    return api->hook(api->engine + rva, prologue, size, replacement, (void **)original);
}

__declspec(dllexport) const char *s2_module_main(const S2Api *host) {
    if (!enabled_in_ini()) return "off ([pipeline] battle_render_thread=0 in s2prof.ini)";
    const char *error = S2_CHECK_ENGINE(host, pipeline_checks);
    if (error) return error;
    api = host;
    if (api->drawing_slot == TLS_OUT_OF_INDEXES) return "no TLS slot for the drawing threads";
    spare_arena = calloc(1, ARENA_LOCK + sizeof(CRITICAL_SECTION));
    InitializeCriticalSectionAndSpinCount((CRITICAL_SECTION *)(spare_arena + ARENA_LOCK), ENGINE_LOCK_SPIN);
    render_scene_memory = calloc(1, SCENE_TIMES_END + 16);
    shadow_clone_memory = calloc(1, SHADOW_VIEW_BYTES + 16);
    static void *const slot_hooks[SLOTS] = {(void *)camera_getter, (void *)frustum_getter, (void *)times_getter, (void *)time_getter,
                                            (void *)delta_getter,  (void *)viewport_getter, (void *)viewport_getter_2, (void *)cascades_hook,
                                            (void *)test_a_hook,   (void *)test_b_hook,     (void *)test_c_hook,       (void *)weather_hook,
                                            (void *)sprite_add_a_hook, (void *)sprite_add_b_hook};
    static void *const thunk_hooks[3] = {(void *)thunk_a_hook, (void *)thunk_b_hook, (void *)thunk_c_hook};
    for (int i = 0; i < 3 && !error; i++) error = hook(thunk_rvas[i], thunk_prologues[i], sizeof thunk_prologues[i], thunk_hooks[i], &original_thunks[i]);
    for (int i = 0; i < LIST_APPENDS && !error; i++)
        error = hook(list_append_rvas[i], list_append_prologue, sizeof list_append_prologue, list_append_hooks[i], &original_list_appends[i]);
    for (int i = 0; i < 2 && !error; i++)
        error = hook(lighting_writer_rvas[i], lighting_writer_prologue, sizeof lighting_writer_prologue, lighting_writer_hooks[i], &original_lighting_writers[i]);
    for (int i = 0; i < PUSHES && !error; i++) error = hook(push_rvas[i], push_prologues[i], push_prologue_sizes[i], push_hooks[i], &original_pushes[i]);
    for (int i = 0; i < DEFERRED_KINDS && !error; i++)
        error = swap_slot(deferred_slots[i], deferred_hooks[i], &deferred_originals[i]);
    for (int i = 0; i < SLOTS && !error; i++) error = swap_slot(slots[i], slot_hooks[i], &originals[i]);
    if (!error) error = swap_slot(ROPE_GATHER_SLOT_RVA, (void *)rope_gather_hook, &original_rope_gather);
    for (int i = 0; i < 2 && !error; i++) error = swap_slot(arena_getter_slots[i], (void *)arena_getter, &original_arena_getter);
    if (!error) error = swap_slot(EFFECT_SUBMIT_SLOT_RVA, (void *)effect_submit_hook, &original_effect_submit);
    if (!error) error = swap_slot(DECAL_ADD_SLOT_RVA, (void *)decal_add_hook, &original_decal_add);
    if (!error) error = swap_slot(TILE_VIEW_ADD_SLOT_RVA, (void *)tile_view_add_hook, &original_tile_view_add);
    if (!error) error = swap_slot(EFFECT_MESHES_SLOT_RVA, (void *)effect_meshes_hook, &original_effect_meshes);
    if (!error) error = swap_slot(LOADING_DRAW_SLOT_RVA, (void *)loading_draw_hook, &original_loading_draw);
    if (!error) error = swap_slot(SET_FULLSCREEN_SLOT_RVA, (void *)set_fullscreen_hook, &original_set_fullscreen);
    static const struct {
        DWORD rva;
        BYTE size, prologue[11];
        void *hook, *original;
    } hooks[] = {{0x13c2550, 9, {0x56, 0x8b, 0xf1, 0xc7, 0x06, 0x30, 0x41, 0x75, 0x11}, (void *)scene_destructor_hook, &original_scene_destructor},
                 {0x14b9090, 5, {0x83, 0xec, 0x08, 0x53, 0x55}, (void *)add_hook, &original_add},
                 {0x14b9e10, 6, {0x83, 0xec, 0x18, 0x56, 0x8b, 0xf1}, (void *)add_locked_hook, &original_add_locked},
                 {0x14bab30, 11, {0x83, 0xec, 0x1c, 0xf3, 0x0f, 0x10, 0x0d, 0x78, 0x27, 0x5c, 0x11}, (void *)batch_hook, &original_batch},
                 {0x14eb170, 10, {0x8b, 0x44, 0x24, 0x08, 0x89, 0x81, 0x7c, 0x02, 0x00, 0x00}, (void *)dynamic_pointer_hook, &original_dynamic_pointer},
                 {0x14eac20, 6, {0x8b, 0x44, 0x24, 0x04, 0x8b, 0xd1}, (void *)cloth_add_hook, &original_cloth_add},
                 {0x14eacf0, 7, {0x83, 0xec, 0x4c, 0x8b, 0x54, 0x24, 0x58}, (void *)rope_add_hook, &original_rope_add},
                 {0x1454290, 6, {0x81, 0xec, 0xa0, 0x01, 0x00, 0x00}, (void *)projectile_add_hook, &original_projectile_add},
                 {0x14a4240, 6, {0xf3, 0x0f, 0x10, 0x44, 0x24, 0x04}, (void *)projectile_time_hook, &original_projectile_time},
                 {0x1453450, 7, {0x83, 0xec, 0x1c, 0x8b, 0x44, 0x24, 0x20}, (void *)lighting_d_hook, &original_lighting_d},
                 {0x145cd20, 8, {0x33, 0xd2, 0x8d, 0x81, 0x10, 0x01, 0x08, 0x00}, (void *)imposter_begin_hook, &original_imposter_begin},
                 {0x1455970, 10, {0x8b, 0x54, 0x24, 0x04, 0x8d, 0x81, 0x14, 0x01, 0x34, 0x00}, (void *)imposter_reserve_hook, &original_imposter_reserve},
                 {0x148bda0, 6, {0x56, 0x8b, 0x74, 0x24, 0x0c, 0x57}, (void *)imposter_add_hook, &original_imposter_add},
                 {0x14a3720, 6, {0x56, 0x8b, 0xf1, 0x57, 0x33, 0xff}, (void *)imposter_end_hook, &original_imposter_end},
                 {0x14c3ab0, 7, {0x83, 0xec, 0x2c, 0x8b, 0x54, 0x24, 0x34}, (void *)quad_request_hook, &original_quad_request},
                 {0x28b970, 10, {0x83, 0xec, 0x70, 0x8a, 0x84, 0x24, 0x8c, 0x00, 0x00, 0x00}, (void *)decal_ring_hook, &original_decal_ring},
                 {0x2803f0, 7, {0x83, 0xec, 0x10, 0x53, 0x56, 0x8b, 0xf1}, (void *)terrain_display_destructor_hook, &original_terrain_display_destructor},
                 {0x1453c40, 7, {0x83, 0xec, 0x14, 0x8a, 0x44, 0x24, 0x20}, (void *)tree_append_hook, &original_tree_append},
                 {0x1413b30, 5, {0x83, 0xec, 0x24, 0x53, 0x55}, (void *)cascade_cull_hook, &original_cascade_cull},
                 {0x1413990, 5, {0x83, 0xec, 0x1c, 0x33, 0xc0}, (void *)caster_cull_hook, &original_caster_cull},
                 {0x141e300, 6, {0xf3, 0x0f, 0x10, 0x44, 0x24, 0x04}, (void *)shadow_distance_hook, &original_shadow_distance},
                 {0x1422ab0, 7, {0x56, 0x8b, 0xf1, 0x80, 0x7e, 0x44, 0x00}, (void *)lighting_recompute_hook, &original_lighting_recompute},
                 {0x14eb430, 5, {0x56, 0x8b, 0xf1, 0x8b, 0x06}, (void *)cloth_gather_hook, &original_cloth_gather},
                 {0x1401a20, 6, {0x53, 0x55, 0x56, 0x57, 0x8b, 0xf9}, (void *)ui_draw_hook, &original_ui_draw},
                 {0x142ad60, 5, {0x57, 0x8b, 0x7c, 0x24, 0x08}, (void *)quads_loop_hook, &original_quads_loop},
                 {0x1404aa0, 6, {0x53, 0x56, 0x8b, 0x74, 0x24, 0x0c}, (void *)queue_node_hook, &original_queue_node},
                 {0x13d0310, 5, {0x53, 0x8b, 0x5c, 0x24, 0x08}, (void *)add_view_hook, &original_add_view},
                 {0x13e29e0, 10, {0x56, 0x8b, 0xf1, 0x80, 0xbe, 0x7c, 0x04, 0x00, 0x00, 0x00}, (void *)scene_unload_hook, &original_scene_unload},
                 {0x1406830, 8, {0x83, 0xec, 0x08, 0x83, 0x7c, 0x24, 0x10, 0xff}, (void *)add_item_hook, &original_add_item},
                 {0x1421c80, 5, {0x55, 0x8b, 0x6c, 0x24, 0x08}, (void *)remove_effect_hook, &original_remove_effect},
                 {0x1492340, 6, {0x55, 0x8b, 0xec, 0x83, 0xe4, 0xf0}, (void *)imposter_generate_hook, &original_imposter_generate},
                 {0x14b71f0, 6, {0x53, 0x55, 0x8b, 0x6c, 0x24, 0x0c}, (void *)register_object_hook, &original_register_object},
                 {0x14dd960, 5, {0x83, 0xec, 0x5c, 0x53, 0x55}, (void *)lod_add_hook, &original_lod_add},
                 {0x1401650, 6, {0x83, 0xec, 0x18, 0x53, 0x8b, 0xd9}, (void *)wm_size_hook, &original_wm_size},
                 {0x1416580, 6, {0x81, 0xec, 0xd4, 0x00, 0x00, 0x00}, (void *)options_apply_hook, &original_options_apply},
                 {0x14011e0, 8, {0x83, 0xec, 0x18, 0xa1, 0x3c, 0xa9, 0xc9, 0x11}, (void *)device_create_hook, &original_device_create},
                 {0xb1400, 6, {0x55, 0x8b, 0xec, 0x83, 0xe4, 0xf8}, (void *)open_handler_hook, &original_open_handler},
                 {0x13e24f0, 6, {0x83, 0xec, 0x44, 0x53, 0x8b, 0xd9}, (void *)stream_in_hook, &original_stream_in},
                 {0xa1640, 7, {0x56, 0x57, 0x8b, 0xf9, 0x8b, 0x77, 0x50}, (void *)delete_views_hook, &original_delete_views},
                 {0x140fcc0, 7, {0x8b, 0x15, 0x8c, 0xae, 0xc9, 0x11, 0x53}, (void *)release_resources_hook, &original_release_resources},
                 {0x140fbc0, 6, {0x83, 0xec, 0x58, 0x8d, 0x0c, 0x24}, (void *)make_resources_hook, &original_make_resources},
                 {0x14edd70, 5, {0x53, 0x8b, 0x5c, 0x24, 0x0c}, (void *)register_texture_hook, &original_register_texture},
                 {0x144fce0, 7, {0x8b, 0x49, 0x08, 0x8d, 0x54, 0x24, 0xf4}, (void *)texture_map_hook, &original_texture_map},
                 {0x14a8600, 7, {0x56, 0x8b, 0xf1, 0x80, 0x7e, 0x60, 0x00}, (void *)movie_draw_hook, &original_movie_draw},
                 {0x1276750, 10, {0x55, 0x57, 0x8b, 0xf9, 0xc7, 0x07, 0x3c, 0xcd, 0x72, 0x11}, (void *)end_scheduler_hook, &original_end_scheduler},
                 {0x14ac4f0, 5, {0x57, 0x8b, 0x7c, 0x24, 0x08}, (void *)region_loop_hook, &original_region_loop}};
    for (size_t i = 0; i < sizeof hooks / sizeof *hooks && !error; i++)
        error = hook(hooks[i].rva, hooks[i].prologue, hooks[i].size, hooks[i].hook, hooks[i].original);
    if (!error) error = swap_slot(PRESENT_SLOT_RVA, (void *)present_hook, &present_trampoline);
    if (!error) error = swap_slot(RUN_FRAME_SLOT_RVA, (void *)run_frame_hook, &run_frame_trampoline);
    if (error) return error;
    api->register_switch("pipeline", &pipeline_enabled, report);
    return NULL;
}
