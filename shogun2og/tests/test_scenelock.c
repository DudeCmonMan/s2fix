#include "s2module.h"
#include <stdint.h>
#include <stdio.h>

// Both nodes' locks must spin longer with the fix on and get the engine's own count back with it off.
#define ENGINE_BYTES 0x1500000
#define LOCK_OFFSET 0x204
#define ENGINE_SPIN 10000
#define TURNS 6

typedef uintptr_t(__attribute__((thiscall)) *LockedAddFn)(BYTE *node, void *a1, void *a2, void *a3, void *a4, void *a5, void *a6, void *a7, void *a8,
                                                          void *a9, void *a10);

static BYTE nodes[2][LOCK_OFFSET + sizeof(CRITICAL_SECTION)];
static volatile LONG fixes_on = 1, *longer_spin;
static LockedAddFn locked_add;
static int adds, failures;

static uintptr_t __attribute__((thiscall)) engine_add(BYTE *node, void *a1, void *a2, void *a3, void *a4, void *a5, void *a6, void *a7, void *a8,
                                                      void *a9, void *a10) {
    (void)node, (void)a1, (void)a2, (void)a3, (void)a4, (void)a5, (void)a6, (void)a7, (void)a8, (void)a9;
    adds++;
    return (uintptr_t)a10;
}

static const char *hook(BYTE *target, const BYTE *prologue, size_t size, const void *replacement, void **original) {
    (void)target, (void)prologue, (void)size;
    locked_add = (LockedAddFn)(uintptr_t)replacement;
    *original = (void *)engine_add;
    return NULL;
}

static void register_switch(const char *name, volatile LONG *flag, void (*report)(BOOL start)) {
    (void)name, (void)report;
    longer_spin = flag;
}

static ULONG_PTR spin_of(int n) {
    return ((CRITICAL_SECTION *)(nodes[n] + LOCK_OFFSET))->SpinCount;
}

static void take_turns(const char *when, ULONG_PTR expected) {
    for (int turn = 0; turn < TURNS; turn++)
        if (locked_add(nodes[turn & 1], 0, 0, 0, 0, 0, 0, 0, 0, 0, (void *)(uintptr_t)(turn + 1)) != (uintptr_t)turn + 1) failures++;
    BOOL ok = spin_of(0) == expected && spin_of(1) == expected;
    printf("%s %s: spin counts %lx and %lx, %lx expected\n", ok ? "ok  " : "FAIL", when, (unsigned long)spin_of(0), (unsigned long)spin_of(1),
           (unsigned long)expected);
    failures += !ok;
}

int main(void) {
    for (int n = 0; n < 2; n++) InitializeCriticalSectionAndSpinCount((CRITICAL_SECTION *)(nodes[n] + LOCK_OFFSET), ENGINE_SPIN);
    ULONG_PTR engine_spin = spin_of(0);
    HMODULE module = LoadLibraryA("modules/scenelock.dll");
    S2ModuleMain module_main = module ? (S2ModuleMain)(void *)GetProcAddress(module, "s2_module_main") : NULL;
    S2Api api = {.engine = VirtualAlloc(NULL, ENGINE_BYTES, MEM_RESERVE, PAGE_NOACCESS), .hook = hook, .register_switch = register_switch, .fix_enabled = &fixes_on};
    const char *error = module_main ? module_main(&api) : "cannot load modules/scenelock.dll";
    if (error || !longer_spin) {
        printf("FAIL: %s\n", error ? error : "no switch");
        return 1;
    }
    volatile LONG *longer = (volatile LONG *)(void *)GetProcAddress(module, "spin_count");
    CRITICAL_SECTION reference;
    InitializeCriticalSectionAndSpinCount(&reference, ENGINE_SPIN);
    SetCriticalSectionSpinCount(&reference, (DWORD)*longer);
    take_turns("the fix on", reference.SpinCount);
    *longer_spin = 0;
    take_turns("its switch off", engine_spin);
    *longer_spin = 1;
    take_turns("on again", reference.SpinCount);
    fixes_on = 0;
    take_turns("Apply Fixes off", engine_spin);
    failures += adds != 4 * TURNS;
    printf(failures ? "test_scenelock: FAILED\n" : "test_scenelock: passed\n");
    return failures != 0;
}
