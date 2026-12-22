#pragma once
#include <windows.h>

// Asks the engine to rebuild every GPU resource through its own recovery, and tells the fixes around every rebuild.

typedef struct {
    BYTE *engine;
    void (*log_line)(const char *format, ...);
    const char *(*hook)(BYTE *target, const BYTE *prologue, size_t size, const void *replacement, void **original);
    volatile DWORD *render_thread;
} GraphicsResetHost;

// NULL once the engine's recovery is hooked, else why requests can't run; listeners are kept either way.
const char *graphics_reset_init(const GraphicsResetHost *host, const char *unavailable);
// FALSE, the reason logged, when a request now would be dropped.
BOOL graphics_reset_allowed(const char *reason);
// Any thread; runs in the next frame main draws. reason is kept until then: a string literal, or one that lives as long.
void graphics_reset_request(const char *reason);
// TRUE until that frame.
BOOL graphics_reset_pending(void);
// On main, any cause: before each GPU release (may repeat), after each re-creation.
void graphics_reset_listen(void (*before)(void), void (*after)(void));
// For the snapshot.
void graphics_reset_describe(char *out, size_t size);
