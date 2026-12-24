#include "modules/fsr.c"

// The bone fill through staging copies must leave the same rows in the engine's textures as its fill in place.
#define TEXTURES 3
#define ROWS 1024
#define FRAMES 120
#define MOST_BONES 60

static ID3D11Device *d3d;
static ID3D11DeviceContext *d3d_context;
static BYTE wrappers[2][TEXTURES][0x20], render_node[0x200], renderer_object[0x10];
static int wrong, compared;

static DWORD __attribute__((thiscall)) texture_rows(BYTE *texture) {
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

static ID3D11Texture2D *make_texture(D3D11_USAGE usage) {
    D3D11_TEXTURE2D_DESC desc = {512, ROWS, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, usage, 0, 0, 0};
    if (usage == D3D11_USAGE_DYNAMIC) desc.BindFlags = D3D11_BIND_SHADER_RESOURCE, desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    else desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *texture;
    if (FAILED(ID3D11Device_CreateTexture2D(d3d, &desc, NULL, &texture))) printf("no texture\n"), exit(1);
    return texture;
}

static void compare(ID3D11Texture2D *read[2], int t, BYTE **poses, DWORD rows) {
    D3D11_MAPPED_SUBRESOURCE got[2];
    for (int k = 0; k < 2; k++) {
        ID3D11DeviceContext_CopyResource(d3d_context, (ID3D11Resource *)read[k], *(ID3D11Resource **)(wrappers[k][t] + WRAPPER_TEXTURE));
        if (FAILED(ID3D11DeviceContext_Map(d3d_context, (ID3D11Resource *)read[k], 0, D3D11_MAP_READ, 0, &got[k]))) printf("no read\n"), exit(1);
    }
    for (DWORD r = 0; r < rows; r++) {
        DWORD bytes = *(DWORD *)(poses[r] + PALETTE_BONES) * BONE_BYTES;
        BYTE *in_place = (BYTE *)got[0].pData + r * got[0].RowPitch, *copied = (BYTE *)got[1].pData + r * got[1].RowPitch;
        compared++;
        wrong += memcmp(in_place, *(BYTE **)(poses[r] + PALETTE_DATA), bytes) || memcmp(copied, in_place, bytes) ||
                 memcmp(copied + PREVIOUS_BONES, in_place + PREVIOUS_BONES, bytes);
    }
    for (int k = 0; k < 2; k++) ID3D11DeviceContext_Unmap(d3d_context, (ID3D11Resource *)read[k], 0);
}

int main(void) {
    HRESULT status = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, D3D11_CREATE_DEVICE_DEBUG, NULL, 0, D3D11_SDK_VERSION, &d3d, NULL, &d3d_context);
    BOOL debug = SUCCEEDED(status);
    if (!debug && FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &d3d, NULL, &d3d_context)))
        return printf("no device\n"), 1;
    engine = VirtualAlloc(NULL, RENDER_DEVICE_RVA + 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    engine[TEXTURE_WRAPPER_RVA] = 0xe9;
    *(int32_t *)(engine + TEXTURE_WRAPPER_RVA + 1) = (int32_t)((BYTE *)wrapper_of - (engine + TEXTURE_WRAPPER_RVA + 5));
    static void *device_vtable[GET_RENDERER_SLOT + 1], *texture_vtable[TEXTURE_ROWS_SLOT + 1], *device_object = device_vtable;
    device_vtable[GET_RENDERER_SLOT] = (void *)renderer_of, texture_vtable[TEXTURE_ROWS_SLOT] = (void *)texture_rows;
    *(void **)(engine + RENDER_DEVICE_RVA) = &device_object;
    *(ID3D11DeviceContext **)(renderer_object + RENDERER_CONTEXT) = d3d_context;
    for (int k = 0; k < 2; k++)
        for (int t = 0; t < TEXTURES; t++) {
            *(void ***)wrappers[k][t] = texture_vtable;
            *(ID3D11Texture2D **)(wrappers[k][t] + WRAPPER_TEXTURE) = make_texture(D3D11_USAGE_DYNAMIC);
        }
    ID3D11Texture2D *read[2] = {make_texture(D3D11_USAGE_STAGING), make_texture(D3D11_USAGE_STAGING)};
    static BYTE palettes[TEXTURES * ROWS][0x10], *poses[TEXTURES * ROWS];
    static float bones[TEXTURES * ROWS + MOST_BONES * BONE_BYTES / 4];
    for (DWORD i = 0; i < TEXTURES * ROWS; i++) {
        poses[i] = palettes[i];
        *(float **)(palettes[i] + PALETTE_DATA) = bones + i;
    }
    *(BYTE ***)(render_node + NODE_POSES) = poses;
    int most_staging = 0;
    for (int frame = 0; frame < FRAMES; frame++) {
        for (size_t i = 0; i < sizeof bones / sizeof *bones; i++) bones[i] = (float)rand();
        DWORD count = frame % 9 ? (DWORD)rand() % (TEXTURES * ROWS + 1) : frame % 2 ? 0 : TEXTURES * ROWS;
        for (DWORD i = 0; i < count; i++) *(DWORD *)(palettes[i] + PALETTE_BONES) = 1 + (DWORD)rand() % MOST_BONES;
        *(DWORD *)(render_node + NODE_POSE_COUNT) = count;
        for (int k = 0; k < 2; k++) {
            fsr_bone_staging = k;
            for (DWORD t = 0; t < TEXTURES && t * ROWS <= count; t++) fill_texture_hook(render_node, wrappers[k][t], t * ROWS);
        }
        if (bone_staging_count > most_staging) most_staging = bone_staging_count;
        // Several frames stay with the GPU before one is read back.
        if (frame % 7 == 6)
            for (DWORD t = 0; t < TEXTURES && t * ROWS < count; t++) compare(read, (int)t, poses + t * ROWS, count - t * ROWS < ROWS ? count - t * ROWS : ROWS);
        if (frame == FRAMES / 2) release_targets();
    }
    UINT64 messages = 0;
    ID3D11InfoQueue *queue;
    if (debug && SUCCEEDED(ID3D11Device_QueryInterface(d3d, &IID_ID3D11InfoQueue, (void **)&queue))) {
        messages = ID3D11InfoQueue_GetNumStoredMessages(queue);
        for (UINT64 i = 0; i < messages && i < 5; i++) {
            SIZE_T size = 0;
            ID3D11InfoQueue_GetMessage(queue, i, NULL, &size);
            D3D11_MESSAGE *message = malloc(size);
            if (SUCCEEDED(ID3D11InfoQueue_GetMessage(queue, i, message, &size))) printf("D3D11: %s\n", message->pDescription);
            free(message);
        }
    }
    printf("bone staging: %d rows compared, %d wrong; at most %d staging textures; %llu D3D11 messages%s\n", compared, wrong, most_staging,
           (unsigned long long)messages, debug ? "" : " (no debug layer)");
    return wrong || !compared || messages || most_staging > MOST_BONE_STAGING;
}
