#define COBJMACROS
#include <windows.h>
#include <d3d11.h>

// Each bone row's link, followed through the array the shaders are bound to, must give the soldier's own bones of the
// frame before, and be none exactly when he has none there. The module's maps and textures pass through the test: a map
// starts as garbage, and only the arrays can be refused.
static HRESULT map_texture(ID3D11DeviceContext *context, ID3D11Resource *texture, UINT index, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE *mapped);
static void unmap_texture(ID3D11DeviceContext *context, ID3D11Resource *texture, UINT index);
static HRESULT create_texture(ID3D11Device *device, const D3D11_TEXTURE2D_DESC *desc, const D3D11_SUBRESOURCE_DATA *data, ID3D11Texture2D **texture);
#undef ID3D11DeviceContext_Map
#undef ID3D11DeviceContext_Unmap
#undef ID3D11Device_CreateTexture2D
#define ID3D11DeviceContext_Map map_texture
#define ID3D11DeviceContext_Unmap unmap_texture
#define ID3D11Device_CreateTexture2D create_texture
#include "modules/fsr.c"

#define FRAMES 240
#define MOST_TEXTURES 5
#define MOST_ROWS 1024
#define MOST_POSES (MOST_TEXTURES * MOST_ROWS)
#define SOLDIERS 4500
#define UI_MODELS 300
#define MOST_TEST_BONES 90
#define KEPT_BONES 85
#define ROW_BYTES 4096
#define WRITE_PITCH (ROW_BYTES + 64)
#define GARBAGE 0x7f

typedef struct {
    DWORD unread, bones;
    const DWORD *data;
    DWORD values[MOST_TEST_BONES * BONE_BYTES / 4];
} Palette;
typedef struct {
    Palette *palette;
    int soldier, k;
} Pose;
// A frame's poses and each soldier's own palettes; an overlapped frame is updated while two before it are still needed.
typedef struct {
    DWORD count;
    Pose poses[MOST_POSES];
    Palette *own[SOLDIERS][2], palettes[MOST_POSES];
} Frame;
typedef struct {
    DWORD textures, rows;
} Size;

static const Size sizes[] = {{5, 1024}, {4, 1024}, {5, 512}, {5, 1024}};
static Frame frames[3];
static Palette ui_models[UI_MODELS];
static ID3D11Device *d3d;
static ID3D11DeviceContext *d3d_context;
static Size size;
static BYTE wrappers[MOST_TEXTURES][0x20], *texture_list[MOST_TEXTURES], render_node[0x200], renderer_object[0x10];
static ID3D11Texture2D *read_row_texture, *read_array;
static BYTE written[MOST_ROWS * WRITE_PITCH];
static D3D11_MAPPED_SUBRESOURCE written_to;
static volatile LONG overlap;
static DWORD values_made;
// What the module must be doing, by the test's own account.
static BOOL last_saved, have_arrays, arrays_refused;
static int refuse, arrays_asked, arrays_expected, refusals, log_lines;
static const TextureHandle *last_handle;
static int checked[2][2], linked[2][2], wrong_rows, missing, unwanted, foreign, spilled, same_handle, wrong_views, leaked;

static HRESULT map_texture(ID3D11DeviceContext *context, ID3D11Resource *texture, UINT index, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE *mapped) {
    HRESULT status = context->lpVtbl->Map(context, texture, index, type, flags, &written_to);
    memset(written, GARBAGE, sizeof written);
    *mapped = (D3D11_MAPPED_SUBRESOURCE){written, WRITE_PITCH, sizeof written};
    return status;
}

static void unmap_texture(ID3D11DeviceContext *context, ID3D11Resource *texture, UINT index) {
    for (DWORD r = 0; r < size.rows; r++) {
        const BYTE *row = written + r * WRITE_PITCH;
        memcpy((BYTE *)written_to.pData + r * written_to.RowPitch, row, ROW_BYTES);
        for (int i = ROW_BYTES; i < WRITE_PITCH; i++) spilled += row[i] != GARBAGE;
    }
    context->lpVtbl->Unmap(context, texture, index);
}

static HRESULT create_texture(ID3D11Device *device, const D3D11_TEXTURE2D_DESC *desc, const D3D11_SUBRESOURCE_DATA *data, ID3D11Texture2D **texture) {
    if (desc->Usage == D3D11_USAGE_DEFAULT) {
        arrays_asked++;
        if (refuse && !--refuse) return E_OUTOFMEMORY;
    }
    return device->lpVtbl->CreateTexture2D(device, desc, data, texture);
}

static void count_line(const char *format, ...) {
    (void)format;
    log_lines++;
}

static DWORD __attribute__((thiscall)) texture_rows(BYTE *texture) {
    (void)texture;
    return size.rows;
}

static BYTE *__attribute__((thiscall)) wrapper_of(BYTE *texture) {
    return texture;
}

static BYTE *__attribute__((thiscall)) renderer_of(BYTE *device) {
    (void)device;
    return renderer_object;
}

static DWORD __attribute__((thiscall)) append_pose(BYTE *list, BYTE **palette, DWORD parallel) {
    (void)list, (void)palette, (void)parallel;
    return 0;
}

static void __attribute__((thiscall)) engine_fill(BYTE *node, BYTE *texture, DWORD first) {
    (void)node, (void)texture, (void)first;
}

static void library_shutdown(void) {}

static ID3D11Texture2D *make_texture(D3D11_USAGE usage, UINT slices) {
    D3D11_TEXTURE2D_DESC desc = {BONE_TEXELS, size.rows, 1, slices, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, usage, 0, 0, 0};
    if (usage == D3D11_USAGE_DYNAMIC) desc.BindFlags = D3D11_BIND_SHADER_RESOURCE, desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    else desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *texture;
    if (FAILED(d3d->lpVtbl->CreateTexture2D(d3d, &desc, NULL, &texture))) printf("no texture\n"), exit(1);
    return texture;
}

static Size size_of(int frame) {
    return sizes[frame / 60];
}

static void reset(void) {
    ID3D11Texture2D *arrays[2] = {frame_bones[0], frame_bones[1]};
    ID3D11ShaderResourceView *views[2] = {bone_handles[0].view, bone_handles[1].view};
    for (int i = 0; i < 2; i++) {
        if (arrays[i]) ID3D11Texture2D_AddRef(arrays[i]);
        if (views[i]) ID3D11ShaderResourceView_AddRef(views[i]);
    }
    release_targets();
    for (int i = 0; i < 2; i++) {
        if (views[i]) leaked += ID3D11ShaderResourceView_Release(views[i]) != 0;
        if (arrays[i]) leaked += ID3D11Texture2D_Release(arrays[i]) != 0;
    }
    last_saved = have_arrays = arrays_refused = FALSE;
}

// Another scene's textures, made after a graphics reset as the engine's are.
static void set_size(Size wanted) {
    if (!memcmp(&wanted, &size, sizeof size)) return;
    reset();
    for (DWORD t = 0; t < size.textures; t++) ID3D11Texture2D_Release(*(ID3D11Texture2D **)(wrappers[t] + WRAPPER_TEXTURE));
    if (size.textures) ID3D11Texture2D_Release(read_row_texture), ID3D11Texture2D_Release(read_array);
    size = wanted;
    for (DWORD t = 0; t < size.textures; t++) *(ID3D11Texture2D **)(wrappers[t] + WRAPPER_TEXTURE) = make_texture(D3D11_USAGE_DYNAMIC, 1);
    read_row_texture = make_texture(D3D11_USAGE_STAGING, 1), read_array = make_texture(D3D11_USAGE_STAGING, size.textures);
    *(DWORD *)(render_node + NODE_TEXTURE_COUNT) = size.textures;
}

static void fill_palette(Palette *palette, DWORD bones) {
    palette->bones = bones, palette->data = palette->values;
    for (DWORD i = 0; i < bones * BONE_BYTES / 4; i++) palette->values[i] = values_made++;
}

// Under one texture's rows, exactly them, multiples of them, and anything between.
static DWORD pose_count(int frame) {
    DWORD rows = size_of(frame).rows, most = size_of(frame).textures * rows;
    const DWORD counts[] = {rand() % rows, rows, 2 * rows, most, rows - 1};
    return frame % 9 < 5 ? counts[frame % 9] : (DWORD)rand() % (most + 1);
}

static DWORD bone_count(int soldier) {
    if (soldier % 9 == 0) return KEPT_BONES + (DWORD)rand() % (MOST_TEST_BONES - KEPT_BONES + 1);
    return soldier % 211 ? 20 + (DWORD)soldier % 60 + (rand() % 20 == 0) : 0;
}

// Every third soldier has two palettes; now and then a soldier stays away or shares the palette before his.
static void update(int number) {
    Frame *frame = &frames[number % 3];
    DWORD count = 0, wanted = pose_count(number);
    memset(frame->own, 0, sizeof frame->own);
    for (int n = 0; n < SOLDIERS && count < wanted; n++) {
        int soldier = (n + number * 7) % SOLDIERS;
        if (rand() % 10 == 0) continue;
        TrackerContext *context = tracker_context();
        context->active = TRUE, context->tracker = (BYTE *)(uintptr_t)(0x10000 + 64 * soldier), context->soldier = NULL;
        for (int k = 0; k < 1 + (soldier % 3 == 0) && count < wanted; k++) {
            Pose *before = count ? &frame->poses[count - 1] : NULL;
            BOOL shared = before && before->soldier != soldier && frame->own[before->soldier][before->k] && rand() % 50 == 0;
            Palette *palette = shared ? before->palette : &frame->palettes[count];
            if (shared) frame->own[before->soldier][before->k] = NULL;
            else fill_palette(palette, bone_count(soldier)), frame->own[soldier][k] = palette;
            BYTE *reference = (BYTE *)palette;
            pose_append_hook(NULL, &reference, 0);
            frame->poses[count++] = (Pose){palette, soldier, k};
        }
        context->active = FALSE;
    }
    frame->count = count;
}

static void read_texture(ID3D11Texture2D *to, ID3D11Resource *from, UINT slices, D3D11_MAPPED_SUBRESOURCE *mapped) {
    ID3D11DeviceContext_CopyResource(d3d_context, (ID3D11Resource *)to, from);
    for (UINT i = 0; i < slices; i++)
        if (FAILED(d3d_context->lpVtbl->Map(d3d_context, (ID3D11Resource *)to, i, D3D11_MAP_READ, 0, &mapped[i]))) printf("no read\n"), exit(1);
}

static DWORD kept_bones(const Palette *palette) {
    return palette->bones < KEPT_BONES ? palette->bones : KEPT_BONES;
}

static void check_row(const BYTE *row, const Pose *pose, const Frame *now, const Frame *before, const D3D11_MAPPED_SUBRESOURCE *array) {
    static const float none[4];
    const float *link = (const float *)(row + ROW_BYTES - sizeof none);
    DWORD bones = kept_bones(pose->palette), bytes = bones * BONE_BYTES;
    const Palette *last = before && pose->soldier >= 0 && now->own[pose->soldier][pose->k] ? before->own[pose->soldier][pose->k] : NULL;
    checked[overlap][fsr_bone_staging]++;
    wrong_rows += memcmp(row, pose->palette->values, bytes) != 0;
    if (!last || !bones || kept_bones(last) != bones) {
        unwanted += memcmp(link, none, sizeof none) != 0;
        return;
    }
    if (!memcmp(link, none, sizeof none)) {
        missing++;
        return;
    }
    linked[overlap][fsr_bone_staging]++;
    BOOL there = array && link[0] >= 1 && link[0] <= size.textures && link[1] >= 0 && link[1] < size.rows && !link[2] && !link[3];
    foreign += !there || memcmp((BYTE *)array[(DWORD)link[0] - 1].pData + (DWORD)link[1] * array->RowPitch, last->values, bytes);
}

// As the engine fills them: the first texture under its rows, else from the last one down, with an empty one after an
// exact multiple.
static void fill_and_check(const Pose *poses, DWORD count, const Frame *now, const Frame *before, BOOL check) {
    static Palette *list[MOST_POSES];
    for (DWORD i = 0; i < count; i++) list[i] = poses[i].palette;
    *(Palette ***)(render_node + NODE_POSES) = list, *(DWORD *)(render_node + NODE_POSE_COUNT) = count;
    if (count < size.rows) fill_texture_hook(render_node, texture_list[0], 0);
    else
        for (DWORD t = size.textures, first = 0; t-- > 0 && first <= count; first += size.rows) fill_texture_hook(render_node, texture_list[t], first);
    if (!check) return;
    D3D11_MAPPED_SUBRESOURCE rows, array[MOST_TEXTURES];
    ID3D11ShaderResourceView *view = previous_bones_parameter.handle->view;
    if (view) {
        ID3D11Resource *bound;
        D3D11_SHADER_RESOURCE_VIEW_DESC desc;
        ID3D11ShaderResourceView_GetDesc(view, &desc);
        wrong_views += desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DARRAY || desc.Texture2DArray.FirstArraySlice ||
                       desc.Texture2DArray.ArraySize != size.textures;
        ID3D11ShaderResourceView_GetResource(view, &bound);
        read_texture(read_array, bound, size.textures, array);
        ID3D11Resource_Release(bound);
    }
    for (DWORD first = 0, t = count < size.rows ? 0 : size.textures - 1; first < count; first += size.rows, t--) {
        read_texture(read_row_texture, *(ID3D11Resource **)(wrappers[t] + WRAPPER_TEXTURE), 1, &rows);
        for (DWORD r = 0; r < size.rows && first + r < count; r++)
            check_row((BYTE *)rows.pData + r * rows.RowPitch, &poses[first + r], now, before, view ? array : NULL);
        d3d_context->lpVtbl->Unmap(d3d_context, (ID3D11Resource *)read_row_texture, 0);
    }
    for (UINT i = 0; view && i < size.textures; i++) d3d_context->lpVtbl->Unmap(d3d_context, (ID3D11Resource *)read_array, i);
}

// A UI model's fill later in the frame: its own palettes among some of the soldiers', in rows the frame already had.
static DWORD later_poses(const Frame *frame, Pose *poses) {
    DWORD count = (DWORD)rand() % (size.textures * size.rows);
    for (DWORD i = 0; i < count; i++)
        poses[i] = i % 2 && i / 2 < frame->count ? frame->poses[frame->count - 1 - i / 2] : (Pose){&ui_models[i / 2 % UI_MODELS], -1, 0};
    return count;
}

static void draw(int number) {
    const Frame *frame = &frames[number % 3], *before = &frames[(number + 2) % 3];
    set_size(size_of(number));
    fsr_on = number % 31 != 7, fsr_units = number % 23 != 20, fsr_fill = number % 37 != 17, fsr_bone_staging = number % 5 != 0;
    refuse = number == 121 ? 1 : number == 196 ? 2 : 0;
    BOOL filled = number % 29 != 11, ready = filled && fsr_on && fsr_units && fsr_fill && fsr_device && !arrays_refused;
    if (ready && !have_arrays) {
        arrays_expected += refuse ? refuse : 2, refusals += refuse != 0;
        have_arrays = !refuse, arrays_refused = refuse != 0;
        ready = have_arrays;
    }
    if (!ready || !last_saved) before = NULL;
    // Some frames stay with the GPU before one is read back.
    BOOL check = fsr_fill && number % 16 < 13;
    if (filled) fill_and_check(frame->poses, frame->count, frame, before, check);
    if (filled && number % 4 == 1) {
        static Pose later[MOST_POSES];
        fill_and_check(later, later_poses(frame, later), frame, before, check);
    }
    // The engine binds a handle it last bound without looking at its view.
    same_handle += before && previous_bones_parameter.handle == last_handle;
    last_handle = previous_bones_parameter.handle;
    last_saved = ready;
    // FSR's own frame, which makes its device again after a reset.
    fsr_device = d3d;
    if (number % 41 == 30) reset();
}

static UINT64 print_messages(void) {
    ID3D11InfoQueue *queue;
    if (FAILED(ID3D11Device_QueryInterface(d3d, &IID_ID3D11InfoQueue, (void **)&queue))) return 0;
    UINT64 messages = ID3D11InfoQueue_GetNumStoredMessages(queue);
    for (UINT64 i = 0; i < messages && i < 5; i++) {
        SIZE_T bytes = 0;
        ID3D11InfoQueue_GetMessage(queue, i, NULL, &bytes);
        D3D11_MESSAGE *message = malloc(bytes);
        if (SUCCEEDED(ID3D11InfoQueue_GetMessage(queue, i, message, &bytes))) printf("D3D11: %s\n", message->pDescription);
        free(message);
    }
    return messages;
}

int main(void) {
    HRESULT status = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, D3D11_CREATE_DEVICE_DEBUG, NULL, 0, D3D11_SDK_VERSION, &d3d, NULL, &d3d_context);
    BOOL debug = SUCCEEDED(status);
    if (!debug && FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &d3d, NULL, &d3d_context)))
        return printf("no device\n"), 1;
    static S2Api host = {.log_line = count_line, .frames_overlap = &overlap};
    api = &host;
    engine = VirtualAlloc(NULL, RENDER_DEVICE_RVA + 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    engine[TEXTURE_WRAPPER_RVA] = 0xe9;
    *(int32_t *)(engine + TEXTURE_WRAPPER_RVA + 1) = (int32_t)((BYTE *)wrapper_of - (engine + TEXTURE_WRAPPER_RVA + 5));
    static void *device_vtable[GET_RENDERER_SLOT + 1], *texture_vtable[TEXTURE_ROWS_SLOT + 1], *device_object = device_vtable;
    device_vtable[GET_RENDERER_SLOT] = (void *)renderer_of, texture_vtable[TEXTURE_ROWS_SLOT] = (void *)texture_rows;
    *(void **)(engine + RENDER_DEVICE_RVA) = &device_object;
    *(ID3D11DeviceContext **)(renderer_object + RENDERER_CONTEXT) = d3d_context;
    for (int t = 0; t < MOST_TEXTURES; t++) *(void ***)wrappers[t] = texture_vtable, texture_list[t] = wrappers[t];
    *(BYTE ***)(render_node + NODE_TEXTURES) = texture_list;
    original_pose_append = append_pose, original_fill_texture = engine_fill, fsr_shutdown = (S2FsrShutdown)(void *)library_shutdown;
    soldier_limit = SOLDIERS, tracker_slot = TlsAlloc();
    for (int i = 0; i < 3; i++) histories[i] = VirtualAlloc(NULL, history_bytes(), i < 2 ? MEM_COMMIT | MEM_RESERVE : MEM_RESERVE, PAGE_READWRITE);
    for (int i = 0; i < UI_MODELS; i++) fill_palette(&ui_models[i], (DWORD)rand() % (MOST_TEST_BONES + 1));
    int most_staging = 0;
    for (int updated = 0; updated < FRAMES; updated++) {
        // Overlapped, the frame before is drawn beside this update: before it or after it.
        if (overlap && updated % 2) draw(updated - 1);
        update(updated);
        if (overlap && updated % 2 == 0) draw(updated - 1);
        overlap = (updated >= 60 && updated < 120) || (updated >= 170 && updated < 215);
        if (!overlap) draw(updated);
        next_history();
        if (bone_staging_count > most_staging) most_staging = bone_staging_count;
    }
    BOOL failed = wrong_rows || missing || unwanted || foreign || spilled || same_handle || wrong_views || leaked || log_lines != refusals || refusals != 2 || arrays_asked != arrays_expected;
    for (int mode = 0; mode < 2; mode++)
        for (int staging = 0; staging < 2; staging++) {
            printf("bone rows: frames %s, %s: %d checked, %d linked to the frame before\n", mode ? "overlapped" : "in turn",
                   staging ? "through staging copies" : "in place", checked[mode][staging], linked[mode][staging]);
            failed |= !linked[mode][staging] || linked[mode][staging] == checked[mode][staging];
        }
    printf("bone rows: %d with wrong bones, %d bytes written past a row; links: %d missing, %d where none belongs, %d to other bones, %d by the handle of the frame before\n",
           wrong_rows, spilled, missing, unwanted, foreign, same_handle);
    printf("the arrays: refused %d times, asked for %d times (%d expected), %d log lines; %d wrong views, %d leaks\n", refusals, arrays_asked,
           arrays_expected, log_lines, wrong_views, leaked);
    UINT64 messages = debug ? print_messages() : 0;
    printf("at most %d staging textures; %llu D3D11 messages%s\n", most_staging, (unsigned long long)messages, debug ? "" : " (no debug layer)");
    failed |= messages || !most_staging || most_staging > MOST_BONE_STAGING;
    printf("%s\n", failed ? "test_bonestaging: FAILED" : "test_bonestaging: passed");
    return failed;
}
