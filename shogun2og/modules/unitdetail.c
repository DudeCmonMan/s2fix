#include "../s2module.h"
#include "../checks/unitdetail.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <wchar.h>

// unitdetail: Unit Detail's Custom (4) is Ultra (3) with the ini's distances. The game saves 4, and ignores it without
// s2fix. Code that compares the setting with Ultra has to take 4 too. Switched off, Custom draws as Ultra.
// corpses: how long dead soldiers stay, at any Unit Detail.
#define ENGINE_GLOBAL_RVA 0x1c9a920
// The render device and its D3D11 device: there once the start-up clamp has run.
#define RENDER_DEVICE_RVA 0x1c9a93c
#define DEVICE_INTERFACE_OFFSET 0xb8
// The distance bands: thiscall display: out[6] (squared: shared pose, no variant, sprite, large sprite, shared x
// feather, facial), quality, camera flag, forced flag; ret 0x10.
#define BANDS_RVA 0x297220
// The sprite spread tweaker; each soldier's creation sets it by quality, and leaves it as it is at 4.
#define SPREAD_RVA 0x1a6a870
#define TWEAKER_VALUE 0x5c
// Engine: Unit Detail, the copy the render nodes read, the value its setter was asked for at start, the hardware's
// highest.
#define UD_VALUE 0x698d8
#define UD_COPY 0x69948
#define UD_ASKED 0x69c6c
#define UD_HIGHEST 0x699b8
// The start-up clamp runs after the saved settings went through their setters, which keep a value above the highest
// only as asked.
#define START_CLAMP_RVA 0x13f9310
// The render copy's readers: the Variant and Vegetation nodes' Reflection View registrations and the Variant node's
// per-view skip (jne becomes jb, so 4 passes as 3), and the Variant node's two loads (its instance textures, the copy it
// keeps at +0x7c), which read it through render_quality.
#define VARIANT_REFLECTION_RVA 0x14e1103
#define VEGETATION_REFLECTION_RVA 0x1445aa9
#define VIEW_SKIP_RVA 0x14bbc23
#define TEXTURES_LOAD_RVA 0x14b25ea
#define NODE_LOAD_RVA 0x14b237e
// The front end's graphics options push Unit Detail's labels, 0 to the highest, to the dropdown (call site, push).
#define LIST_CALL_RVA 0x11caa37
#define LIST_PUSH_RVA 0xe7d820
#define LIST_CHARS 512
// The dead-soldier limit's one reader, the set-up of the per-soldier update job: movss xmm0,[ebx+0x268].
#define CORPSE_LIMIT_LOAD_RVA 0x2f225e
#define ULTRA 3
#define CUSTOM 4
#define BANDS 6
// Ultra's sprite spread over its sprite distance squared; large models get twice the spread against a band 1.5 times
// as far at every quality.
#define SPREAD_PER_SPRITE_SQUARED 0.8f
#define LARGE_SPRITE_RATIO 1.5f

typedef float *(__attribute__((thiscall)) *BandsFn)(BYTE *display, float *out, int quality, int camera_flag, int forced_flag);
typedef void(__attribute__((thiscall)) *StartClampFn)(BYTE *engine_object);
typedef struct {
    DWORD length, capacity;
    wchar_t *text;
} EngineWString;
typedef void(__attribute__((thiscall)) *ListPushFn)(BYTE *self, EngineWString *list);

static const BYTE bands_prologue[] = {0x83, 0xec, 0x10, 0x80, 0x7c, 0x24, 0x20, 0x00};
static const BYTE start_clamp_prologue[] = {0x56, 0x8b, 0xf1, 0x8b, 0x0d, 0x3c, 0xa9, 0xc9, 0x11};
static const BYTE reflection_branch[] = {0x75}, reflection_below[] = {0x72};
static const BYTE view_skip[] = {0x0f, 0x85, 0xb5, 0x00, 0x00, 0x00}, view_skip_below[] = {0x0f, 0x82, 0xb5, 0x00, 0x00, 0x00};
static const BYTE copy_load[] = {0x8b, 0x80, 0x48, 0x99, 0x06, 0x00};
static const BYTE list_call[] = {0xe8, 0xe4, 0x2d, 0xcb, 0xff};
static const wchar_t custom_entry[] = L"|Custom";
static const BYTE corpse_limit_load[] = {0xf3, 0x0f, 0x10, 0x83, 0x68, 0x02, 0x00, 0x00};
// Ultra's distances in metres (out[] order, feather unused) and each quality's sprite spread.
static const float ultra_metres[BANDS] = {50, 100, 100, 150, 0, 10};
static const float game_spread[ULTRA + 1] = {0, 5000, 6500, 8000};
static const wchar_t *const distance_keys[BANDS] = {L"custom_shared_pose_distance", L"custom_variant_model_distance", L"custom_sprite_distance",
                                                    L"custom_large_sprite_distance", NULL, L"custom_facial_animation_distance"};
static const float custom_defaults[BANDS] = {50, 100, 200, 300, 0, 10};

volatile LONG unitdetail_on = 1;

static const S2Api *api;
static BYTE *engine;
static BandsFn original_bands;
static StartClampFn original_start_clamp;
static float custom_metres[BANDS], band_scale[BANDS], custom_spread, corpse_seconds;
static BOOL spread_set, start_seen;

// Custom's bands are Ultra's, field-of-view factor included, scaled to the ini's distances.
static float *__attribute__((thiscall)) bands_hook(BYTE *display, float *out, int quality, int camera_flag, int forced_flag) {
    float *spread = (float *)(engine + SPREAD_RVA + TWEAKER_VALUE);
    if (quality != CUSTOM) {
        // Leaving Custom in a battle: the spread this quality's soldiers are created with.
        if (spread_set) *spread = game_spread[quality];
        spread_set = FALSE;
        return original_bands(display, out, quality, camera_flag, forced_flag);
    }
    float *result = original_bands(display, out, ULTRA, camera_flag, forced_flag);
    // Either flag makes the engine use fixed bands instead of the quality's.
    BOOL scaled = unitdetail_on && !(BYTE)camera_flag && !(BYTE)forced_flag;
    if (scaled)
        for (int i = 0; i < BANDS; i++) out[i] *= band_scale[i];
    *spread = scaled ? custom_spread : game_spread[ULTRA];
    spread_set = TRUE;
    return result;
}

static void __attribute__((thiscall)) start_clamp_hook(BYTE *engine_object) {
    original_start_clamp(engine_object);
    if (start_seen) return;
    start_seen = TRUE;
    if (*(DWORD *)(engine_object + UD_ASKED) != CUSTOM || *(DWORD *)(engine_object + UD_HIGHEST) != ULTRA) return;
    *(DWORD *)(engine_object + UD_VALUE) = *(DWORD *)(engine_object + UD_COPY) = CUSTOM;
    api->log_line("unitdetail: the saved Unit Detail choice Custom kept");
}

// Custom after the game's entries, as value 4, when they reach Ultra.
static void __attribute__((thiscall)) list_push(BYTE *self, EngineWString *list) {
    static wchar_t text[LIST_CHARS];
    BYTE *engine_object = *(BYTE **)(engine + ENGINE_GLOBAL_RVA);
    size_t extra = wcslen(custom_entry);
    if (*(DWORD *)(engine_object + UD_HIGHEST) != ULTRA || !list->text || list->length + extra >= LIST_CHARS) {
        ((ListPushFn)(engine + LIST_PUSH_RVA))(self, list);
        return;
    }
    memcpy(text, list->text, list->length * sizeof *text);
    wcscpy(text + list->length, custom_entry);
    EngineWString ours = {list->length + (DWORD)extra, list->length + (DWORD)extra, text};
    ((ListPushFn)(engine + LIST_PUSH_RVA))(self, &ours);
}

void render_quality(void);
__asm__(".text\n.intel_syntax noprefix\n"
        ".globl _render_quality\n"
        "_render_quality:\n"
        "  mov eax, dword ptr [eax+0x69948]\n"
        "  cmp eax, 3\n"
        "  jbe 1f\n"
        "  mov eax, 3\n"
        "1:\n"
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

static const char *patch_call(DWORD rva, const BYTE *expected, void *target) {
    BYTE call[5] = {0xe8};
    int32_t offset = (int32_t)((BYTE *)target - (engine + rva + 5));
    memcpy(call + 1, &offset, 4);
    return api->patch(engine + rva, expected, call, sizeof call);
}

static const char *patch_load(DWORD rva, void *stub) {
    BYTE call[sizeof copy_load] = {0xe8, 0, 0, 0, 0, 0x90};
    int32_t offset = (int32_t)((BYTE *)stub - (engine + rva + 5));
    memcpy(call + 1, &offset, 4);
    return api->patch(engine + rva, copy_load, call, sizeof call);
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
    if (!error) error = api->patch(engine + VARIANT_REFLECTION_RVA, reflection_branch, reflection_below, 1);
    if (!error) error = api->patch(engine + VEGETATION_REFLECTION_RVA, reflection_branch, reflection_below, 1);
    if (!error) error = api->patch(engine + VIEW_SKIP_RVA, view_skip, view_skip_below, sizeof view_skip);
    if (!error) error = patch_load(TEXTURES_LOAD_RVA, (void *)render_quality);
    if (!error) error = patch_load(NODE_LOAD_RVA, (void *)render_quality);
    if (!error) error = patch_call(LIST_CALL_RVA, list_call, (void *)list_push);
    if (error) return error;
    api->register_switch("unitdetail", &unitdetail_on, NULL);
    api->log_line("unitdetail: Custom offered: shared pose %.0f m, no variant %.0f m, sprite %.0f m, large sprite %.0f m, facial %.0f m (sprite spread %.0f)",
                  custom_metres[0], custom_metres[1], custom_metres[2], custom_metres[3], custom_metres[5], custom_spread);
    return NULL;
}

static const char *install_corpses(const wchar_t *path) {
    if (!read_corpse_time(path)) return "off (corpse_despawn_time in s2prof.ini: the game's own time)";
    const char *error = S2_CHECK_ENGINE(api, corpses_checks);
    BYTE load[sizeof corpse_limit_load] = {0xf3, 0x0f, 0x10, 0x05};
    float *limit = &corpse_seconds;
    memcpy(load + 4, &limit, 4);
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
    api->end_fix(install_custom());
    api->begin_fix("corpses");
    return install_corpses(path);
}
