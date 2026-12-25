#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdlib.h>

// The UI model's rows through staging copies must be the ones WRITE_DISCARD writes, their last texel (FSR's link) zero,
// every other row must stay, and what the GPU was told to read before must not change. A map to write starts as garbage.
static HRESULT map_garbage(ID3D11DeviceContext *context, ID3D11Resource *texture, UINT index, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE *mapped);
#undef ID3D11DeviceContext_Map
#define ID3D11DeviceContext_Map map_garbage
#include "modules/portraitprep.c"

#define TEXTURES 3
#define ROWS 64
#define ROW_BYTES 4096
#define BONES_END 4080
#define FRAMES 200
#define UNREAD 100
#define MOST_BONES 90
#define POSES (TEXTURES * ROWS)

typedef BYTE Image[TEXTURES][ROWS][ROW_BYTES];

static ID3D11Device *d3d;
static ID3D11DeviceContext *d3d_context;
static BYTE wrappers[2][TEXTURES][0x20], *node_textures[2][TEXTURES], node[0x200], renderer_object[0x10], engine_object[FRAME_COUNTER_OFFSET + 4];
static BYTE palettes[POSES][0x10], *poses[POSES];
static float bones[POSES][MOST_BONES * BONE_BYTES / 4];
static Image battle;
static int wrong, compared, whole_fills;

static HRESULT map_garbage(ID3D11DeviceContext *context, ID3D11Resource *texture, UINT index, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE *mapped) {
    HRESULT status = context->lpVtbl->Map(context, texture, index, type, flags, mapped);
    if (FAILED(status) || type == D3D11_MAP_READ) return status;
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)texture, &desc);
    for (UINT r = 0; r < desc.Height; r++) memset((BYTE *)mapped->pData + r * mapped->RowPitch, 0x7f, ROW_BYTES);
    return status;
}

static uint32_t __attribute__((thiscall)) rows_of(BYTE *texture) {
    (void)texture;
    return ROWS;
}

static BYTE *__attribute__((thiscall)) wrapper_of(BYTE *texture) {
    return texture;
}

static BYTE *__attribute__((thiscall)) renderer_of(BYTE *device) {
    (void)device;
    return renderer_object;
}

static void __attribute__((thiscall)) whole_fill(BYTE *filled) {
    (void)filled;
    whole_fills++;
}

static void jump(BYTE *from, void *to) {
    *from = 0xe9;
    *(int32_t *)(from + 1) = (int32_t)((BYTE *)to - (from + 5));
}

static ID3D11Resource *make_texture(D3D11_USAGE usage, UINT rows) {
    D3D11_TEXTURE2D_DESC desc = {BONE_TEXELS, rows, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, usage, 0, 0, 0};
    if (usage == D3D11_USAGE_DYNAMIC) desc.BindFlags = D3D11_BIND_SHADER_RESOURCE, desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    else desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *texture;
    if (FAILED(ID3D11Device_CreateTexture2D(d3d, &desc, NULL, &texture))) printf("no texture\n"), exit(1);
    return (ID3D11Resource *)texture;
}

static ID3D11Resource *bone_texture(int set, int t) {
    return *(ID3D11Resource **)(wrappers[set][t] + WRAPPER_TEXTURE);
}

static void map(ID3D11Resource *texture, D3D11_MAP type, D3D11_MAPPED_SUBRESOURCE *mapped) {
    if (FAILED(ID3D11DeviceContext_Map(d3d_context, texture, 0, type, 0, mapped))) printf("no map\n"), exit(1);
}

static void random_bones(uint32_t first, uint32_t end) {
    for (uint32_t i = first; i < end; i++) {
        *(uint32_t *)(palettes[i] + 4) = 1 + (uint32_t)rand() % MOST_BONES;
        for (int k = 0; k < MOST_BONES * BONE_BYTES / 4; k++) bones[i][k] = (float)rand();
    }
}

static void fill_battle(void) {
    for (int t = 0; t < TEXTURES; t++) {
        for (int r = 0; r < ROWS; r++)
            for (UINT i = 0; i < ROW_BYTES / 4; i++) ((float *)battle[t][r])[i] = (float)rand();
        for (int set = 0; set < 2; set++) {
            D3D11_MAPPED_SUBRESOURCE mapped;
            map(bone_texture(set, t), D3D11_MAP_WRITE_DISCARD, &mapped);
            for (int r = 0; r < ROWS; r++) memcpy((BYTE *)mapped.pData + r * mapped.RowPitch, battle[t][r], ROW_BYTES);
            ID3D11DeviceContext_Unmap(d3d_context, bone_texture(set, t), 0);
        }
    }
}

static BOOL holds_pose(const BYTE *row, const float *pose_bones, uint32_t bytes) {
    static const BYTE no_link[ROW_BYTES - BONES_END];
    return !memcmp(row, pose_bones, bytes < BONES_END ? bytes : BONES_END) && !memcmp(row + BONES_END, no_link, sizeof no_link);
}

// Where the engine's key lookup puts a pose.
static BOOL holds(uint32_t pose, uint32_t count, int t, int r) {
    if (count < ROWS) return t == 0 && r == (int)pose;
    return t == TEXTURES - 1 - (int)(pose / ROWS) && r == (int)(pose % ROWS);
}

// Rows [first, count) must hold the poses; with whole_texture, everything else the battle's fill.
static void check(ID3D11Resource *read, int t, uint32_t first, uint32_t count, BOOL whole_texture) {
    D3D11_MAPPED_SUBRESOURCE got;
    map(read, D3D11_MAP_READ, &got);
    for (int r = 0; r < ROWS; r++) {
        const BYTE *row = (BYTE *)got.pData + r * got.RowPitch;
        uint32_t pose = first;
        while (pose < count && !holds(pose, count, t, r)) pose++;
        if (pose < count) {
            wrong += !holds_pose(row, bones[pose], *(uint32_t *)(palettes[pose] + 4) * BONE_BYTES);
            compared++;
        } else if (whole_texture) {
            wrong += memcmp(row, battle[t][r], ROW_BYTES) != 0;
            compared++;
        }
    }
    ID3D11DeviceContext_Unmap(d3d_context, read, 0);
}

static void prepare(int set, uint32_t prepared, uint32_t count) {
    portrait_staging = set;
    *(BYTE ***)(node + NODE_TEXTURES) = node_textures[set];
    *(uint32_t *)(node + POSE_COUNT) = count;
    node[NODE_ROWS_DIRTY] = 1;
    prepared_rows = prepared;
    prepare_now_hook(node);
}

static void test_rows(void) {
    ID3D11Resource *before = make_texture(D3D11_USAGE_STAGING, ROWS), *after = make_texture(D3D11_USAGE_STAGING, ROWS);
    for (int frame = 0; frame < FRAMES; frame++) {
        uint32_t prepared = frame % 3 ? (uint32_t)rand() % (POSES - 8) : (uint32_t)(1 + rand() % (TEXTURES - 1)) * ROWS - (uint32_t)rand() % 5;
        uint32_t count = prepared + (frame % 4 ? 1 : 1 + (uint32_t)rand() % STAGING_ROWS);
        fill_battle();
        random_bones(prepared, count);
        int t = rand() % TEXTURES;
        ID3D11DeviceContext_CopyResource(d3d_context, before, bone_texture(1, t));
        for (int set = 0; set < 2; set++) prepare(set, prepared, count);
        check(before, t, 0, 0, TRUE);
        for (int set = 0; set < 2; set++)
            for (t = 0; t < TEXTURES; t++) {
                ID3D11DeviceContext_CopyResource(d3d_context, after, bone_texture(set, t));
                check(after, t, prepared, count, set);
            }
        if (frame == FRAMES / 2) release_staging();
    }
    ID3D11Resource_Release(before);
    ID3D11Resource_Release(after);
}

// Many models with nothing read back between them: each one's row as the GPU saw it.
static void test_unread(void) {
    ID3D11Resource *seen = make_texture(D3D11_USAGE_STAGING, UNREAD);
    static float expected[UNREAD][MOST_BONES * BONE_BYTES / 4];
    static uint32_t bytes[UNREAD];
    for (UINT i = 0; i < UNREAD; i++) {
        random_bones(5, 6);
        memcpy(expected[i], bones[5], sizeof expected[i]);
        bytes[i] = *(uint32_t *)(palettes[5] + 4) * BONE_BYTES;
        prepare(1, 5, 6);
        D3D11_BOX row = {0, 5, 0, BONE_TEXELS, 6, 1};
        ID3D11DeviceContext_CopySubresourceRegion(d3d_context, seen, 0, 0, i, 0, bone_texture(1, 0), 0, &row);
    }
    D3D11_MAPPED_SUBRESOURCE got;
    map(seen, D3D11_MAP_READ, &got);
    for (UINT i = 0; i < UNREAD; i++, compared++)
        wrong += !holds_pose((BYTE *)got.pData + i * got.RowPitch, expected[i], bytes[i]);
    ID3D11DeviceContext_Unmap(d3d_context, seen, 0);
    ID3D11Resource_Release(seen);
}

static BOOL whole_fill_when_needed(void) {
    int before = whole_fills;
    prepare(1, 10, 10 + STAGING_ROWS);
    BOOL kept = whole_fills == before;
    prepare(1, 10, 11 + STAGING_ROWS);
    prepare(1, 10, 9);
    return kept && whole_fills == before + 2;
}

static UINT64 print_messages(void) {
    ID3D11InfoQueue *queue;
    if (FAILED(ID3D11Device_QueryInterface(d3d, &IID_ID3D11InfoQueue, (void **)&queue))) return 0;
    UINT64 messages = ID3D11InfoQueue_GetNumStoredMessages(queue);
    for (UINT64 i = 0; i < messages && i < 5; i++) {
        SIZE_T size = 0;
        ID3D11InfoQueue_GetMessage(queue, i, NULL, &size);
        D3D11_MESSAGE *message = malloc(size);
        if (SUCCEEDED(ID3D11InfoQueue_GetMessage(queue, i, message, &size))) printf("D3D11: %s\n", message->pDescription);
        free(message);
    }
    return messages;
}

int main(void) {
    HRESULT status = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, D3D11_CREATE_DEVICE_DEBUG, NULL, 0, D3D11_SDK_VERSION, &d3d, NULL, &d3d_context);
    BOOL debug = SUCCEEDED(status);
    if (!debug && FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &d3d, NULL, &d3d_context)))
        return printf("no device\n"), 1;
    static volatile LONG enabled = 1;
    static volatile DWORD main_thread, render_thread;
    static S2Api host = {.fix_enabled = &enabled, .main_thread = &main_thread, .render_thread = &render_thread};
    BYTE *engine = host.engine = VirtualAlloc(NULL, RENDER_DEVICE_RVA + 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    main_thread = GetCurrentThreadId();
    api = &host;
    jump(engine + TEXTURE_WRAPPER_RVA, (void *)wrapper_of);
    jump(engine + FILL_TEXTURES_RVA, (void *)whole_fill);
    static void *device_vtable[GET_RENDERER_SLOT / 4 + 1], *texture_vtable[0x64 / 4 + 1], *device_object = device_vtable;
    device_vtable[GET_RENDERER_SLOT / 4] = (void *)renderer_of, texture_vtable[0x64 / 4] = (void *)rows_of;
    *(void **)(engine + RENDER_DEVICE_RVA) = &device_object;
    *(BYTE **)(engine + ENGINE_GLOBAL_RVA) = engine_object;
    *(ID3D11DeviceContext **)(renderer_object + RENDERER_CONTEXT) = d3d_context;
    for (int i = 0; i < POSES; i++) {
        poses[i] = palettes[i];
        *(float **)(palettes[i] + 8) = bones[i];
    }
    *(BYTE ***)(node + POSE_ROWS) = poses;
    *(uint32_t *)(node + NODE_TEXTURE_COUNT) = TEXTURES;
    node[NODE_INSTANCING] = 1;
    prepared_node = node;
    in_ui_model = 1;
    for (int set = 0; set < 2; set++)
        for (int t = 0; t < TEXTURES; t++) {
            node_textures[set][t] = wrappers[set][t];
            *(void ***)wrappers[set][t] = texture_vtable;
            *(ID3D11Resource **)(wrappers[set][t] + WRAPPER_TEXTURE) = make_texture(D3D11_USAGE_DYNAMIC, ROWS);
        }
    test_rows();
    test_unread();
    BOOL limited = whole_fill_when_needed();
    release_staging();
    UINT64 messages = debug ? print_messages() : 0;
    printf("portrait fill: %d rows compared, %d wrong; whole fills %s; %llu D3D11 messages%s\n", compared, wrong,
           limited ? "only when needed" : "WRONG", (unsigned long long)messages, debug ? "" : " (no debug layer)");
    return wrong || !compared || !limited || messages;
}
