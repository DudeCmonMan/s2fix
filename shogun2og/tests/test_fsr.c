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
// The rigid models' draws: each kind's are MODELS of three parts, the last two of one mesh; the first is culled at times.
#define MODELS 4
#define MODEL_PARTS 3
#define TRADER_BYTES 0x18
#define CARRIAGE_BYTES 0x2c
#define SHELL_BYTES 0x40
#define BUILDING_BYTES 0x124
#define GUN_BYTES 0x44

enum { CLOTH_ARRAYS, CLOTH_COPIES, BANNERS, WORLDS, BONES, IMPOSTERS, PROJECTILES, TRADER_MODELS, CARTS, CARRIAGES, SHELLS, BUILDINGS, SIEGE_GUNS, GUNS, MARKERS, SHIPS, SAILS, KINDS };
#define MODEL_KINDS (SHIPS - PROJECTILES)
#define SHIP_COUNT 6
#define SHIP_PARTS 60
#define FIRST_SHIP_PART (MODEL_KINDS * MODELS * MODEL_PARTS)
#define ALL_PARTS (FIRST_SHIP_PART + SHIP_COUNT * SHIP_PARTS)
#define SAIL_COUNT 3
#define SAIL_VERTICES 60
static const char *const kinds[KINDS] = {"cloths, the arrays drawn", "cloths, copies drawn", "banners", "soldiers' parts", "soldiers' bones", "imposters",
                                         "projectiles' parts", "traders' parts", "traders' carts' parts", "carriages' parts", "shells' parts",
                                         "buildings' parts", "siege guns' parts", "guns' parts", "placement markers' parts", "ships' parts", "sails and symbols"};
typedef struct {
    DWORD cloths, cloth_items[CLOTHS], rigid_items, rigid_parts[ALL_PARTS], banners, banner_parts[OBJECTS * PARTS];
    DWORD imposters, imposter_soldiers[OBJECTS + 1];
    const BYTE *cloth_vertices[CLOTHS];
    BYTE rigid_records[ALL_PARTS][RIGID_ITEM_INSTANCE + RIGID_INSTANCE_BYTES], banner_records[OBJECTS * PARTS][BANNER_RECORD_BYTES];
} Frame;

static const DWORD cloth_vertices[CLOTHS] = {6, 48, MOST_VERTICES};
static BYTE *cloth_meshes[CLOTHS + 2], *cloth_arrays[CLOTHS], *cloth_copies[2][CLOTHS], past_meshes;
static BYTE cloth_node[CLOTH_MESHES + 4], layers[OBJECTS], trackers[OBJECTS], palettes[OBJECTS], *imposter_manager;
// By parity: an overlapped frame's lists are still drawn while the next one's are filled.
static Frame frames[2];
static int updated, drawn;
static volatile LONG overlap;
static int checked[KINDS][2], with_previous[KINDS][2], wrong[KINDS][2], keyed_past, cloths_with_previous, miscounted, repeated;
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

static void on_reset(void (*before)(void), void (*after)(void)) {
    (void)before, (void)after;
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

static DWORD __attribute__((thiscall)) append_rigid(BYTE *list, BYTE *record, DWORD parallel) {
    (void)list, (void)parallel;
    Frame *frame = &frames[updated & 1];
    DWORD id = (DWORD)InterlockedIncrement((volatile LONG *)&frame->rigid_items) - 1;
    memcpy(frame->rigid_records[id], record, sizeof frame->rigid_records[0]);
    return id;
}

static void *__attribute__((thiscall)) rigid_data(BYTE *list, DWORD id) {
    (void)list;
    return frames[drawn & 1].rigid_records[id] + RIGID_ITEM_INSTANCE;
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

static void *rigid_list_vtable[] = {(void *)rigid_data}, *banner_vtable[] = {NULL, (void *)banner_record};
static void **rigid_list = rigid_list_vtable, **banner_list = banner_vtable;

static BYTE views[MODELS], trade_display[0x200], traders[MODELS * TRADER_BYTES], train[0x80], carriages[MODELS * CARRIAGE_BYTES], shells[MODELS * SHELL_BYTES],
    buildings[MODELS * BUILDING_BYTES], siege_guns[MODELS * GUN_BYTES], guns[MODELS];

static DWORD model_number(int kind, DWORD k) {
    return (kind - PROJECTILES) * MODELS + k;
}

static BOOL model_there(DWORD model, int frame) {
    return frame >= 0 && (frame + model) % 7 != 3;
}

static BOOL culled(DWORD part, int frame) {
    return part % MODEL_PARTS == 0 && (frame + part / MODEL_PARTS) % 5 == 0;
}

static BOOL train_stands(int frame) {
    return frame % 6 == 2;
}

// A model's parts as the engine's draw appends them, whoever called it.
static void append_model(DWORD model) {
    for (DWORD part = model * MODEL_PARTS; part < (model + 1) * MODEL_PARTS; part++) {
        if (culled(part, updated)) continue;
        BYTE record[RIGID_ITEM_INSTANCE + RIGID_INSTANCE_BYTES] = {0};
        *(DWORD *)record = 7 + (part % MODEL_PARTS > 0) + 2 * (model / MODELS == CARTS - PROJECTILES);
        values(record + RIGID_ITEM_INSTANCE, RIGID_INSTANCE_BYTES / 4, part, updated);
        frames[updated & 1].rigid_parts[scene_rigid_append((BYTE *)&rigid_list, record, 0)] = part;
    }
}

static void __attribute__((thiscall)) draw_projectile(BYTE *view, DWORD model) {
    miscounted += model != model_number(PROJECTILES, view - views);
    append_model(model);
}

// The model handles below are the test's numbers, but for the traders' two models.
static BYTE __attribute__((thiscall)) draw_trader(BYTE *display, BYTE *model, float size, float distance, float time, BYTE *segment, BYTE *shroud) {
    miscounted += display != trade_display || size != 1 || distance != 2 || segment != traders || shroud != views;
    append_model(model_number(model == display + 0x110 ? CARTS : TRADER_MODELS, (DWORD)time));
    return 1;
}

static void __attribute__((thiscall)) draw_carriage(BYTE *system, DWORD model, const float *world, BYTE *cull, BYTE *param) {
    miscounted += system != train || world != (const float *)views || cull != trackers || param != layers;
    append_model(model);
}

static void __attribute__((thiscall)) draw_shell(BYTE *display, BYTE *system, DWORD *shell, float time) {
    miscounted += display != train || system != trade_display || time != 3;
    append_model(model_number(SHELLS, *shell));
}

// The first building holds the second, as a building's own do.
static void __attribute__((thiscall)) draw_building(BYTE *display, BYTE *building, BYTE *system, BYTE *effects, BYTE *cull) {
    DWORD k = (DWORD)(building - buildings) / BUILDING_BYTES;
    if (k == 0 && model_there(model_number(BUILDINGS, 1), updated)) building_draw(display, buildings + BUILDING_BYTES, system, effects, cull);
    if (model_there(model_number(BUILDINGS, k), updated)) append_model(model_number(BUILDINGS, k));
}

static void __attribute__((thiscall)) draw_rigid_model(BYTE *node, DWORD model, const float *world, BYTE *cull, BYTE *pose, BYTE *param, DWORD parallel) {
    miscounted += *(void ***)node != rigid_list_vtable + 1 && (!world || cull != views || pose != trackers || param != layers || parallel);
    append_model(model);
}

static void __attribute__((thiscall)) draw_rigid_batch(BYTE *node, DWORD count, const DWORD *models, const DWORD *worlds, BYTE *pose, const DWORD (*states)[2]) {
    miscounted += node != train || pose != views;
    for (DWORD i = 0; i < count; i++) {
        miscounted += *(DWORD *)(uintptr_t)(worlds[2] + i * WORLD_BYTES) != models[i] || states[i][0] != models[i];
        append_model(models[i]);
    }
}

// Calls a stub with the registers and the stack its call site has; answers how much of the stack it took back.
typedef struct {
    const void *stub, *ecx;
    DWORD eax, edi, saved, popped, stack[0x80];
} SiteCall;

static DWORD call_site(SiteCall *call) {
    DWORD answer;
    __asm__ volatile("mov %%esp, 16(%%ebx)\n sub $0x200, %%esp\n lea 24(%%ebx), %%esi\n mov %%esp, %%edi\n mov $0x80, %%ecx\n rep movsl\n"
                     "mov 4(%%ebx), %%ecx\n mov 8(%%ebx), %%eax\n mov 12(%%ebx), %%edi\n call *(%%ebx)\n"
                     "mov %%esp, %%ecx\n mov 16(%%ebx), %%esp\n sub %%esp, %%ecx\n add $0x200, %%ecx\n mov %%ecx, 20(%%ebx)"
                     : "=a"(answer)
                     : "b"(call)
                     : "ecx", "edx", "esi", "edi", "memory", "cc", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7");
    return answer;
}

#define POINTER(p) ((DWORD)(uintptr_t)(p))

static DWORD float_bits(float value) {
    DWORD bits;
    memcpy(&bits, &value, 4);
    return bits;
}

static void draw_trader_of(DWORD k, BYTE *model) {
    SiteCall call = {trader_draw_stub, trade_display, 0, k * 3, 0, 0,
                     {POINTER(model), float_bits(1), float_bits(2), float_bits((float)k), POINTER(traders), POINTER(views)}};
    miscounted += (call_site(&call) & 0xff) != 1 || call.popped != 0x18;
}

static void draw_model(int kind, DWORD k) {
    static void *node_vtable[RIGID_DRAW_SLOT + 1];
    static void **node = node_vtable;
    DWORD model = model_number(kind, k);
    node_vtable[RIGID_DRAW_SLOT] = (void *)draw_rigid_model;
    if (kind == BUILDINGS) {
        // While the camera stands still the engine draws what it kept of the buildings.
        if (updated % 4 < 2) {
            if (k != 1) building_draw(train, buildings + k * BUILDING_BYTES, trade_display, views, layers);
            return;
        }
        BYTE *cached[5] = {[4] = buildings + k * BUILDING_BYTES};
        if (!model_there(model, updated)) return;
        SiteCall call = {cached_building_stub, &node, model, 0, 0, 0, {0, POINTER(cached), POINTER(views), POINTER(trackers), POINTER(layers), 0}};
        call.stack[10] = POINTER(cached);
        call_site(&call);
        miscounted += call.popped != 0x18;
        return;
    }
    if (!model_there(model, updated)) return;
    if (kind == PROJECTILES) projectile_draw(&views[k], model);
    if (kind == TRADER_MODELS) draw_trader_of(k, trade_display);
    if (kind == CARTS) draw_trader_of(k, trade_display + 0x110);
    if (kind == CARRIAGES) {
        SiteCall call = {carriage_draw_stub, train, 0, k * CARRIAGE_BYTES, 0, 0, {model, POINTER(views), POINTER(trackers), POINTER(layers)}};
        *(float *)(train + 0x64) = train_stands(updated) ? 0 : 5;
        call.stack[(0x14c - 4) / 4] = POINTER(carriages), call.stack[(0x170 - 4) / 4] = POINTER(train);
        call_site(&call);
        miscounted += call.popped != 0x10;
    }
    if (kind == SHELLS) {
        // Each frame another place in the array, as shells before it land.
        DWORD *shell = (DWORD *)(shells + (k + updated) % MODELS * SHELL_BYTES);
        *shell = k;
        shell_draw(train, trade_display, shell, 3);
    }
    if (kind == SIEGE_GUNS) {
        DWORD handle[2] = {0, model};
        SiteCall call = {siege_gun_stub, &node, POINTER(handle), 0, 0, 0,
                         {0, POINTER(siege_guns + k * GUN_BYTES + 4), POINTER(views), POINTER(trackers), POINTER(layers), 0}};
        call_site(&call);
        miscounted += call.popped != 0x18;
    }
}

// Alone or as one batch; a batch nobody told the worlds of is the engine's.
static void draw_guns(void) {
    DWORD models[MODELS], states[MODELS][2], count = 0;
    float worlds[MODELS][12];
    for (DWORD n = 0; n < MODELS; n++) {
        DWORD k = (n + updated) % MODELS, model = model_number(GUNS, k);
        if (!model_there(model, updated)) continue;
        if (updated % 3 == 0) {
            draw_tracker_hook(NULL, &guns[k], NULL, 0, 0, 0, 0);
            continue;
        }
        record_tracker(&guns[k]);
        models[count] = states[count][0] = model;
        memcpy(worlds[count++], &model, 4);
    }
    if (updated % 3 == 0) return;
    DWORD array[3] = {0, 0, POINTER(worlds)};
    rigid_batch(train, count, models, array, views, (const DWORD(*)[2])states);
}

// The list is made again elsewhere each frame, as the engine makes it: a formation (a facing arrow, a group per unit), then a
// loose group. The first unit loses soldiers nobody sees, the second its whole group.
#define MARKER_UNIT_BYTES 0x40
static BYTE marker_list[4], marked_units[3 * MARKER_UNIT_BYTES], *groups[8][4];

static void draw_marker(DWORD k) {
    if (model_there(model_number(MARKERS, k), updated)) append_model(model_number(MARKERS, k));
}

static float *__attribute__((thiscall)) position_of(BYTE *marker, float *out) {
    miscounted += marker != (BYTE *)groups || out != (float *)views;
    return out;
}

// Each entry's position is asked before it is culled.
static void marker_entry(DWORD k) {
    miscounted += marker_position((BYTE *)groups, (float *)views) != (float *)views;
    if (k < MODELS) draw_marker(k);
}

static void __attribute__((thiscall)) draw_soldier_markers(BYTE *display, BYTE *group) {
    DWORD unit = (DWORD)(*(BYTE **)(group + SOLDIER_MARKERS_UNIT) - marked_units) / MARKER_UNIT_BYTES;
    miscounted += display != train;
    if (unit == 0)
        for (int lost = updated % 3; lost < 3; lost++) marker_entry(MODELS);
    if (unit == 1) marker_entry(MODELS);
    if (unit == 2) marker_entry(1), marker_entry(2), marker_entry(3);
}

static void draw_group(DWORD unit) {
    BYTE **group = groups[(unit + updated) % 8];
    group[SOLDIER_MARKERS_UNIT / 4] = marked_units + unit * MARKER_UNIT_BYTES;
    soldier_markers_draw(train, (BYTE *)group);
}

static void __attribute__((thiscall)) draw_markers(BYTE *list, BYTE *display, DWORD flag) {
    miscounted += list != marker_list || display != train || flag != 1;
    draw_marker(0);
    draw_group(0);
    if (updated % 4) draw_group(1);
    draw_group(2);
}

// Up to 1500 m out, slightly off unit length as the engine's are. The second matrix is the crew's;
// a third of the parts are at the ship's own.
static void ship_place(DWORD ship, DWORD order, int frame, float *m) {
    float yaw = frame * 0.03f + ship, roll = sinf(frame * 0.2f + ship + order * 0.05f) * 0.1f, size = 1 + 0.0004f * (float)(frame % 3);
    float place[12] = {cosf(yaw) * cosf(roll), -sinf(roll) * cosf(yaw), sinf(yaw), 250.0f * ship + frame * 0.4f,
                       sinf(roll), cosf(roll), 0, 0.3f * sinf(frame * 0.3f),
                       -sinf(yaw) * cosf(roll), sinf(yaw) * sinf(roll), cosf(yaw), -1500 + frame * 0.2f};
    for (int i = 0; i < 12; i++) m[i] = i % 4 == 3 ? place[i] : place[i] * size;
}

static void on_ship(const float *m, const float *part, float *out) {
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++) out[4 * r + c] = m[4 * r] * part[c] + m[4 * r + 1] * part[4 + c] + m[4 * r + 2] * part[8 + c] + (c == 3 ? m[4 * r + 3] : 0);
}

static void ship_part(DWORD ship, DWORD part, int frame, float *world) {
    float m[12], turn = part * 0.7f;
    float local[12] = {cosf(turn), 0, sinf(turn), part % 6 - 3.0f, 0, 1, 0, part % 4 * 2.0f, -sinf(turn), 0, cosf(turn), part * 0.5f - 15};
    ship_place(ship, part >= SHIP_PARTS / 2, frame, m);
    if (part % 3) on_ship(m, local, world);
    else memcpy(world, m, WORLD_BYTES);
}

static float *__attribute__((thiscall)) make_matrix(float *out, const float *quaternion, const float *position) {
    (void)position;
    return memcpy(out, quaternion, WORLD_BYTES);
}

static BYTE ships[SHIP_COUNT];

// The engine's workers draw several ships at once; each part may be culled.
static void __attribute__((thiscall)) draw_ship(BYTE *display, BYTE *ship, DWORD a2, DWORD parallel) {
    DWORD number = (DWORD)(ship - ships);
    if (display != train || a2 != 1 || parallel != 1) InterlockedIncrement((volatile LONG *)&miscounted);
    for (DWORD part = 0; part < SHIP_PARTS; part++) {
        float place[12], out[12];
        if (part % (SHIP_PARTS / 2) == 0) ship_place(number, part > 0, updated, place), ship_matrix(out, place, NULL);
        if ((part * 7 + number + updated) % 5 == 0) continue;
        BYTE record[RIGID_ITEM_INSTANCE + RIGID_INSTANCE_BYTES] = {5};
        ship_part(number, part, updated, (float *)(record + RIGID_ITEM_INSTANCE));
        frames[updated & 1].rigid_parts[scene_rigid_append((BYTE *)&rigid_list, record, 1)] = FIRST_SHIP_PART + number * SHIP_PARTS + part;
    }
}

static DWORD WINAPI ship_worker(void *first) {
    for (DWORD ship = (DWORD)(uintptr_t)first; ship < SHIP_COUNT; ship += 3)
        if (model_there(ship, updated)) ship_draw(train, &ships[ship], 1, 1);
    return 0;
}

static void draw_ships(void) {
    HANDLE workers[3];
    for (DWORD i = 0; i < 3; i++) workers[i] = CreateThread(NULL, 0, ship_worker, (void *)(uintptr_t)i, 0, NULL);
    WaitForMultipleObjects(3, workers, TRUE, INFINITE);
    for (int i = 0; i < 3; i++) CloseHandle(workers[i]);
}

static BYTE *sail_meshes[2][SAIL_COUNT], sail_node[SAIL_SYMBOL_MESH_COUNT + 8];
static float sail_vertices[2][SAIL_COUNT][SAIL_VERTICES * SAIL_SYMBOL_VERTEX / 4];

static void __attribute__((thiscall)) add_sail(BYTE *node, DWORD index, DWORD handle, const float *world, const BYTE *vertices, DWORD count, void *pair) {
    (void)world, (void)pair;
    BOOL symbol = handle == 2;
    *(const BYTE **)(sail_meshes[symbol][index] + (symbol ? SAIL_SYMBOL_MESH_VERTICES : SAIL_MESH_VERTICES)) = vertices;
    miscounted += node != sail_node || count != SAIL_VERTICES;
}

static void sail_point(DWORD sail, DWORD vertex, int frame, float *world) {
    float m[12], p[12] = {[3] = vertex * 0.1f, [7] = sinf(vertex + frame * 0.5f), [11] = vertex * 0.05f}, out[12];
    ship_place(sail, 0, frame, m);
    on_ship(m, p, out);
    for (int i = 0; i < 3; i++) world[i] = out[4 * i + 3];
}

static BOOL near_enough(const float *got, const float *wanted, int count, float most) {
    BOOL right = TRUE;
    for (int i = 0; i < count; i++) right &= fabsf(got[i] - wanted[i]) <= most;
    return right;
}

// Drawn only in turn: at sea frames never overlap.
static void add_sails(void) {
    for (DWORD sail = 0; sail < SAIL_COUNT; sail++) {
        if (!there(sail, updated)) continue;
        for (int symbol = 0; symbol < 2; symbol++) {
            float world[12], *out = sail_vertices[symbol][sail];
            DWORD floats = (symbol ? SAIL_SYMBOL_VERTEX : SAIL_VERTEX) / 4;
            for (DWORD v = 0; v < SAIL_VERTICES; v++) {
                float vertex[SAIL_SYMBOL_VERTEX / 4] = {v * 0.1f, sinf(v + updated * 0.5f), v * 0.05f, v, 7, sail, updated, 3, 2, 1, v, v, v};
                memcpy(out + v * floats, vertex, floats * 4);
            }
            ship_place(sail, 0, updated, world);
            (symbol ? sail_symbol_add : sail_add)(sail_node, sail, symbol ? 2 : 1, world, (BYTE *)out, SAIL_VERTICES, NULL);
        }
    }
}

static void draw_sails(void) {
    static float out[SAIL_VERTICES * (SAIL_SYMBOL_VERTEX + CLOTH_POSITION_BYTES) / 4];
    for (DWORD sail = 0; sail < SAIL_COUNT; sail++) {
        if (!there(sail, drawn)) continue;
        for (int symbol = 0; symbol < 2; symbol++) {
            BOOL previous = there(sail, drawn - 1), right = TRUE;
            DWORD floats = (symbol ? SAIL_SYMBOL_VERTEX : SAIL_VERTEX) / 4;
            InstanceSpan span = {0, floats * 4 + CLOTH_POSITION_BYTES, (BYTE *)out};
            (symbol ? sail_symbol_gather : sail_gather)(sail_meshes[symbol][sail], &span);
            for (DWORD v = 0; v < SAIL_VERTICES; v++) {
                float wanted[3];
                sail_point(sail, v, drawn - previous, wanted);
                right &= !memcmp(out + v * (floats + 3), sail_vertices[symbol][sail] + v * floats, floats * 4) && near_enough(out + v * (floats + 3) + floats, wanted, 3, 0.001f);
            }
            check(SAILS, previous, right);
        }
    }
}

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
    if (tracker >= guns && tracker < guns + MODELS) {
        append_model(model_number(GUNS, tracker - guns));
        return;
    }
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
    frame->cloths = frame->rigid_items = frame->banners = frame->imposters = 0;
    for (DWORD i = 0; i < CLOTHS; i++) {
        if (!there(i, updated)) continue;
        values(cloth_arrays[i], cloth_vertices[i] * CLOTH_VERTEX / 4, i, updated);
        cloth_add(cloth_node, i, cloth_arrays[i], cloth_vertices[i], NULL);
        if (updated >= COPIED_FROM) memset(cloth_arrays[i], 0xff, cloth_vertices[i] * CLOTH_VERTEX);
        cloths_with_previous += there(i, updated - 1);
    }
    cloth_add(cloth_node, CLOTHS + 1, cloth_arrays[0], cloth_vertices[0], NULL);
    miscounted += fsr_counts[FSR_CLOTHS_PREVIOUS] != cloths_with_previous;
    add_sails();
    cloths_with_previous = fsr_counts[FSR_CLOTHS_PREVIOUS];
    for (DWORD k = 0; k < CLOTH_SLOTS; k++) keyed_past += histories[0]->cloth_keys[k] == &past_meshes;
    *(DWORD *)(imposter_manager + IMPOSTER_CURSORS) = 0;
    if (updated % 4 > 1) add_imposter_of(OBJECTS);
    for (DWORD k = 0; k < OBJECTS; k++) {
        DWORD object = (k + updated) % OBJECTS;
        if (!there(object, updated)) continue;
        context->banner_layers = &layers[object], context->banner_mesh = &past_meshes;
        for (DWORD part = object * PARTS; part < (object + 1) * PARTS; part++) {
            BYTE record[BANNER_RECORD_BYTES] = {0};
            values(record + BANNER_INSTANCE, WORLD_BYTES / 4, part, updated);
            frame->banner_parts[banner_append((BYTE *)&banner_list, record, 0)] = part;
        }
        context->banner_layers = NULL;
        draw_tracker_hook(NULL, &trackers[object], NULL, 0, 0, 0, 0);
    }
    for (int kind = PROJECTILES; kind < GUNS; kind++)
        for (DWORD k = 0; k < MODELS; k++) draw_model(kind, (k + updated) % MODELS);
    draw_guns();
    markers_draw(marker_list, train, 1);
    miscounted += context->model != NULL;
    draw_ships();
    for (DWORD i = 0; i < MODEL_SLOTS; i++) {
        const ModelPart *part = histories[0]->by_world[i] ? &histories[0]->model_parts[histories[0]->by_world[i] - 1] : NULL;
        repeated += part && previous_world(histories[0], part->world) != part->previous;
    }
}

static void draw_cloth(const Frame *frame, DWORD record) {
    static BYTE out[MOST_VERTICES * (CLOTH_VERTEX + CLOTH_POSITION_BYTES)], now[MOST_VERTICES * CLOTH_VERTEX], last[MOST_VERTICES * CLOTH_VERTEX];
    DWORD i = frame->cloth_items[record], floats = cloth_vertices[i] * CLOTH_VERTEX / 4;
    BOOL previous = there(i, drawn - 1), right = TRUE;
    values(now, floats, i, drawn);
    values(last, floats, i, drawn - previous);
    *(const BYTE **)(cloth_meshes[i] + CLOTH_MESH_VERTICES) = frame->cloth_vertices[record];
    InstanceSpan span = {0, (CLOTH_VERTEX + CLOTH_POSITION_BYTES), out};
    cloth_gather(cloth_meshes[i], &span);
    for (DWORD v = 0; v < cloth_vertices[i]; v++)
        right &= !memcmp(out + v * (CLOTH_VERTEX + CLOTH_POSITION_BYTES), now + v * CLOTH_VERTEX, CLOTH_VERTEX) &&
                 !memcmp(out + v * (CLOTH_VERTEX + CLOTH_POSITION_BYTES) + CLOTH_VERTEX, last + v * CLOTH_VERTEX, CLOTH_POSITION_BYTES);
    check(drawn < COPIED_FROM ? CLOTH_ARRAYS : CLOTH_COPIES, previous, right);
}

static void gather_one(GatherFn gather, void ***list, DWORD id, DWORD bytes, BYTE *out) {
    struct {
        DWORD record_size;
        void *vtable, *mesh, *list;
    } gatherer = {bytes + WORLD_BYTES, NULL, NULL, list};
    InstanceSpan span = {gatherer.record_size, gatherer.record_size, out};
    gather((BYTE *)&gatherer.vtable, &span, &id);
}

static void draw_instance(int kind, GatherFn gather, void ***list, DWORD id, DWORD bytes, DWORD part, BOOL previous) {
    BYTE out[0x100];
    gather_one(gather, list, id, bytes, out);
    check(kind, previous, holds(out, WORLD_BYTES / 4, part, drawn) && holds(out + bytes, WORLD_BYTES / 4, part, drawn - previous));
}

static void draw_rigid(const Frame *frame, DWORD id) {
    DWORD part = frame->rigid_parts[id], model = part / MODEL_PARTS;
    if (part >= FIRST_SHIP_PART) {
        DWORD ship = (part - FIRST_SHIP_PART) / SHIP_PARTS;
        BOOL previous = model_there(ship, drawn - 1);
        BYTE out[RIGID_INSTANCE_BYTES + WORLD_BYTES];
        float now[12], last[12];
        ship_part(ship, (part - FIRST_SHIP_PART) % SHIP_PARTS, drawn, now), ship_part(ship, (part - FIRST_SHIP_PART) % SHIP_PARTS, drawn - previous, last);
        gather_one(scene_rigid_gather, &rigid_list, id, RIGID_INSTANCE_BYTES, out);
        check(SHIPS, previous, !memcmp(out, now, WORLD_BYTES) && near_enough((float *)(out + RIGID_INSTANCE_BYTES), last, 12, 0.001f));
        return;
    }
    int kind = PROJECTILES + model / MODELS;
    BOOL previous = model_there(model, drawn - 1) && !culled(part, drawn - 1);
    if (kind == CARRIAGES) previous &= !train_stands(drawn) && !train_stands(drawn - 1);
    draw_instance(kind, scene_rigid_gather, &rigid_list, id, RIGID_INSTANCE_BYTES, part, previous);
}

// Each frame's place names the soldier and the frame.
static void draw_bones(DWORD soldier) {
    BOOL previous = there(soldier, drawn - 1) && !as_imposter(soldier, drawn - 1);
    const BonePlace *place = previous_place(palette_of(soldier, drawn), (BonePlace){soldier, drawn, TEST_BONES}, TRUE);
    check(BONES, previous, previous ? place && place->slice == soldier && place->row == (DWORD)drawn - 1 : !place);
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
    for (DWORD i = half; i < frame->rigid_items; i += 2) draw_rigid(frame, i);
    for (DWORD i = half; i < frame->banners; i += 2)
        draw_instance(BANNERS, banner_gather, &banner_list, i, BANNER_INSTANCE_BYTES, frame->banner_parts[i], there(frame->banner_parts[i] / PARTS, drawn - 1));
    for (DWORD i = half; i < OBJECTS; i += 2)
        if (there(i, drawn) && !as_imposter(i, drawn)) draw_bones(i);
    // The first after the next update, which may not add as many as this frame has.
    for (DWORD i = !half; i < frame->imposters; i += 2) draw_imposter(frame, i);
}

static void jump(DWORD rva, const void *target) {
    DWORD offset = POINTER(target) - POINTER(engine + rva + 5);
    engine[rva] = 0xe9;
    memcpy(engine + rva + 1, &offset, 4);
}

// Against no engine only the histories are really made.
static const char *install(void) {
    static void *no_vtable[GATHERER_VTABLE_ENTRIES];
    static S2Api test_api = {.log_line = test_log, .patch = no_patch, .hook = no_hook, .frames_overlap = &overlap, .on_frame_handoff = on_handoff,
                             .on_graphics_reset = on_reset};
    api = &test_api;
    engine = VirtualAlloc(NULL, RENDER_DEVICE_RVA + 4, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    *(void ***)(engine + BANNER_GATHERER_VTABLE_IMMEDIATE_RVA) = *(void ***)(engine + RIGID_GATHERER_VTABLE_IMMEDIATE_RVA) = no_vtable;
    jump(PROJECTILE_DRAW_RVA, draw_projectile), jump(TRADER_DRAW_RVA, draw_trader), jump(CARRIAGE_DRAW_RVA, draw_carriage), jump(SHELL_DRAW_RVA, draw_shell);
    jump(MARKERS_DRAW_RVA, draw_markers), jump(SOLDIER_MARKERS_DRAW_RVA, draw_soldier_markers);
    jump(MARKER_POSITION_RVA, position_of);
    jump(SHIP_DRAW_RVA, draw_ship), jump(QUATERNION_MATRIX_RVA, make_matrix);
    *(BYTE **)(trade_display + 0x9c) = traders;
    const char *error = install_units();
    original_frame_present = present, original_draw_tracker = draw_soldier, original_pose_append = append_pose;
    original_imposter_add = add_imposter, original_imposter_writer = write_imposter;
    original_cloth_add = add_cloth, original_scene_rigid_append = append_rigid, original_banner_append = append_banner;
    original_building_draw = draw_building, original_rigid_batch = draw_rigid_batch;
    original_sail_add = original_sail_symbol_add = add_sail;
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
    for (int k = 0; k < 2 * SAIL_COUNT; k++) {
        BYTE *mesh = sail_meshes[k / SAIL_COUNT][k % SAIL_COUNT] = calloc(1, 0x9c);
        *(void **)mesh = mesh_vtable;
        *(DWORD *)(mesh + MESH_VERTEX_COUNT) = SAIL_VERTICES;
    }
    *(DWORD *)(sail_node + SAIL_MESH_COUNT) = *(DWORD *)(sail_node + SAIL_SYMBOL_MESH_COUNT) = SAIL_COUNT;
    *(BYTE ***)(sail_node + SAIL_MESH_COUNT + 4) = sail_meshes[0], *(BYTE ***)(sail_node + SAIL_SYMBOL_MESH_COUNT + 4) = sail_meshes[1];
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
            draw(0), draw(1), draw_sails(), frame_present_hook(object);
        }
    }
    BOOL failed = FALSE;
    for (int mode = 0; mode < 2; mode++)
        for (int kind = mode ? CLOTH_COPIES : CLOTH_ARRAYS; kind < KINDS; kind++) {
            printf("test_fsr: frames %s: %s: %d drawn, %d of them with last frame's values, %d wrong\n", mode ? "overlapped" : "in turn", kinds[kind],
                   checked[kind][mode], with_previous[kind][mode], wrong[kind][mode]);
            failed |= wrong[kind][mode] || (!with_previous[kind][mode] && !(mode && kind == SAILS));
        }
    printf("test_fsr: %d cloths found in the frame before, miscounted in %d frames\n", cloths_with_previous, miscounted);
    printf("test_fsr: %d worlds entered more than once\n", repeated);
    printf("test_fsr: a cloth past the node's meshes keyed in %d frames\n", keyed_past);
    printf("test_fsr: a history is %u bytes, the third %s before frames overlap\n", (unsigned)history_bytes(),
           third.State == MEM_RESERVE ? "only reserved" : "in memory");
    failed |= miscounted || repeated || keyed_past || third.State != MEM_RESERVE || !limit_holds();
    printf("%s\n", failed ? "test_fsr: FAILED" : "test_fsr: passed");
    return failed;
}
