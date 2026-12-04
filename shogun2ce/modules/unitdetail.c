#include "../s2module.h"
#include "../checks/unitdetail.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <wchar.h>

// unitdetail: Unit Detail's Custom (4) is Ultra (3) with the ini's distances. The game saves 4, and ignores it without
// s2fix. Code that compares the setting with Ultra has to take 4 too. Switched off, Custom draws as Ultra.
// corpses: how long dead soldiers stay, at any Unit Detail.
#define ENGINE_GLOBAL_RVA 0x3457888
// The render device and its D3D11 device: there once the start-up clamp has run.
#define RENDER_DEVICE_RVA 0x3450230
#define DEVICE_INTERFACE_OFFSET 0x180
// The distance bands: display, out[6] (squared: shared pose, no variant, sprite, large sprite, shared x feather, facial),
// quality, camera flag, forced flag.
#define BANDS_RVA 0x3a33a0
// The sprite spread tweaker's value; each soldier's creation sets it by quality, and leaves it as it is at 4.
#define SPREAD_RVA 0x305f3b8
// Engine: Unit Detail, the copy the render nodes read, the value its setter was asked for at start, the hardware's
// highest.
#define UD_VALUE 0x69a28
#define UD_COPY 0x69a90
#define UD_ASKED 0x69d80
#define UD_HIGHEST 0x69af8
// The start-up clamp runs after the saved settings went through their setters, which keep a value above the highest
// only as asked.
#define START_CLAMP_RVA 0x19e9da0
// The render copy's readers: the Variant node's per-view skip of the Reflection View (jne becomes jb, so 4 passes as 3),
// and its two loads (the copy it keeps at +0xe8, its instance textures), which read it through a stub clamping to 3.
#define VIEW_SKIP_RVA 0x1b15653
#define NODE_LOAD_RVA 0x1b08ff2
#define TEXTURES_LOAD_RVA 0x1b092b9
// The front end's graphics options build Unit Detail's labels (all four, those above the highest disabled), then convert
// the list for the dropdown: the call site, the conversion and the engine's append of a narrow string.
#define LIST_CONVERT_CALL_RVA 0x177f78b
#define LIST_CONVERT_RVA 0x19bda0
#define STRING_APPEND_RVA 0x19adc0
// The dead-soldier limit's one reader, the set-up of the per-soldier update job: movss xmm0,[rdi+0x3a0].
#define CORPSE_LIMIT_LOAD_RVA 0x40b568
#define ULTRA 3
#define CUSTOM 4
#define BANDS 6
// Ultra's sprite spread over its sprite distance squared; large models get twice the spread against a band 1.5 times
// as far at every quality.
#define SPREAD_PER_SPRITE_SQUARED 0.8f
#define LARGE_SPRITE_RATIO 1.5f
// The engine's calls reach this module through jumps placed within a rel32 of it, 16 bytes each, then the corpse limit.
#define NEAR_BYTES 0x1000
#define NEAR_SLOT 16
#define NEAR_CORPSE_LIMIT (3 * NEAR_SLOT)

typedef float *(*BandsFn)(BYTE *display, float *out, int quality, BYTE camera_flag, BYTE forced_flag);
typedef void (*StartClampFn)(BYTE *engine_object);
typedef void *(*StringAppendFn)(void *string, const char *text);
typedef void *(*StringConvertFn)(void *source, void *converted);

static const BYTE bands_prologue[] = {0x40, 0x53, 0x48, 0x81, 0xec, 0x80, 0x00, 0x00, 0x00, 0x80, 0xbc, 0x24, 0xb0, 0x00, 0x00, 0x00, 0x00};
static const BYTE start_clamp_prologue[] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xd9, 0x48, 0x89, 0x7c, 0x24, 0x40};
static const BYTE view_skip[] = {0x0f, 0x85, 0x40, 0x04, 0x00, 0x00}, view_skip_below[] = {0x0f, 0x82, 0x40, 0x04, 0x00, 0x00};
static const BYTE node_load[] = {0x8b, 0x88, 0x90, 0x9a, 0x06, 0x00}, textures_load[] = {0x8b, 0x91, 0x90, 0x9a, 0x06, 0x00};
static const BYTE list_convert_call[] = {0xe8, 0x10, 0xc6, 0xa1, 0xfe};
static const BYTE corpse_limit_load[] = {0xf3, 0x0f, 0x10, 0x87, 0xa0, 0x03, 0x00, 0x00};
// Ultra's distances in metres (out[] order, feather unused) and each quality's sprite spread.
static const float ultra_metres[BANDS] = {50, 100, 100, 150, 0, 10};
static const float game_spread[ULTRA + 1] = {0, 5000, 6500, 8000};
static const wchar_t *const distance_keys[BANDS] = {L"custom_shared_pose_distance", L"custom_variant_model_distance", L"custom_sprite_distance",
                                                    L"custom_large_sprite_distance", NULL, L"custom_facial_animation_distance"};
static const float custom_defaults[BANDS] = {50, 100, 200, 300, 0, 10};

volatile LONG unitdetail_on = 1;

static const S2Api *api;
static BYTE *engine, *near_code;
static BandsFn original_bands;
static StartClampFn original_start_clamp;
static float custom_metres[BANDS], band_scale[BANDS], custom_spread, corpse_seconds;
static BOOL spread_set, start_seen;

// Custom's bands are Ultra's, field-of-view factor included, scaled to the ini's distances.
static float *bands_hook(BYTE *display, float *out, int quality, BYTE camera_flag, BYTE forced_flag) {
    float *spread = (float *)(engine + SPREAD_RVA);
    if (quality != CUSTOM) {
        // Leaving Custom in a battle: the spread this quality's soldiers are created with.
        if (spread_set) *spread = game_spread[quality];
        spread_set = FALSE;
        return original_bands(display, out, quality, camera_flag, forced_flag);
    }
    float *result = original_bands(display, out, ULTRA, camera_flag, forced_flag);
    // Either flag makes the engine use fixed bands instead of the quality's.
    BOOL scaled = unitdetail_on && !camera_flag && !forced_flag;
    if (scaled)
        for (int i = 0; i < BANDS; i++) out[i] *= band_scale[i];
    *spread = scaled ? custom_spread : game_spread[ULTRA];
    spread_set = TRUE;
    return result;
}

static void start_clamp_hook(BYTE *engine_object) {
    original_start_clamp(engine_object);
    if (start_seen) return;
    start_seen = TRUE;
    if (*(DWORD *)(engine_object + UD_ASKED) != CUSTOM || *(DWORD *)(engine_object + UD_HIGHEST) != ULTRA) return;
    *(DWORD *)(engine_object + UD_VALUE) = *(DWORD *)(engine_object + UD_COPY) = CUSTOM;
    api->log_line("unitdetail: the saved Unit Detail choice Custom kept");
}

// Custom after the game's entries, as value 4, when they reach Ultra.
static void *list_convert(void *labels, void *converted) {
    BYTE *engine_object = *(BYTE **)(engine + ENGINE_GLOBAL_RVA);
    if (*(DWORD *)(engine_object + UD_HIGHEST) == ULTRA) ((StringAppendFn)(engine + STRING_APPEND_RVA))(labels, "|Custom");
    return ((StringConvertFn)(engine + LIST_CONVERT_RVA))(labels, converted);
}

void node_quality(void);
void textures_quality(void);
__asm__(".text\n.intel_syntax noprefix\n"
        ".globl node_quality\n"
        "node_quality:\n"
        "  mov ecx, dword ptr [rax + 0x69a90]\n"
        "  cmp ecx, 3\n"
        "  jbe 1f\n"
        "  mov ecx, 3\n"
        "1:\n"
        "  ret\n"
        ".globl textures_quality\n"
        "textures_quality:\n"
        "  mov edx, dword ptr [rcx + 0x69a90]\n"
        "  cmp edx, 3\n"
        "  jbe 2f\n"
        "  mov edx, 3\n"
        "2:\n"
        "  ret\n"
        ".att_syntax\n");

// s2prof.ini sits next to the game, two folders up from fixes\unitdetail.dll.
static void ini_path(wchar_t *path) {
    HMODULE self = NULL;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(void *)ini_path, &self);
    if (!GetModuleFileNameW(self, path, MAX_PATH)) path[0] = 0;
    for (int up = 0; up < 2; up++) {
        wchar_t *slash = wcsrchr(path, L'\\');
        if (slash) *slash = 0;
    }
    wcscat(path, L"\\s2prof.ini");
}

static void read_distances(const wchar_t *path) {
    for (int i = 0; i < BANDS; i++) {
        custom_metres[i] = custom_defaults[i];
        band_scale[i] = 1;
        if (!distance_keys[i]) continue;
        wchar_t text[32], *end;
        GetPrivateProfileStringW(L"unit_detail", distance_keys[i], L"", text, 32, path);
        float metres = wcstof(text, &end);
        if (end != text && *end == 0 && metres > 0 && metres < FLT_MAX) custom_metres[i] = metres;
        else if (text[0]) api->log_line("unitdetail: %ls=%ls is not a distance in metres; using %.0f", distance_keys[i], text, custom_metres[i]);
        float ratio = custom_metres[i] / ultra_metres[i];
        band_scale[i] = ratio * ratio;
    }
    // A large band closer than 1.5 times the sprite band would let the doubled spread make large models sprites up close.
    float spread_metres = fminf(custom_metres[2], custom_metres[3] / LARGE_SPRITE_RATIO);
    custom_spread = SPREAD_PER_SPRITE_SQUARED * spread_metres * spread_metres;
}

// 0 or less is never; anything but a whole number keeps the game's own.
static BOOL read_corpse_time(const wchar_t *path) {
    wchar_t text[32], *end;
    GetPrivateProfileStringW(L"unit_detail", L"corpse_despawn_time", L"auto", text, 32, path);
    long seconds = wcstol(text, &end, 10);
    if (end == text || *end) {
        if (wcscmp(text, L"auto")) api->log_line("unitdetail: corpse_despawn_time=%ls is not a whole number of seconds; the game's own time", text);
        return FALSE;
    }
    corpse_seconds = seconds > 0 ? (float)seconds : FLT_MAX;
    return TRUE;
}

// A call's 32-bit offset can't reach this module, so the engine's calls go through jumps above its image; the corpse
// limit sits there too, for a RIP-relative load.
static BYTE *allocate_near(void) {
    IMAGE_NT_HEADERS64 *headers = (IMAGE_NT_HEADERS64 *)(engine + ((IMAGE_DOS_HEADER *)engine)->e_lfanew);
    uintptr_t at = ((uintptr_t)engine + headers->OptionalHeader.SizeOfImage + 0xffff) & ~(uintptr_t)0xffff;
    for (; at < (uintptr_t)engine + 0x7f000000; at += 0x10000) {
        MEMORY_BASIC_INFORMATION info;
        if (!VirtualQuery((void *)at, &info, sizeof info)) break;
        if (info.State != MEM_FREE || info.RegionSize < NEAR_BYTES) continue;
        BYTE *memory = VirtualAlloc((void *)at, NEAR_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (memory) return memory;
    }
    return NULL;
}

static const char *fill_near(void) {
    near_code = allocate_near();
    if (!near_code) return "no memory free within reach of the engine";
    const void *targets[] = {(const void *)list_convert, (const void *)node_quality, (const void *)textures_quality};
    static const BYTE jump[6] = {0xff, 0x25, 0, 0, 0, 0};
    for (size_t i = 0; i < sizeof targets / sizeof *targets; i++) {
        memcpy(near_code + i * NEAR_SLOT, jump, sizeof jump);
        memcpy(near_code + i * NEAR_SLOT + sizeof jump, &targets[i], sizeof targets[i]);
    }
    memcpy(near_code + NEAR_CORPSE_LIMIT, &corpse_seconds, sizeof corpse_seconds);
    DWORD protection;
    if (!VirtualProtect(near_code, NEAR_BYTES, PAGE_EXECUTE_READ, &protection)) return "VirtualProtect failed";
    FlushInstructionCache(GetCurrentProcess(), near_code, NEAR_BYTES);
    return NULL;
}

// The site's instruction becomes a rel32 call of a near jump, nops after it.
static const char *patch_call(DWORD rva, const BYTE *expected, size_t size, int slot) {
    BYTE call[8] = {0xe8, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    int32_t offset = (int32_t)(near_code + slot * NEAR_SLOT - (engine + rva + 5));
    memcpy(call + 1, &offset, 4);
    return api->patch(engine + rva, expected, call, size);
}

static const char *install_custom(void) {
    const char *error = S2_CHECK_ENGINE(api, unitdetail_checks);
    if (!error) error = api->hook(engine + BANDS_RVA, bands_prologue, sizeof bands_prologue, (void *)bands_hook, (void **)&original_bands);
    if (!error)
        error = api->hook(engine + START_CLAMP_RVA, start_clamp_prologue, sizeof start_clamp_prologue, (void *)start_clamp_hook,
                          (void **)&original_start_clamp);
    // Loaded after the start, the asked value is stale by now; checked once the hook is in, so no first clamp is missed.
    BYTE *device = *(BYTE **)(engine + RENDER_DEVICE_RVA);
    if (!error && device && *(void **)(device + DEVICE_INTERFACE_OFFSET)) start_seen = TRUE;
    if (!error) error = api->patch(engine + VIEW_SKIP_RVA, view_skip, view_skip_below, sizeof view_skip);
    if (!error) error = patch_call(LIST_CONVERT_CALL_RVA, list_convert_call, sizeof list_convert_call, 0);
    if (!error) error = patch_call(NODE_LOAD_RVA, node_load, sizeof node_load, 1);
    if (!error) error = patch_call(TEXTURES_LOAD_RVA, textures_load, sizeof textures_load, 2);
    if (error) return error;
    api->register_switch("unitdetail", &unitdetail_on, NULL);
    api->log_line("unitdetail: Custom offered: shared pose %.0f m, no variant %.0f m, sprite %.0f m, large sprite %.0f m, facial %.0f m (sprite spread %.0f)",
                  custom_metres[0], custom_metres[1], custom_metres[2], custom_metres[3], custom_metres[5], custom_spread);
    return NULL;
}

static const char *install_corpses(BOOL limited) {
    if (!limited) return "off (corpse_despawn_time in s2prof.ini: the game's own time)";
    const char *error = S2_CHECK_ENGINE(api, corpses_checks);
    BYTE load[sizeof corpse_limit_load] = {0xf3, 0x0f, 0x10, 0x05};
    int32_t offset = (int32_t)(near_code + NEAR_CORPSE_LIMIT - (engine + CORPSE_LIMIT_LOAD_RVA + sizeof load));
    memcpy(load + 4, &offset, 4);
    if (!error) error = api->patch(engine + CORPSE_LIMIT_LOAD_RVA, corpse_limit_load, load, sizeof load);
    if (error) return error;
    if (corpse_seconds == FLT_MAX) api->log_line("unitdetail: fallen soldiers stay for the whole battle");
    else api->log_line("unitdetail: fallen soldiers stay %.0f s", corpse_seconds);
    return NULL;
}

__declspec(dllexport) const char *s2_module_main(const S2Api *host) {
    api = host;
    engine = host->engine;
    wchar_t path[MAX_PATH];
    ini_path(path);
    read_distances(path);
    BOOL limited = read_corpse_time(path);
    const char *error = fill_near();
    if (error) return error;
    api->end_fix(install_custom());
    api->begin_fix("corpses");
    return install_corpses(limited);
}
