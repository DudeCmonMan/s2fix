#include "modules/fsr.c"

// Whatever its index now, each object must be drawn with its own values of the frame before, in turn or overlapped.
#define CLOTHS 3
#define MOST_VERTICES 300
#define FRAMES 56
#define COPIED_FROM 12
#define MESH_VERTEX_COUNT 0x6c
#define OBJECTS 5
#define PARTS 2
#define BANNER_RECORD_BYTES 0x1a0
#define TEST_BONES 7

enum { CLOTH_ARRAYS, CLOTH_COPIES, PROJECTILES, BANNERS, WORLDS, BONES, IMPOSTERS, KINDS };
static const char *const kinds[KINDS] = {"cloths, the arrays drawn", "cloths, copies drawn", "projectiles' parts", "banners", "soldiers' parts",
                                         "soldiers' bones", "imposters"};
typedef struct {
    DWORD cloths, cloth_items[CLOTHS], projectiles, projectile_parts[OBJECTS * PARTS], banners, banner_parts[OBJECTS * PARTS];
    DWORD imposters, imposter_soldiers[OBJECTS + 1];
    const BYTE *cloth_vertices[CLOTHS];
    BYTE projectile_records[OBJECTS * PARTS][RIGID_ITEM_INSTANCE + RIGID_INSTANCE_BYTES], banner_records[OBJECTS * PARTS][BANNER_RECORD_BYTES];
} Frame;

static const DWORD cloth_vertices[CLOTHS] = {6, 48, MOST_VERTICES};
static BYTE *cloth_meshes[CLOTHS + 2], *cloth_arrays[CLOTHS], *cloth_copies[2][CLOTHS], past_meshes;
static BYTE cloth_node[CLOTH_MESHES + 4], views[OBJECTS], layers[OBJECTS], trackers[OBJECTS], palettes[OBJECTS], *imposter_manager;
// By parity: an overlapped frame's lists are still drawn while the next one's are filled.
static Frame frames[2];
static int updated, drawn;
static volatile LONG overlap;
static int checked[KINDS][2], with_previous[KINDS][2], wrong[KINDS][2], keyed_past, cloths_with_previous, miscounted;
static void (*handoff_callback)(void);

static BOOL there(DWORD object, int frame) {
    return frame >= 0 && (frame + object) % 4 != 3;
}

static BOOL as_imposter(DWORD soldier, int frame) {
    return (frame / 3 + soldier) % 2;
}

static void values(void *out, DWORD count, DWORD object, int frame) {
    for (DWORD k = 0; k < count; k++) ((float *)out)[k] = (float)(frame * 100000 + object * 10000 + k);
}

static BOOL holds(const void *got, DWORD count, DWORD object, int frame) {
    float wanted[MOST_VERTICES];
    values(wanted, count, object, frame);
    return !memcmp(got, wanted, count * sizeof(float));
}

static float imposter_place(DWORD soldier, int frame, int axis) {
    return (float)(frame * frame * 100 * (soldier + 1) + axis);
}

static void check(int kind, BOOL previous, BOOL right) {
    checked[kind][overlap]++, with_previous[kind][overlap] += previous, wrong[kind][overlap] += !right;
}

static void test_log(const char *format, ...) {
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    printf("\n");
}

static const char *no_patch(BYTE *target, const BYTE *expected, const BYTE *replacement, size_t size) {
    (void)target, (void)expected, (void)replacement, (void)size;
    return NULL;
}

static const char *no_hook(BYTE *target, const BYTE *prologue, size_t size, const void *replacement, void **original) {
    (void)target, (void)prologue, (void)size, (void)replacement, (void)original;
    return NULL;
}

static void on_handoff(void (*callback)(void)) {
    handoff_callback = callback;
}

static BYTE __attribute__((thiscall)) present(BYTE *object) {
    (void)object;
    return 0;
}

static DWORD __attribute__((thiscall)) mesh_vertex_count(BYTE *mesh) {
    return *(DWORD *)(mesh + MESH_VERTEX_COUNT);
}

// The engine's add: a record of the mesh's index and the vertices, which the node's record sets on the mesh.
static void __attribute__((thiscall)) add_cloth(BYTE *node, DWORD index, const BYTE *vertices, DWORD count, void *pair) {
    (void)pair;
    if (index > *(DWORD *)(node + CLOTH_MESH_COUNT)) return;
    Frame *frame = &frames[updated & 1];
    if (updated >= COPIED_FROM) vertices = memcpy(cloth_copies[updated & 1][index], vertices, count * CLOTH_VERTEX);
    frame->cloth_items[frame->cloths] = index, frame->cloth_vertices[frame->cloths++] = vertices;
}

static DWORD __attribute__((thiscall)) append_projectile(BYTE *list, BYTE *record, DWORD parallel) {
    (void)list, (void)parallel;
    Frame *frame = &frames[updated & 1];
    memcpy(frame->projectile_records[frame->projectiles], record, sizeof frame->projectile_records[0]);
    return frame->projectiles++;
}

static void *__attribute__((thiscall)) projectile_data(BYTE *list, DWORD id) {
    (void)list;
    return frames[drawn & 1].projectile_records[id] + RIGID_ITEM_INSTANCE;
}

static DWORD __attribute__((thiscall)) append_banner(BYTE *list, BYTE *record, DWORD parallel) {
    (void)list, (void)parallel;
    Frame *frame = &frames[updated & 1];
    memcpy(frame->banner_records[frame->banners], record, BANNER_RECORD_BYTES);
    return frame->banners++;
}

static BYTE *__attribute__((thiscall)) banner_record(BYTE *list, DWORD id) {
    (void)list;
    return frames[drawn & 1].banner_records[id];
}

static void *projectile_vtable[] = {(void *)projectile_data}, *banner_vtable[] = {NULL, (void *)banner_record};
static void **projectile_list = projectile_vtable, **banner_list = banner_vtable;

static DWORD __attribute__((thiscall)) append_pose(BYTE *list, BYTE **palette, DWORD parallel) {
    (void)list, (void)palette, (void)parallel;
    return 0;
}

static DWORD __attribute__((thiscall)) add_imposter(BYTE *manager, DWORD slot, DWORD a2, const float *position, DWORD a4, DWORD a5, DWORD a6, DWORD a7) {
    (void)a2, (void)position, (void)a4, (void)a5, (void)a6, (void)a7;
    return ++*(DWORD *)(manager + IMPOSTER_CURSORS + 8 * slot);
}

static void __attribute__((thiscall)) write_imposter(BYTE *manager, BYTE *entry, DWORD a2, DWORD a3, DWORD a4, DWORD a5) {
    (void)manager, (void)entry, (void)a2, (void)a3, (void)a4, (void)a5;
}

// One of no soldier (OBJECTS) isn't followed.
static void add_imposter_of(DWORD soldier) {
    Frame *frame = &frames[updated & 1];
    float position[3];
    for (int i = 0; i < 3; i++) position[i] = imposter_place(soldier, updated, i);
    frame->imposter_soldiers[frame->imposters++] = soldier;
    imposter_add_hook(imposter_manager, 0, 0, position, 0, 0, 0, 0);
}

static BYTE *palette_of(DWORD soldier, int frame) {
    return &palettes[(soldier + frame) % OBJECTS];
}

// A soldier's draw: his imposter, or his palette and parts, whose previous worlds the update itself writes.
static void __attribute__((thiscall)) draw_soldier(BYTE *display, BYTE *tracker, BYTE *state, DWORD a3, DWORD a4, DWORD a5, DWORD a6) {
    (void)display, (void)state, (void)a3, (void)a4, (void)a5, (void)a6;
    DWORD soldier = (DWORD)(tracker - trackers);
    if (as_imposter(soldier, updated)) {
        add_imposter_of(soldier);
        return;
    }
    BYTE *palette = palette_of(soldier, updated);
    pose_append_hook(NULL, &palette, 0);
    BOOL previous = there(soldier, updated - 1) && !as_imposter(soldier, updated - 1);
    for (DWORD part = soldier * PARTS; part < (soldier + 1) * PARTS; part++) {
        BYTE item[0x200] = {0};
        *(BYTE **)(item + ITEM_MESH) = &past_meshes;
        values(item + ITEM_SKINNED_WORLD, WORLD_BYTES / 4, part, updated);
        values(item + ITEM_RIGID_WORLD, WORLD_BYTES / 4, part, updated);
        note_part(item, ITEM_SKINNED_WORLD, ITEM_RIGID_WORLD);
        check(WORLDS, previous, holds(item + ITEM_RIGID_WORLD, WORLD_BYTES / 4, part, updated - previous));
    }
}

static void update(void) {
    TrackerContext *context = tracker_context();
    Frame *frame = &frames[updated & 1];
    frame->cloths = frame->projectiles = frame->banners = frame->imposters = 0;
    for (DWORD i = 0; i < CLOTHS; i++) {
        if (!there(i, updated)) continue;
        values(cloth_arrays[i], cloth_vertices[i] * CLOTH_VERTEX / 4, i, updated);
        cloth_add(cloth_node, i, cloth_arrays[i], cloth_vertices[i], NULL);
        if (updated >= COPIED_FROM) memset(cloth_arrays[i], 0xff, cloth_vertices[i] * CLOTH_VERTEX);
        cloths_with_previous += there(i, updated - 1);
    }
    cloth_add(cloth_node, CLOTHS + 1, cloth_arrays[0], cloth_vertices[0], NULL);
    miscounted += fsr_counts[FSR_CLOTHS_PREVIOUS] != cloths_with_previous;
    for (DWORD k = 0; k < CLOTH_SLOTS; k++) keyed_past += histories[0]->cloth_keys[k] == &past_meshes;
    *(DWORD *)(imposter_manager + IMPOSTER_CURSORS) = 0;
    if (updated % 4 > 1) add_imposter_of(OBJECTS);
    for (DWORD k = 0; k < OBJECTS; k++) {
        DWORD object = (k + updated) % OBJECTS;
        if (!there(object, updated)) continue;
        context->projectile_view = &views[object], context->projectile_parts = 0;
        for (DWORD part = object * PARTS; part < (object + 1) * PARTS; part++) {
            BYTE record[RIGID_ITEM_INSTANCE + RIGID_INSTANCE_BYTES] = {0};
            values(record + RIGID_ITEM_INSTANCE, RIGID_INSTANCE_BYTES / 4, part, updated);
            frame->projectile_parts[scene_rigid_append((BYTE *)&projectile_list, record, 0)] = part;
        }
        context->projectile_view = NULL;
        context->banner_layers = &layers[object], context->banner_mesh = &past_meshes;
        for (DWORD part = object * PARTS; part < (object + 1) * PARTS; part++) {
            BYTE record[BANNER_RECORD_BYTES] = {0};
            values(record + BANNER_INSTANCE, WORLD_BYTES / 4, part, updated);
            frame->banner_parts[banner_append((BYTE *)&banner_list, record, 0)] = part;
        }
        context->banner_layers = NULL;
        draw_tracker_hook(NULL, &trackers[object], NULL, 0, 0, 0, 0);
    }
}

static void draw_cloth(const Frame *frame, DWORD record) {
    static BYTE out[MOST_VERTICES * CLOTH_VERTEX_WIDE], now[MOST_VERTICES * CLOTH_VERTEX], last[MOST_VERTICES * CLOTH_VERTEX];
    DWORD i = frame->cloth_items[record], floats = cloth_vertices[i] * CLOTH_VERTEX / 4;
    BOOL previous = there(i, drawn - 1), right = TRUE;
    values(now, floats, i, drawn);
    values(last, floats, i, drawn - previous);
    *(const BYTE **)(cloth_meshes[i] + CLOTH_MESH_VERTICES) = frame->cloth_vertices[record];
    InstanceSpan span = {0, CLOTH_VERTEX_WIDE, out};
    cloth_gather(cloth_meshes[i], &span);
    for (DWORD v = 0; v < cloth_vertices[i]; v++)
        right &= !memcmp(out + v * CLOTH_VERTEX_WIDE, now + v * CLOTH_VERTEX, CLOTH_VERTEX) &&
                 !memcmp(out + v * CLOTH_VERTEX_WIDE + CLOTH_VERTEX, last + v * CLOTH_VERTEX, CLOTH_POSITION_BYTES);
    check(drawn < COPIED_FROM ? CLOTH_ARRAYS : CLOTH_COPIES, previous, right);
}

static void draw_instance(int kind, GatherFn gather, void ***list, DWORD id, DWORD bytes, DWORD part) {
    BYTE *mesh = engine + RIGID_MESH_VTABLE_RVA, out[0x100];
    struct {
        DWORD record_size;
        void *vtable, *mesh, *list;
    } gatherer = {bytes + WORLD_BYTES, NULL, &mesh, list};
    InstanceSpan span = {gatherer.record_size, gatherer.record_size, out};
    gather((BYTE *)&gatherer.vtable, &span, &id);
    BOOL previous = there(part / PARTS, drawn - 1);
    check(kind, previous, holds(out, WORLD_BYTES / 4, part, drawn) && holds(out + bytes, WORLD_BYTES / 4, part, drawn - previous));
}

static void draw_bones(DWORD soldier) {
    float bones[TEST_BONES * BONE_BYTES / 4];
    values(bones, sizeof bones / 4, soldier, drawn);
    BOOL previous = there(soldier, drawn - 1) && !as_imposter(soldier, drawn - 1);
    check(BONES, previous, holds(previous_bones(palette_of(soldier, drawn), (BYTE *)bones, TEST_BONES), sizeof bones / 4, soldier, drawn - previous));
}

static void draw_imposter(const Frame *frame, DWORD index) {
    static const DWORD fields[3] = {IMPOSTER_MOVED_X, IMPOSTER_MOVED_Y, IMPOSTER_MOVED_Z};
    BYTE quad[4 * IMPOSTER_VERTEX_SIZE] = {0}, *entry = imposter_manager + IMPOSTER_ENTRIES + index * IMPOSTER_ENTRY_SIZE;
    DWORD soldier = frame->imposter_soldiers[index];
    BOOL previous = soldier < OBJECTS && there(soldier, drawn - 1) && as_imposter(soldier, drawn - 1), right = TRUE;
    *(BYTE **)(entry + IMPOSTER_ENTRY_VERTICES) = quad;
    imposter_writer_hook(imposter_manager, entry, 0, 0, 0, 0);
    for (int i = 0; i < 12; i++) {
        float moved = previous ? imposter_place(soldier, drawn - 1, i % 3) - imposter_place(soldier, drawn, i % 3) : 0;
        right &= *(float *)(quad + i / 3 * IMPOSTER_VERTEX_SIZE + fields[i % 3]) == moved;
    }
    check(IMPOSTERS, previous, right);
}

static void draw(DWORD half) {
    const Frame *frame = &frames[drawn & 1];
    for (DWORD i = half; i < frame->cloths; i += 2) draw_cloth(frame, i);
    for (DWORD i = half; i < frame->projectiles; i += 2)
        draw_instance(PROJECTILES, scene_rigid_gather, &projectile_list, i, RIGID_INSTANCE_BYTES, frame->projectile_parts[i]);
    for (DWORD i = half; i < frame->banners; i += 2) draw_instance(BANNERS, banner_gather, &banner_list, i, BANNER_INSTANCE_BYTES, frame->banner_parts[i]);
    for (DWORD i = half; i < OBJECTS; i += 2)
        if (there(i, drawn) && !as_imposter(i, drawn)) draw_bones(i);
    // The first after the next update, which may not add as many as this frame has.
    for (DWORD i = !half; i < frame->imposters; i += 2) draw_imposter(frame, i);
}

// Against no engine only the histories are really made.
static const char *install(void) {
    static void *no_vtable[GATHERER_VTABLE_ENTRIES];
    static S2Api test_api = {.log_line = test_log, .patch = no_patch, .hook = no_hook, .frames_overlap = &overlap, .on_frame_handoff = on_handoff};
    api = &test_api;
    engine = VirtualAlloc(NULL, RENDER_DEVICE_RVA + 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    *(void ***)(engine + BANNER_GATHERER_VTABLE_IMMEDIATE_RVA) = *(void ***)(engine + RIGID_GATHERER_VTABLE_IMMEDIATE_RVA) = no_vtable;
    const char *error = install_units();
    original_frame_present = present, original_draw_tracker = draw_soldier, original_pose_append = append_pose;
    original_imposter_add = add_imposter, original_imposter_writer = write_imposter;
    original_cloth_add = add_cloth, original_scene_rigid_append = append_projectile, original_banner_append = append_banner;
    fsr_on = TRUE;
    return error;
}

// All within the limit keep their last frame's worlds; the one soldier past it is left alone.
static BOOL limit_holds(void) {
    TrackerContext *context = tracker_context();
    DWORD kept[2] = {0}, followed = 0;
    for (int frame = 0; frame < 2; frame++) {
        next_history();
        for (DWORD soldier = 0; soldier <= soldier_limit; soldier++) {
            context->active = TRUE, context->tracker = (BYTE *)(uintptr_t)((soldier + 1) * 0x200), context->soldier = NULL;
            for (int part = 0; part < SOLDIER_PARTS; part++) {
                BYTE item[0x200] = {0};
                values(item + ITEM_SKINNED_WORLD, WORLD_BYTES / 4, soldier, frame);
                note_part(item, ITEM_SKINNED_WORLD, ITEM_RIGID_WORLD);
                followed += frame && holds(item + ITEM_RIGID_WORLD, WORLD_BYTES / 4, soldier, 0);
            }
            kept[frame] += context->soldier->parts == SOLDIER_PARTS;
        }
    }
    context->active = FALSE;
    printf("test_fsr: a limit of %lu soldiers: %lu and %lu kept, %lu parts with last frame's worlds\n", soldier_limit, kept[0], kept[1], followed);
    return soldier_limit == DEFAULT_SOLDIER_LIMIT && kept[0] == soldier_limit && kept[1] == soldier_limit && followed == soldier_limit * SOLDIER_PARTS;
}

int main(void) {
    static void *mesh_vtable[CLOTH_VERTEX_COUNT_SLOT + 1];
    static BYTE object[4];
    mesh_vtable[CLOTH_VERTEX_COUNT_SLOT] = (void *)mesh_vertex_count;
    for (int i = 0; i < CLOTHS; i++) {
        cloth_meshes[i] = calloc(1, 0x9c);
        *(void **)cloth_meshes[i] = mesh_vtable;
        *(DWORD *)(cloth_meshes[i] + MESH_VERTEX_COUNT) = cloth_vertices[i];
        cloth_arrays[i] = calloc(cloth_vertices[i], CLOTH_VERTEX);
        for (int k = 0; k < 2; k++) cloth_copies[k][i] = calloc(cloth_vertices[i], CLOTH_VERTEX);
    }
    *(BYTE ***)(cloth_node + CLOTH_MESHES) = cloth_meshes;
    *(DWORD *)(cloth_node + CLOTH_MESH_COUNT) = CLOTHS;
    cloth_meshes[CLOTHS] = cloth_meshes[CLOTHS + 1] = &past_meshes;
    imposter_manager = calloc(1, IMPOSTER_ENTRIES + (OBJECTS + 1) * IMPOSTER_ENTRY_SIZE);
    read_settings();
    const char *error = install();
    if (error || !handoff_callback) {
        printf("test_fsr: FAILED: %s\n", error ? error : "the histories don't follow the handoff");
        return 1;
    }
    MEMORY_BASIC_INFORMATION third;
    for (updated = 0; updated < FRAMES; updated++) {
        drawn = updated - 1;
        if (overlap) draw(0);
        update();
        if (overlap) draw(1), frame_present_hook(object);
        if (updated == COPIED_FROM) VirtualQuery(histories[2], &third, sizeof third);
        overlap = (updated >= 16 && updated < 28) || (updated >= 36 && updated < 47);
        if (overlap) {
            handoff_callback();
        } else {
            drawn = updated;
            draw(0), draw(1), frame_present_hook(object);
        }
    }
    BOOL failed = FALSE;
    for (int mode = 0; mode < 2; mode++)
        for (int kind = mode ? CLOTH_COPIES : CLOTH_ARRAYS; kind < KINDS; kind++) {
            printf("test_fsr: frames %s: %s: %d drawn, %d of them with last frame's values, %d wrong\n", mode ? "overlapped" : "in turn", kinds[kind],
                   checked[kind][mode], with_previous[kind][mode], wrong[kind][mode]);
            failed |= wrong[kind][mode] || !with_previous[kind][mode];
        }
    printf("test_fsr: %d cloths found in the frame before, miscounted in %d frames\n", cloths_with_previous, miscounted);
    printf("test_fsr: a cloth past the node's meshes keyed in %d frames\n", keyed_past);
    printf("test_fsr: a history is %u bytes, the third %s before frames overlap\n", (unsigned)history_bytes(),
           third.State == MEM_RESERVE ? "only reserved" : "in memory");
    failed |= miscounted || keyed_past || third.State != MEM_RESERVE || !limit_holds();
    printf("%s\n", failed ? "test_fsr: FAILED" : "test_fsr: passed");
    return failed;
}
