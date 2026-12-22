#include "graphicsreset.c"

// A rebuild presents the loading screen and calls listeners that expect main, so another thread's frame must leave it.
#define ENGINE_BYTES 0x1ca0000

static BYTE engine_state[RESET_FLAG + 0x100];
static volatile DWORD drawing_thread;
static RecoveryFn recovery;
static int rebuilds, checks, failures;

static void log_nothing(const char *format, ...) {
    (void)format;
}

static BYTE __attribute__((thiscall)) stand_in_recovery(BYTE *engine) {
    rebuilds += engine[RESET_FLAG];
    engine[RESET_FLAG] = 0;
    return 1;
}

static const char *stand_in_hook(BYTE *target, const BYTE *prologue, size_t size, const void *replacement, void **original) {
    (void)prologue, (void)size;
    if (target != host.engine + RECOVERY_RVA) return NULL;
    recovery = (RecoveryFn)(uintptr_t)replacement;
    *original = (void *)stand_in_recovery;
    return NULL;
}

static void check(BOOL right, const char *what) {
    checks++;
    if (right) return;
    failures++;
    printf("test_graphicsreset: FAIL: %s\n", what);
}

int main(void) {
    BYTE *engine = VirtualAlloc(NULL, ENGINE_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    *(BYTE **)(engine + ENGINE_GLOBAL_RVA) = engine_state;
    graphics_reset_init(&(GraphicsResetHost){engine, log_nothing, stand_in_hook, &drawing_thread}, NULL);
    recovery(engine_state);
    check(!rebuilds && !graphics_reset_pending(), "a frame without a request rebuilt or had one pending");
    graphics_reset_request("the test");
    check(graphics_reset_pending(), "the request isn't pending");
    drawing_thread = GetCurrentThreadId();
    recovery(engine_state);
    check(!rebuilds && graphics_reset_pending(), "a frame another thread draws took the request");
    drawing_thread = 0;
    recovery(engine_state);
    check(rebuilds == 1 && !graphics_reset_pending(), "the next frame main draws didn't take the request");
    recovery(engine_state);
    check(rebuilds == 1, "the request ran twice");
    last_rebuild_end -= MIN_GAP_MS;
    graphics_reset_request("the test");
    engine_state[RESET_FLAG] = 1;
    recovery(engine_state);
    check(rebuilds == 2 && !graphics_reset_pending(), "a request beside the engine's own rebuild didn't share it");
    printf("test_graphicsreset: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
