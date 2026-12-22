#define _WIN32_WINNT 0x0A00
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <imm.h>
#include <errno.h>
#include <intrin.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "s2module.h"
#include "hook.h"
#include "report.h"
#include "fixgroups.h"
#include "graphicsreset.h"
#include "checks/s2prof.h"

#ifndef S2FIX_VERSION
#define S2FIX_VERSION "local build"
#endif

#define CAPTURE_SECONDS 20
#define PROGRESS_SECONDS 5
#define AB_SEGMENT_SECONDS 2
#define HOTKEY_POLL_TICKS 50
#define OTHER_THREAD_TICK_INTERVAL 10
#define MAX_THREADS 512
#define MAX_MODULES 1024
#define MAX_DEPTH 64
// Deeper stack scans find more frames but cost more.
#define FULL_RATE_SCAN_BYTES (32 * 1024)
#define OTHER_SCAN_BYTES (8 * 1024)
#define MAX_EXEC_RANGES 4
#define INDEX_SIZE (1u << 20)
#define TOP_OTHER_THREADS 6
#define TOP_MODULES 5
#define TIMER_HIGH_RESOLUTION 0x2
#define THREAD_BASIC_INFORMATION_CLASS 0
#define THREAD_WIN32_START_ADDRESS_CLASS 9
#define STATUS_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004L)
#define MAX_SWITCHES 128
#define MAX_FIXES 128
#define MAX_FIX_NAME 32
#define MAX_HANDOFF_CALLBACKS 16
#define ENGINE_PREFERRED_BASE 0x10000000u
#define MAX_CRASH_REPORTS 8
#define CPP_EXCEPTION_CODE 0xe06d7363u
#define ENGINE_MODULE L"empire.retail.dll"
// The targeted build: the May 2023 Steam update.
#define ENGINE_TIMESTAMP 0x645e92bbu
#define ENGINE_IMAGE_SIZE 0x1d88000u
#define BUILD_WARNING L"s2fix is not running with the targeted Shogun 2 build, not all fixes may work!"
#define WAIT_STEP_MS 100
// The engine's present (thiscall) runs once a frame, in DX9 and DX11 alike.
#define PRESENT_RVA 0x1401ce0
static const BYTE present_prologue[] = {0xff, 0x81, 0xcc, 0x9c, 0x06, 0x00};
// The main tick stores its u64 timestamp here, low dword first; counting the changes counts frames.
#define FRAME_STAMP_STORE_RVA 0xb68d0
#define FRAME_STAMP_RVA 0x17cc340
static const BYTE frame_stamp_store[] = {0xa3, 0x40, 0xc3, 0x7c, 0x11};
// The engine's device global holds its D3D11 or D3D9 device; their vtables tell the two apart.
#define DEVICE_GLOBAL_RVA 0x1c9a93c
#define D3D11_DEVICE_VTABLE_RVA 0x17666f8
#define D3D9_DEVICE_VTABLE_RVA 0x1766c68
// The D3D11 device object exists before its ID3D11Device: null here means not created yet.
#define D3D11_DEVICE_INTERFACE 0xb8
#define DX9_MESSAGE L"Game launched with DX9, s2fix will not load the DX11 fixes."
#define LATE_MESSAGE                                                                                                      \
    L"s2fix was loaded after the game set up its graphics, so some of its fixes are off this session. Keep s2fix's "  \
    L"d3d11.dll in the game folder so it loads with the game."
// The engine's D3D11 device creation (thiscall, ret 0x18): the device, then its swap chain.
#define CREATE_DEVICE_RVA 0x145fdb0
static const BYTE create_device_prologue[] = {0x83, 0xec, 0x0c, 0x53, 0x56};
// Its D3D11CreateDevice Flags argument: push 1, D3D11_CREATE_DEVICE_SINGLETHREADED.
#define DEVICE_FLAGS_RVA 0x145fe67
static const BYTE single_threaded_flags[] = {0x6a, 0x01}, multithreaded_flags[] = {0x6a, 0x00};
// Past this the device is created without the fixes, which install far sooner.
#define HOLD_WAIT_MS 30000
static const char *const mode_names[2] = {"off", "on"};

typedef enum { ENGINE_NOT_LOADED, ENGINE_TARGETED, ENGINE_MODIFIED, ENGINE_OTHER } EngineBuild;
static const char *const engine_build_names[] = {"not loaded", "the targeted build", "the targeted build, modified by another mod",
                                                 "a different build"};

// The targeted build's code and data sections; a mod's copy of the engine that keeps them may add sections after them.
static const struct {
    char name[IMAGE_SIZEOF_SHORT_NAME];
    DWORD address, size;
} targeted_sections[] = {{".text", 0x1000, 0x159fc3e}, {".rdata", 0x15a1000, 0x1f2ae8}, {".data", 0x1794000, 0x51d52c}, {"_RDATA", 0x1cb2000, 0x2608}};

// The 32-bit layouts WOW64 returns.
typedef struct {
    LARGE_INTEGER kernel_time, user_time, create_time;
    ULONG wait_time;
    PVOID start_address;
    HANDLE process_id, thread_id;
    LONG priority, base_priority;
    ULONG context_switches, thread_state, wait_reason;
} SystemThread;

typedef struct {
    ULONG next_entry_offset, thread_count;
    BYTE skipped_before_pid[0x3c];
    HANDLE process_id;
    BYTE skipped_before_threads[0x70];
    SystemThread threads[];
} SystemProcess;

_Static_assert(sizeof(SystemThread) == 0x40, "SYSTEM_THREAD_INFORMATION layout");
_Static_assert(offsetof(SystemProcess, process_id) == 0x44, "SYSTEM_PROCESS_INFORMATION layout");
_Static_assert(offsetof(SystemProcess, threads) == 0xb8, "SYSTEM_PROCESS_INFORMATION layout");

typedef struct {
    LONG exit_status;
    PVOID teb;
    HANDLE process_id, thread_id;
    ULONG_PTR affinity;
    LONG priority, base_priority;
} ThreadBasicInfo;

typedef HRESULT(WINAPI *GetThreadDescriptionFn)(HANDLE, PWSTR *);
typedef BYTE(__attribute__((thiscall)) *PresentFn)(BYTE *engine);
typedef BYTE(__attribute__((thiscall)) *CreateDeviceFn)(BYTE *device, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD);
#define DLL_LOADED 1
typedef struct {
    ULONG flags;
    const UNICODE_STRING *full_name, *base_name;
    void *base;
    ULONG size;
} DllLoaded;
typedef void(CALLBACK *DllNotificationFn)(ULONG reason, const DllLoaded *loaded, void *context);
NTSTATUS NTAPI LdrRegisterDllNotification(ULONG flags, DllNotificationFn callback, void *context, void **cookie);

typedef struct {
    const char *name;
    volatile LONG *flag;
    void (*report)(BOOL start);
} Switch;

typedef enum { FIX_INSTALLED, FIX_OFF, FIX_REFUSED } FixState;

typedef struct {
    char name[MAX_FIX_NAME], module[MAX_PATH];
    FixState state;
    // From the fixes folder, so in the closing line.
    BOOL counted;
    int first_switch;
} FixRecord;

typedef struct {
    DWORD id;
    HANDLE handle;
    BOOL is_main, full_rate;
    uintptr_t start_address, stack_base;
    char name[128];
    ULONG64 cycles_mark, cycles[2];
    ULONG switches_mark, switches[2];
    uint32_t samples[2];
} Thread;

typedef struct {
    uintptr_t base, end;
    uintptr_t exec_begin[MAX_EXEC_RANGES], exec_end[MAX_EXEC_RANGES];
    int exec_count;
    char name[64];
} Module;

typedef struct {
    uint32_t thread, depth, count;
    size_t frames_at;
} StackEntry;

typedef struct {
    BOOL alternating;
    Switch *mode_switch;
    uint32_t ticks, frames[2], page_faults[2];
    double seconds[2], tsc_hz;
} CaptureStats;

volatile LONG fixes_enabled;
static wchar_t output_dir[MAX_PATH], fixes_dir[MAX_PATH], config_path[MAX_PATH];
static HANDLE console_output;
static volatile LONG crash_reports;
static char run_id[32];
static int capture_number = 1;
static BYTE *engine;
static EngineBuild engine_build;
static BOOL device_readable;
static volatile LONG build_warning_open;
static HANDLE engine_event, renderer_event;
static volatile LONG hold_ran;
static BOOL renderer_dx9;
static CreateDeviceFn original_create_device;
static char device_hooks_error[192];
static const char *device_flags_error;
static HHOOK button_hook;
static volatile uint32_t *frame_stamp;
static BOOL hotkey_was_down[256];
static Thread threads[MAX_THREADS];
static int thread_count;
static ULONG switch_readings[MAX_THREADS];
static Module modules[MAX_MODULES];
static int module_count;
static StackEntry *entries;
static size_t entry_count, entry_capacity;
static uintptr_t *frame_pool;
static size_t frame_pool_count, frame_pool_capacity;
static uint32_t *stack_index;
static BYTE *stack_copy;
static Switch switches[MAX_SWITCHES] = {{"fixes", &fixes_enabled, NULL}};
static int switch_count = 1;
static FixRecord fix_records[MAX_FIXES];
static int fix_count;
// The installing fix's index + 1, which is also its write group; 0 when none.
static int open_fix;
static char loading_module[MAX_PATH];
static BOOL loading_fixes;
static PresentFn original_present;
static const char *present_error = "not installed yet";
static volatile DWORD main_thread_id;
static volatile DWORD render_thread;
static volatile LONG frames_overlap;
static void (*handoff_callbacks[MAX_HANDOFF_CALLBACKS])(void);
static volatile LONG handoff_callback_count;
static SRWLOCK handoff_lock = SRWLOCK_INIT;
static const char *renderer_name = "no render device yet";

static void output_path(wchar_t *path, const char *name) {
    char file[MAX_PATH];
    snprintf(file, sizeof file, "%s_%s", run_id, name);
    wcscpy(path, output_dir);
    wcscat(path, L"\\");
    size_t used = wcslen(path);
    MultiByteToWideChar(CP_UTF8, 0, file, -1, path + used, MAX_PATH - used);
}

static void console_line(const char *line, int length) {
    DWORD written;
    if (console_output) WriteFile(console_output, line, length, &written, NULL);
}

static int format_line(char *line, size_t size, const char *format, va_list args) {
    int length = vsnprintf(line, size - 1, format, args);
    if (length > (int)size - 2) length = size - 2;
    line[length++] = '\n';
    return length;
}

static void log_line(const char *format, ...) {
    char line[1024];
    va_list args;
    va_start(args, format);
    int length = format_line(line, sizeof line, format, args);
    va_end(args);
    wchar_t path[MAX_PATH];
    output_path(path, "s2prof.log");
    // CRLF, as stdio's text mode wrote it.
    char text[2 * sizeof line];
    int text_length = 0;
    for (int i = 0; i < length; i++) {
        if (line[i] == '\n') text[text_length++] = '\r';
        text[text_length++] = line[i];
    }
    // One append per line on an append-only handle; stdio's "a" seeks then writes, so concurrent lines overwrote each other.
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD written;
    if (file == INVALID_HANDLE_VALUE || !WriteFile(file, text, text_length, &written, NULL)) MessageBeep(MB_ICONHAND);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    console_line(line, length);
}

static void find_frame_stamp(void) {
    if (frame_stamp) return;
    if (engine && code_matches(engine + FRAME_STAMP_STORE_RVA, frame_stamp_store, sizeof frame_stamp_store)) {
        frame_stamp = (volatile uint32_t *)(engine + FRAME_STAMP_RVA);
        return;
    }
    log_line("FPS counter disabled: %s", engine ? "engine code differs from the analysed build" : "empire.retail.dll not loaded");
}

static int compare_modules(const void *a, const void *b) {
    uintptr_t x = ((const Module *)a)->base, y = ((const Module *)b)->base;
    return x < y ? -1 : x > y;
}

static void read_exec_ranges(Module *module) {
    const BYTE *base = (const BYTE *)module->base;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
    module->exec_count = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections && module->exec_count < MAX_EXEC_RANGES; i++, section++)
        if (section->Characteristics & IMAGE_SCN_MEM_EXECUTE) {
            module->exec_begin[module->exec_count] = module->base + section->VirtualAddress;
            module->exec_end[module->exec_count++] = module->base + section->VirtualAddress + section->Misc.VirtualSize;
        }
}

static BOOL collect_modules(void) {
    HMODULE handles[MAX_MODULES];
    DWORD needed;
    if (!EnumProcessModules(GetCurrentProcess(), handles, sizeof handles, &needed)) {
        log_line("EnumProcessModules failed: %lu", GetLastError());
        return FALSE;
    }
    if (needed > sizeof handles) {
        log_line("more than %d modules loaded", MAX_MODULES);
        return FALSE;
    }
    module_count = needed / sizeof(HMODULE);
    for (int i = 0; i < module_count; i++) {
        MODULEINFO info;
        GetModuleInformation(GetCurrentProcess(), handles[i], &info, sizeof info);
        modules[i].base = (uintptr_t)info.lpBaseOfDll;
        modules[i].end = modules[i].base + info.SizeOfImage;
        GetModuleBaseNameA(GetCurrentProcess(), handles[i], modules[i].name, sizeof modules[i].name);
        read_exec_ranges(&modules[i]);
    }
    qsort(modules, module_count, sizeof *modules, compare_modules);
    return TRUE;
}

static const Module *module_of(uintptr_t address) {
    int low = 0, high = module_count - 1;
    while (low <= high) {
        int middle = (low + high) / 2;
        if (address < modules[middle].base) high = middle - 1;
        else if (address >= modules[middle].end) low = middle + 1;
        else return &modules[middle];
    }
    return NULL;
}

static void format_address(char *out, size_t size, uintptr_t address) {
    const Module *module = module_of(address);
    if (module) snprintf(out, size, "%s+0x%lx", module->name, (unsigned long)(address - module->base));
    else snprintf(out, size, "0x%lx", (unsigned long)address);
}

static uintptr_t main_entry_point(void) {
    BYTE *base = (BYTE *)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS *headers = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    return (uintptr_t)(base + headers->OptionalHeader.AddressOfEntryPoint);
}

static void read_thread_name(Thread *thread) {
    GetThreadDescriptionFn get_description = (GetThreadDescriptionFn)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription");
    PWSTR description = NULL;
    if (!get_description || FAILED(get_description(thread->handle, &description))) return;
    WideCharToMultiByte(CP_UTF8, 0, description, -1, thread->name, sizeof thread->name, NULL, NULL);
    LocalFree(description);
}

static BOOL collect_threads(void) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        log_line("CreateToolhelp32Snapshot failed: %lu", GetLastError());
        return FALSE;
    }
    DWORD process_id = GetCurrentProcessId(), sampler_id = GetCurrentThreadId();
    uintptr_t entry_point = main_entry_point();
    THREADENTRY32 entry = {.dwSize = sizeof entry};
    thread_count = 0;
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != process_id || entry.th32ThreadID == sampler_id) continue;
        if (thread_count == MAX_THREADS) {
            log_line("more than %d threads", MAX_THREADS);
            CloseHandle(snapshot);
            return FALSE;
        }
        HANDLE handle = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
        if (!handle) continue;
        Thread *thread = &threads[thread_count];
        memset(thread, 0, sizeof *thread);
        thread->id = entry.th32ThreadID;
        thread->handle = handle;
        ThreadBasicInfo basic;
        NTSTATUS status = NtQueryInformationThread(handle, (THREADINFOCLASS)THREAD_BASIC_INFORMATION_CLASS, &basic, sizeof basic, NULL);
        if (status < 0) {
            log_line("ThreadBasicInformation failed for %lu: 0x%08lx", thread->id, (unsigned long)status);
            CloseHandle(handle);
            continue;
        }
        thread->stack_base = (uintptr_t)((NT_TIB *)basic.teb)->StackBase;
        NtQueryInformationThread(handle, (THREADINFOCLASS)THREAD_WIN32_START_ADDRESS_CLASS, &thread->start_address, sizeof thread->start_address, NULL);
        thread->is_main = thread->start_address == entry_point;
        read_thread_name(thread);
        // The drawing threads do main-thread work, so they're sampled at main's rate.
        thread->full_rate = thread->is_main || !strncmp(thread->name, "overhaul", 8) || !strcmp(thread->name, "pipeline");
        thread_count++;
    }
    CloseHandle(snapshot);
    return TRUE;
}

static BOOL read_context_switches(void) {
    ULONG size = 1 << 20;
    void *buffer = NULL;
    NTSTATUS status;
    do {
        free(buffer);
        size += 1 << 16;
        buffer = malloc(size);
        status = NtQuerySystemInformation(SystemProcessInformation, buffer, size, &size);
    } while (status == STATUS_INFO_LENGTH_MISMATCH);
    if (status < 0) {
        log_line("NtQuerySystemInformation failed: 0x%08lx", (unsigned long)status);
        free(buffer);
        return FALSE;
    }
    DWORD process_id = GetCurrentProcessId();
    for (SystemProcess *process = buffer;; process = (SystemProcess *)((BYTE *)process + process->next_entry_offset)) {
        if ((DWORD)(uintptr_t)process->process_id == process_id) {
            for (ULONG i = 0; i < process->thread_count; i++)
                for (int t = 0; t < thread_count; t++)
                    if (threads[t].id == (DWORD)(uintptr_t)process->threads[i].thread_id) switch_readings[t] = process->threads[i].context_switches;
            free(buffer);
            return TRUE;
        }
        if (!process->next_entry_offset) break;
    }
    free(buffer);
    log_line("own process missing from SystemProcessInformation");
    return FALSE;
}

static BOOL mark_counters(void) {
    if (!read_context_switches()) return FALSE;
    for (int i = 0; i < thread_count; i++) {
        QueryThreadCycleTime(threads[i].handle, &threads[i].cycles_mark);
        threads[i].switches_mark = switch_readings[i];
    }
    return TRUE;
}

static BOOL accumulate_counters(int mode) {
    if (!read_context_switches()) return FALSE;
    for (int i = 0; i < thread_count; i++) {
        Thread *thread = &threads[i];
        ULONG64 cycles = 0;
        QueryThreadCycleTime(thread->handle, &cycles);
        thread->cycles[mode] += cycles - thread->cycles_mark;
        thread->switches[mode] += switch_readings[i] - thread->switches_mark;
        thread->cycles_mark = cycles;
        thread->switches_mark = switch_readings[i];
    }
    return TRUE;
}

static BOOL in_exec_range(const Module *module, uintptr_t address) {
    for (int i = 0; i < module->exec_count; i++)
        if (address >= module->exec_begin[i] + 8 && address < module->exec_end[i]) return TRUE;
    return FALSE;
}

// A return address must follow a call, in any of its encodings.
static BOOL follows_call(const BYTE *code) {
    if (code[-5] == 0xe8) return TRUE;
    if (code[-2] == 0xff && (code[-1] & 0xf8) == 0xd0) return TRUE;
    if (code[-6] == 0xff && (code[-5] == 0x15 || (code[-5] & 0xf8) == 0x90)) return TRUE;
    if (code[-3] == 0xff && (code[-2] & 0xf8) == 0x50) return TRUE;
    if (code[-2] == 0xff && (code[-1] & 0xf8) == 0x10 && (code[-1] & 7) != 4 && (code[-1] & 7) != 5) return TRUE;
    if (code[-3] == 0xff && code[-2] == 0x14) return TRUE;
    if (code[-4] == 0xff && code[-3] == 0x54) return TRUE;
    if (code[-7] == 0xff && code[-6] == 0x94) return TRUE;
    return FALSE;
}

// No unwind data and no frame pointers, so the frames are the stack slots that hold a return address.
static int scan_frames(uintptr_t eip, uintptr_t esp, uintptr_t stack_base, size_t scan_bytes, uintptr_t *frames) {
    int depth = 0;
    frames[depth++] = eip;
    if (esp & 3 || esp >= stack_base) return depth;
    size_t bytes = stack_base - esp;
    if (bytes > scan_bytes) bytes = scan_bytes;
    SIZE_T copied = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), (void *)esp, stack_copy, bytes, &copied)) return depth;
    const uintptr_t *slots = (const uintptr_t *)stack_copy;
    for (size_t i = 0; i < copied / sizeof *slots && depth < MAX_DEPTH; i++) {
        const Module *module = module_of(slots[i]);
        if (module && in_exec_range(module, slots[i]) && follows_call((const BYTE *)slots[i])) frames[depth++] = slots[i];
    }
    return depth;
}

static int walk_stack(const Thread *thread, uintptr_t *frames) {
    CONTEXT context = {.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER};
    if (!GetThreadContext(thread->handle, &context)) return 0;
    return scan_frames(context.Eip, context.Esp, thread->stack_base, thread->full_rate ? FULL_RATE_SCAN_BYTES : OTHER_SCAN_BYTES, frames);
}

// Informational exceptions (thread naming, debug prints) are not crashes.
static BOOL is_reported(DWORD code) {
    return (code & 0xc0000000u) == 0xc0000000u || code == CPP_EXCEPTION_CODE;
}

#define DUMPED_BYTES 64

// The registers point at the objects the faulting code was using.
static void log_memory(const char *name, DWORD address) {
    MEMORY_BASIC_INFORMATION region;
    if (!VirtualQuery((void *)(uintptr_t)address, &region, sizeof region) || region.State != MEM_COMMIT || (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
        !(region.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) ||
        address + DUMPED_BYTES > (uintptr_t)region.BaseAddress + region.RegionSize)
        return;
    char text[DUMPED_BYTES * 3 + 1];
    for (int i = 0; i < DUMPED_BYTES; i++) snprintf(text + 3 * i, 4, "%02x ", ((const BYTE *)(uintptr_t)address)[i]);
    log_line("  [%s] %s", name, text);
}

// First chance, to beat the game's crash handling; handled faults are reported too, hence the cap.
static LONG CALLBACK report_crash(EXCEPTION_POINTERS *pointers) {
    const EXCEPTION_RECORD *record = pointers->ExceptionRecord;
    if (!is_reported(record->ExceptionCode) || InterlockedIncrement(&crash_reports) > MAX_CRASH_REPORTS) return EXCEPTION_CONTINUE_SEARCH;
    collect_modules();
    char where[128], name[128] = "";
    format_address(where, sizeof where, (uintptr_t)record->ExceptionAddress);
    Thread self = {.handle = GetCurrentThread()};
    read_thread_name(&self);
    snprintf(name, sizeof name, "%s", self.name);
    log_line("CRASH: exception 0x%08lx at %s on thread %lu \"%s\"", record->ExceptionCode, where, GetCurrentThreadId(), name);
    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2)
        log_line("  %s address 0x%lx", record->ExceptionInformation[0] == 0 ? "reading" : record->ExceptionInformation[0] == 1 ? "writing" : "executing",
                 (unsigned long)record->ExceptionInformation[1]);
    const CONTEXT *c = pointers->ContextRecord;
    log_line("  eax %lx ebx %lx ecx %lx edx %lx esi %lx edi %lx ebp %lx esp %lx eip %lx", c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp,
             c->Eip);
    const char *names[] = {"eax", "ebx", "ecx", "edx", "esi", "edi", "ebp"};
    const DWORD values[] = {c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp};
    for (size_t i = 0; i < sizeof values / sizeof *values; i++) log_memory(names[i], values[i]);
    ULONG_PTR stack_low, stack_high;
    GetCurrentThreadStackLimits(&stack_low, &stack_high);
    uintptr_t frames[MAX_DEPTH];
    int depth = stack_copy ? scan_frames(c->Eip, c->Esp, stack_high, FULL_RATE_SCAN_BYTES, frames) : 0;
    for (int i = 0; i < depth; i++) {
        char frame[128];
        format_address(frame, sizeof frame, frames[i]);
        log_line("  #%d %s", i, frame);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static uint64_t hash_stack(uint32_t key, const uintptr_t *frames, int depth) {
    uint64_t hash = 1469598103934665603ull ^ key;
    for (int i = 0; i < depth; i++) hash = (hash ^ frames[i]) * 1099511628211ull;
    return hash;
}

static BOOL append_stack(uint32_t key, const uintptr_t *frames, int depth) {
    if (entry_count == entry_capacity) {
        entry_capacity = entry_capacity ? entry_capacity * 2 : 4096;
        entries = realloc(entries, entry_capacity * sizeof *entries);
    }
    if (frame_pool_count + depth > frame_pool_capacity) {
        frame_pool_capacity = frame_pool_capacity ? frame_pool_capacity * 2 : 1 << 18;
        frame_pool = realloc(frame_pool, frame_pool_capacity * sizeof *frame_pool);
    }
    if (!entries || !frame_pool) {
        log_line("out of memory after %zu stacks", entry_count);
        return FALSE;
    }
    entries[entry_count++] = (StackEntry){key, depth, 1, frame_pool_count};
    memcpy(frame_pool + frame_pool_count, frames, depth * sizeof *frames);
    frame_pool_count += depth;
    return TRUE;
}

// Stacks are keyed by thread index and mode, so one capture holds separate profiles for each mode.
static BOOL record_stack(uint32_t key, const uintptr_t *frames, int depth) {
    if (entry_count * 2 >= INDEX_SIZE) {
        log_line("stack table full at %zu unique stacks", entry_count);
        return FALSE;
    }
    for (uint32_t slot = hash_stack(key, frames, depth) & (INDEX_SIZE - 1);; slot = (slot + 1) & (INDEX_SIZE - 1)) {
        uint32_t stored = stack_index[slot];
        if (!stored) {
            if (!append_stack(key, frames, depth)) return FALSE;
            stack_index[slot] = entry_count;
            return TRUE;
        }
        StackEntry *entry = &entries[stored - 1];
        if (entry->thread == key && entry->depth == (uint32_t)depth && !memcmp(frame_pool + entry->frames_at, frames, depth * sizeof *frames)) {
            entry->count++;
            return TRUE;
        }
    }
}

// Cycle times, since GetThreadTimes only advances in 15.6 ms ticks.
static double cpu_percent(const Thread *thread, const CaptureStats *stats, int mode) {
    return stats->seconds[mode] > 0 ? 100.0 * thread->cycles[mode] / (stats->seconds[mode] * stats->tsc_hz) : 0;
}

static double frames_or_one(const CaptureStats *stats, int mode) {
    return stats->frames[mode] ? stats->frames[mode] : 1;
}

static void thread_label(char *out, size_t size, const Thread *thread) {
    if (thread->name[0]) snprintf(out, size, "%s", thread->name);
    else format_address(out, size, thread->start_address);
}

static BOOL write_threads_file(int number, const CaptureStats *stats) {
    char name[64];
    wchar_t path[MAX_PATH];
    snprintf(name, sizeof name, "s2prof_%d_threads.tsv", number);
    output_path(path, name);
    FILE *file = _wfopen(path, L"w");
    if (!file) {
        log_line("cannot write threads file: %d", errno);
        return FALSE;
    }
    fprintf(file, "# ticks=%u tsc_mhz=%.1f alternating=%d main_hz=1000 other_hz=%d\n", stats->ticks, stats->tsc_hz / 1e6, stats->alternating,
            1000 / OTHER_THREAD_TICK_INTERVAL);
    for (int mode = 0; mode < 2; mode++)
        fprintf(file, "# mode_%s switch=%s seconds=%.3f frames=%u\n", mode_names[mode], stats->mode_switch->name, stats->seconds[mode], stats->frames[mode]);
    fprintf(file, "tid\trole\tname\tstart\tcpu_pct_off\tcpu_pct_on\tcycles_off\tcycles_on\tswitches_off\tswitches_on\tsamples_off\tsamples_on\n");
    for (int i = 0; i < thread_count; i++) {
        const Thread *thread = &threads[i];
        char start[128];
        format_address(start, sizeof start, thread->start_address);
        fprintf(file, "%lu\t%s\t%s\t%s\t%.1f\t%.1f\t%llu\t%llu\t%lu\t%lu\t%u\t%u\n", thread->id,
                thread->is_main ? "main" : thread->full_rate ? "worker" : "other", thread->name,
                start, cpu_percent(thread, stats, 0), cpu_percent(thread, stats, 1), (unsigned long long)thread->cycles[0],
                (unsigned long long)thread->cycles[1], thread->switches[0], thread->switches[1], thread->samples[0], thread->samples[1]);
    }
    fclose(file);
    return TRUE;
}

static BOOL write_stacks_file(int number) {
    char name[64];
    wchar_t path[MAX_PATH];
    snprintf(name, sizeof name, "s2prof_%d_stacks.txt", number);
    output_path(path, name);
    FILE *file = _wfopen(path, L"w");
    if (!file) {
        log_line("cannot write stacks file: %d", errno);
        return FALSE;
    }
    for (size_t i = 0; i < entry_count; i++) {
        const StackEntry *entry = &entries[i];
        fprintf(file, "%lu@%s", threads[entry->thread % MAX_THREADS].id, mode_names[entry->thread / MAX_THREADS]);
        for (int frame = entry->depth - 1; frame >= 0; frame--) {
            char text[128];
            format_address(text, sizeof text, frame_pool[entry->frames_at + frame]);
            fprintf(file, ";%s", text);
        }
        fprintf(file, " %u\n", entry->count);
    }
    fclose(file);
    return TRUE;
}

static void log_row(const char *label, const CaptureStats *stats, const double values[2], const char *format) {
    char line[256], cell[64];
    int length = snprintf(line, sizeof line, "  %-26s", label);
    for (int mode = 0; mode < 2; mode++) {
        if (stats->seconds[mode] <= 0) continue;
        snprintf(cell, sizeof cell, format, values[mode]);
        length += snprintf(line + length, sizeof line - length, "%12s", cell);
    }
    log_line("%s", line);
}

static void log_main_thread_modules(const Switch *mode_switch, int mode) {
    static uint32_t counts[MAX_MODULES + 1];
    memset(counts, 0, sizeof counts);
    uint32_t total = 0;
    for (size_t i = 0; i < entry_count; i++) {
        const StackEntry *entry = &entries[i];
        if (entry->thread / MAX_THREADS != (uint32_t)mode || !threads[entry->thread % MAX_THREADS].is_main) continue;
        const Module *module = module_of(frame_pool[entry->frames_at]);
        counts[module ? module - modules : MAX_MODULES] += entry->count;
        total += entry->count;
    }
    if (!total) return;
    log_line("main thread time by module (%s %s):", mode_switch->name, mode_names[mode]);
    for (int shown = 0; shown < TOP_MODULES; shown++) {
        int best = 0;
        for (int m = 1; m <= MAX_MODULES; m++)
            if (counts[m] > counts[best]) best = m;
        if (!counts[best]) break;
        log_line("  %5.1f%%  %s", 100.0 * counts[best] / total, best == MAX_MODULES ? "(no module)" : modules[best].name);
        counts[best] = 0;
    }
}

static double total_cycles(const Thread *thread) {
    return (double)thread->cycles[0] + thread->cycles[1];
}

static void log_summary(const CaptureStats *stats) {
    char header[128];
    int length = snprintf(header, sizeof header, "  %-26s", stats->mode_switch->name);
    for (int mode = 0; mode < 2; mode++)
        if (stats->seconds[mode] > 0) length += snprintf(header + length, sizeof header - length, "%12s", mode == 1 ? "ON" : "OFF");
    log_line("%s", header);
    log_row("seconds", stats, stats->seconds, "%.1f");
    if (frame_stamp) {
        double fps[2], frame_ms[2];
        for (int mode = 0; mode < 2; mode++) {
            fps[mode] = stats->seconds[mode] > 0 ? stats->frames[mode] / stats->seconds[mode] : 0;
            frame_ms[mode] = 1000.0 * stats->seconds[mode] / frames_or_one(stats, mode);
        }
        log_row("fps", stats, fps, "%.1f");
        log_row("ms per frame", stats, frame_ms, "%.2f");
    }
    for (int i = 0; i < thread_count; i++) {
        if (!threads[i].is_main) continue;
        double busy[2] = {cpu_percent(&threads[i], stats, 0), cpu_percent(&threads[i], stats, 1)};
        double switches[2] = {threads[i].switches[0] / frames_or_one(stats, 0), threads[i].switches[1] / frames_or_one(stats, 1)};
        log_row("main thread % of a core", stats, busy, "%.0f%%");
        log_row("main context switches/frame", stats, switches, "%.0f");
    }
    double page_faults[2] = {stats->page_faults[0] / frames_or_one(stats, 0), stats->page_faults[1] / frames_or_one(stats, 1)};
    log_row("page faults/frame", stats, page_faults, "%.0f");
    int order[MAX_THREADS], others = 0;
    for (int i = 0; i < thread_count; i++)
        if (!threads[i].is_main) order[others++] = i;
    for (int i = 0; i < others; i++)
        for (int j = i + 1; j < others; j++)
            if (total_cycles(&threads[order[j]]) > total_cycles(&threads[order[i]])) {
                int swap = order[i];
                order[i] = order[j];
                order[j] = swap;
            }
    log_line("busiest other threads (%% of a core, %s off / on):", stats->mode_switch->name);
    for (int i = 0; i < others && i < TOP_OTHER_THREADS; i++) {
        char label[128];
        thread_label(label, sizeof label, &threads[order[i]]);
        log_line("  %5.1f%% / %5.1f%%  %s", cpu_percent(&threads[order[i]], stats, 0), cpu_percent(&threads[order[i]], stats, 1), label);
    }
    for (int mode = 0; mode < 2; mode++) log_main_thread_modules(stats->mode_switch, mode);
}

static void release_capture(void) {
    for (int i = 0; i < thread_count; i++) CloseHandle(threads[i].handle);
    thread_count = 0;
    free(entries);
    free(frame_pool);
    free(stack_index);
    entries = NULL;
    frame_pool = NULL;
    stack_index = NULL;
    entry_count = entry_capacity = frame_pool_count = frame_pool_capacity = 0;
}

static BOOL hotkey_pressed(int key) {
    BOOL down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) && (GetAsyncKeyState(key) & 0x8000);
    BOOL pressed = down && !hotkey_was_down[key];
    hotkey_was_down[key] = down;
    return pressed;
}

// No fix is installed in DirectX 9, and nothing may switch them back on.
static BOOL refused_in_dx9(const char *what) {
    if (renderer_dx9) log_line("%s: off in DirectX 9", what);
    return renderer_dx9;
}

static void set_apply_fixes(BOOL enabled) {
    fixes_enabled = enabled;
    log_line("Apply Fixes %s", fixes_enabled ? "ON" : "OFF");
}

static void toggle_apply_fixes(void) {
    if (!fixes_enabled && refused_in_dx9("Apply Fixes")) return;
    set_apply_fixes(!fixes_enabled);
}

// A module loaded again registers its switches again: the new flag replaces the old one.
static void register_switch(const char *name, volatile LONG *flag, void (*report)(BOOL start)) {
    for (int i = 1; i < switch_count; i++)
        if (!strcmp(switches[i].name, name)) {
            switches[i] = (Switch){name, flag, report};
            return;
        }
    if (switch_count == MAX_SWITCHES) {
        log_line("switch %s not registered: all %d slots are used", name, MAX_SWITCHES);
        return;
    }
    switches[switch_count++] = (Switch){name, flag, report};
}

static DWORD process_page_faults(void) {
    PROCESS_MEMORY_COUNTERS counters = {.cb = sizeof counters};
    GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters);
    return counters.PageFaultCount;
}

static BOOL sample(HANDLE timer, CaptureStats *stats, int seconds) {
    LARGE_INTEGER frequency, started, segment_started, now;
    QueryPerformanceFrequency(&frequency);
    if (!mark_counters()) return FALSE;
    QueryPerformanceCounter(&started);
    segment_started = started;
    unsigned long long tsc_started = __rdtsc();
    uint32_t last_stamp = frame_stamp ? *frame_stamp : 0;
    LONGLONG elapsed = 0, next_progress = PROGRESS_SECONDS * frequency.QuadPart, next_flip = AB_SEGMENT_SECONDS * frequency.QuadPart;
    uint32_t frames_at_progress = 0;
    DWORD page_faults_mark = process_page_faults();
    volatile LONG *flag = stats->mode_switch->flag;
    int mode = *flag != 0;
    uintptr_t frames[MAX_DEPTH];
    while (elapsed < seconds * frequency.QuadPart) {
        WaitForSingleObject(timer, INFINITE);
        if (stats->alternating && elapsed >= next_flip) {
            *flag = !*flag;
            next_flip += AB_SEGMENT_SECONDS * frequency.QuadPart;
        }
        if (!stats->alternating && stats->ticks % HOTKEY_POLL_TICKS == 0 && hotkey_pressed(VK_F10)) toggle_apply_fixes();
        int current = *flag != 0;
        if (current != mode) {
            QueryPerformanceCounter(&now);
            stats->seconds[mode] += (double)(now.QuadPart - segment_started.QuadPart) / frequency.QuadPart;
            DWORD page_faults = process_page_faults();
            stats->page_faults[mode] += page_faults - page_faults_mark;
            page_faults_mark = page_faults;
            if (!accumulate_counters(mode)) return FALSE;
            segment_started = now;
            mode = current;
        }
        if (frame_stamp && *frame_stamp != last_stamp) {
            last_stamp = *frame_stamp;
            stats->frames[mode]++;
        }
        for (int i = 0; i < thread_count; i++) {
            Thread *thread = &threads[i];
            if (!thread->full_rate && stats->ticks % OTHER_THREAD_TICK_INTERVAL) continue;
            if (SuspendThread(thread->handle) == (DWORD)-1) continue;
            int depth = walk_stack(thread, frames);
            ResumeThread(thread->handle);
            // Recording allocates, so it only happens after resuming: the suspended thread may hold the heap lock.
            if (!depth) continue;
            thread->samples[mode]++;
            if (!record_stack(i + mode * MAX_THREADS, frames, depth)) return FALSE;
        }
        stats->ticks++;
        QueryPerformanceCounter(&now);
        elapsed = now.QuadPart - started.QuadPart;
        if (elapsed >= next_progress) {
            uint32_t frames_now = stats->frames[0] + stats->frames[1];
            if (frame_stamp)
                log_line("  %2lld s  %5.1f fps  (%s %s)", next_progress / frequency.QuadPart,
                         (frames_now - frames_at_progress) / (double)PROGRESS_SECONDS, stats->mode_switch->name, *flag ? "ON" : "OFF");
            else
                log_line("  %2lld s", next_progress / frequency.QuadPart);
            frames_at_progress = frames_now;
            next_progress += PROGRESS_SECONDS * frequency.QuadPart;
        }
    }
    stats->seconds[mode] += (double)(now.QuadPart - segment_started.QuadPart) / frequency.QuadPart;
    stats->page_faults[mode] += process_page_faults() - page_faults_mark;
    stats->tsc_hz = (__rdtsc() - tsc_started) / ((double)elapsed / frequency.QuadPart);
    return accumulate_counters(mode);
}

static BOOL capture_quiet;

// ab alternates in an A/B capture; NULL for a plain capture, whose profile splits by the fix switch.
static void capture(int seconds, Switch *ab) {
    if (ab && refused_in_dx9("the A/B capture")) return;
    int number = capture_number++;
    BOOL alternating = ab != NULL;
    Switch *mode_switch = ab ? ab : &switches[0];
    if (!capture_quiet) MessageBeep(MB_OK);
    LONG enabled_before = *mode_switch->flag;
    log_line("capture %d: sampling for %d s%s%s...", number, seconds, alternating ? ", switching every 2 s: " : "; Ctrl+Shift+F10 still toggles Apply Fixes",
             alternating ? ab->name : "");
    if (alternating && ab->report) ab->report(TRUE);
    find_frame_stamp();
    stack_index = calloc(INDEX_SIZE, sizeof *stack_index);
    // A high-resolution timer rather than timeBeginPeriod, which would change the game's own timer behaviour.
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due = {.QuadPart = -10000};
    if (!stack_index || !timer || !SetWaitableTimer(timer, &due, 1, NULL, NULL, FALSE)) {
        log_line("capture %d: setup failed: %lu", number, GetLastError());
        if (timer) CloseHandle(timer);
        release_capture();
        if (!capture_quiet) MessageBeep(MB_ICONHAND);
        return;
    }
    CaptureStats stats = {.alternating = alternating, .mode_switch = mode_switch};
    BOOL ok = collect_modules() && collect_threads();
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    ok = ok && sample(timer, &stats, seconds);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    CloseHandle(timer);
    if (alternating) *mode_switch->flag = enabled_before;
    ok = ok && write_threads_file(number, &stats) && write_stacks_file(number);
    if (ok) log_summary(&stats);
    if (ok && alternating && ab->report) ab->report(FALSE);
    log_line("capture %d: %s (%d threads, %zu unique stacks) -> %s_s2prof_%d_threads.tsv, %s_s2prof_%d_stacks.txt; %s now %s", number,
             ok ? "done" : "FAILED", thread_count, entry_count, run_id, number, run_id, number, mode_switch->name, *mode_switch->flag ? "ON" : "OFF");
    release_capture();
    if (!capture_quiet) MessageBeep(ok ? MB_ICONASTERISK : MB_ICONHAND);
}

// The debug report drives these; its A/B capture is quiet, as the report beeps at its own start and end.

static int report_switch_count(void) {
    return switch_count;
}

static ReportSwitch report_switch_at(int index) {
    return (ReportSwitch){switches[index].name, switches[index].flag, switches[index].report};
}

static int report_capture(int seconds, int switch_index) {
    int number = capture_number;
    capture_quiet = TRUE;
    capture(seconds, &switches[switch_index]);
    capture_quiet = FALSE;
    return number;
}

static void init_report(void) {
    static BOOL initialised;
    if (!initialised) {
        report_init(&(ReportHost){.engine = engine,
                                  .engine_build = engine_build_names[engine_build],
                                  .device_readable = device_readable,
                                  .output_dir = output_dir,
                                  .config_path = config_path,
                                  .run_id = run_id,
                                  .version = S2FIX_VERSION,
                                  .log_line = log_line,
                                  .switch_count = report_switch_count,
                                  .switch_at = report_switch_at,
                                  .capture = report_capture,
                                  .output_path = output_path,
                                  .graphics_state = graphics_reset_describe});
        initialised = TRUE;
    }
}

static void start_report(void) {
    if (refused_in_dx9("the debug report")) return;
    init_report();
    report_start();
}

// The escape hatch for a broken picture: snapshot the frame and state, then rebuild the graphics resources.
static void snapshot_and_reset(const char *reason) {
    if (refused_in_dx9("the graphics reset") || !graphics_reset_allowed(reason)) return;
    init_report();
    if (!report_snapshot(reason, graphics_reset_request)) graphics_reset_request(reason);
}

static void log_help(void) {
    log_line("Hotkeys (in game): Ctrl+Shift+F9 A/B capture %d s (Apply Fixes alternates every %d s) | Ctrl+Shift+F10 toggle Apply Fixes | Ctrl+Shift+F8 plain capture"
             " | Ctrl+Shift+F6 debug report (keep the camera still, about 3 minutes) | Ctrl+Shift+F5 snapshot, then a graphics reset",
             CAPTURE_SECONDS, AB_SEGMENT_SECONDS);
}

static void start_run(void) {
    SYSTEMTIME now;
    GetLocalTime(&now);
    snprintf(run_id, sizeof run_id, "%04u%02u%02u-%02u%02u%02u", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    char folder[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, output_dir, -1, folder, sizeof folder, NULL, NULL);
    if (!CreateDirectoryW(output_dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        log_line("cannot create %s (error %lu); captures will fail", folder, GetLastError());
    log_line("run %s: logs go to %s", run_id, folder);
}

// The thread that presents is the main thread the fixes need to know.
static BYTE __attribute__((thiscall)) present_hook(BYTE *engine_object) {
    if (!main_thread_id) main_thread_id = GetCurrentThreadId();
    report_before_present();
    BYTE result = original_present(engine_object);
    report_after_present();
    return result;
}

static void install_present_hook(void) {
    if (!engine) present_error = "empire.retail.dll not loaded";
    else present_error = hook_function(engine + PRESENT_RVA, present_prologue, sizeof present_prologue, (const void *)present_hook, (void **)&original_present);
    if (present_error) log_line("present hook: %s; the fixes that need the main thread stay off", present_error);
}

static DWORD WINAPI notice_thread(LPVOID text) {
    // The box takes no text, and Text Services on this thread could wait on the game's thread.
    ImmDisableIME(0);
    MessageBoxW(NULL, text, L"Shogun 2 fixes", MB_OK | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
    return 0;
}

// On its own thread, so the controller goes on to install the fixes.
static void show_notice(const wchar_t *text) {
    HANDLE thread = CreateThread(NULL, 0, notice_thread, (LPVOID)text, 0, NULL);
    if (thread) CloseHandle(thread);
}

// The fixes are DX11 only: in DX9 none stays installed, and the player is told so they can switch.
static void stop_for_dx9(void) {
    renderer_dx9 = TRUE;
    for (int i = 0; i < switch_count; i++) *switches[i].flag = 0;
    int undone = 0, hooks, patches;
    for (int i = 0; i < fix_count; i++)
        if (fix_records[i].state == FIX_INSTALLED && !undo_write_group(i + 1, &hooks, &patches)) undone++;
    log_line("the game runs in DirectX 9: s2fix's fixes are off (%d undone)", undone);
    show_notice(DX9_MESSAGE);
}

static void check_renderer(void) {
    if (!device_readable || renderer_dx9) return;
    BYTE *device = *(BYTE *volatile *)(engine + DEVICE_GLOBAL_RVA);
    if (!device) return;
    BYTE *vtable = *(BYTE **)device;
    if (vtable == engine + D3D9_DEVICE_VTABLE_RVA) {
        stop_for_dx9();
        return;
    }
    const char *name = vtable == engine + D3D11_DEVICE_VTABLE_RVA ? "DirectX 11" : "unknown render device";
    if (name != renderer_name) {
        renderer_name = name;
        log_line("renderer: %s", name);
    }
}

// Set once the fixes are installed; the hold waits for it before the engine's device exists.
static HANDLE ready_event;

__declspec(dllexport) BOOL s2prof_wait_ready(DWORD milliseconds) {
    if (!ready_event) return FALSE;
    // The player may take longer over the build warning; the device must still wait for the fixes Launch Game installs.
    for (DWORD waited = 0; WaitForSingleObject(ready_event, WAIT_STEP_MS) != WAIT_OBJECT_0;)
        if (!build_warning_open && (waited += WAIT_STEP_MS) >= milliseconds) return FALSE;
    return TRUE;
}

static EngineBuild classify_engine(const BYTE *image) {
    if (!image) return ENGINE_NOT_LOADED;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(image + ((const IMAGE_DOS_HEADER *)image)->e_lfanew);
    if (nt->FileHeader.TimeDateStamp != ENGINE_TIMESTAMP) return ENGINE_OTHER;
    if (nt->OptionalHeader.SizeOfImage == ENGINE_IMAGE_SIZE) return ENGINE_TARGETED;
    const int count = sizeof targeted_sections / sizeof *targeted_sections;
    if (nt->FileHeader.NumberOfSections < count) return ENGINE_OTHER;
    const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < count; i++, section++)
        if (strncmp((const char *)section->Name, targeted_sections[i].name, IMAGE_SIZEOF_SHORT_NAME) || section->VirtualAddress != targeted_sections[i].address ||
            section->Misc.VirtualSize != targeted_sections[i].size)
            return ENGINE_OTHER;
    return ENGINE_MODIFIED;
}

// MessageBox has no button texts of its own; these are set as the box opens.
static LRESULT CALLBACK name_buttons(int code, WPARAM wparam, LPARAM lparam) {
    if (code != HCBT_ACTIVATE) return CallNextHookEx(button_hook, code, wparam, lparam);
    SetDlgItemTextW((HWND)wparam, IDOK, L"Launch Game");
    SetDlgItemTextW((HWND)wparam, IDCANCEL, L"Exit Game");
    UnhookWindowsHookEx(button_hook);
    return 0;
}

// No owner window: the game's main thread is held in its device creation until the box is answered.
static BOOL launch_on_other_build(void) {
    wchar_t text[768];
    swprintf(text, sizeof text / sizeof *text,
             L"%ls\n\nempire.retail.dll was modified or updated and does not match the expected build.\n\nFixes whose engine code still matches are "
             L"applied; the log in perf-logs lists the others. To launch without this message, set skip_game_version_warning=1 in s2prof.ini.",
             BUILD_WARNING);
    // The box takes no text, and Text Services on this thread could wait on the game's thread, blocked until we finish.
    ImmDisableIME(0);
    button_hook = SetWindowsHookExW(WH_CBT, name_buttons, NULL, GetCurrentThreadId());
    build_warning_open = TRUE;
    int answer = MessageBoxW(NULL, text, L"Shogun 2 fixes", MB_OKCANCEL | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
    build_warning_open = FALSE;
    return answer != IDCANCEL;
}

// "off (...)": the player switched the fix off in s2prof.ini.
static BOOL switched_off(const char *error) {
    return !strncmp(error, "off (", 5);
}

static const char *end_fix(const char *error) {
    if (!open_fix) return error;
    FixRecord *fix = &fix_records[open_fix - 1];
    end_write_group();
    char undone[128] = "";
    if (error) {
        int hooks, patches;
        const char *undo_error = undo_write_group(open_fix, &hooks, &patches);
        if (switch_count > fix->first_switch) switch_count = fix->first_switch;
        if (undo_error) snprintf(undone, sizeof undone, "; undoing its writes failed: %s", undo_error);
        else if (hooks || patches) snprintf(undone, sizeof undone, " (undone: %d hooks, %d patches)", hooks, patches);
    }
    fix->state = !error ? FIX_INSTALLED : switched_off(error) ? FIX_OFF : FIX_REFUSED;
    size_t module_length = strcspn(fix->module, ".");
    if (strlen(fix->name) == module_length && !strncmp(fix->name, fix->module, module_length))
        log_line("module %s: %s%s", fix->module, error ? error : "installed", undone);
    else
        log_line("module %s: %s: %s%s", fix->module, fix->name, error ? error : "installed", undone);
    open_fix = 0;
    return error;
}

static void begin_fix(const char *name) {
    if (open_fix) end_fix(NULL);
    if (fix_count == MAX_FIXES) {
        log_line("fix %s: not tracked, all %d fix slots are used; it cannot be undone", name, MAX_FIXES);
        return;
    }
    FixRecord *fix = &fix_records[fix_count++];
    *fix = (FixRecord){.counted = loading_fixes, .first_switch = switch_count};
    snprintf(fix->name, sizeof fix->name, "%s", name);
    snprintf(fix->module, sizeof fix->module, "%s", loading_module[0] ? loading_module : name);
    open_fix = fix_count;
    begin_write_group(open_fix);
}

static const char *check_engine(const S2Check *checks, int count) {
    static char message[192];
    for (int i = 0; i < count; i++)
        if (!engine_hash_matches(engine, checks[i].rva, checks[i].size, checks[i].hash, checks[i].flags & S2_CHECK_ENTRY)) {
            snprintf(message, sizeof message, "the engine's %s (0x%lx) differs from the targeted build", checks[i].what,
                     (unsigned long)(ENGINE_PREFERRED_BASE + checks[i].rva));
            return message;
        }
    return NULL;
}

// The hold's start; exported for the offline checks, which have no renderer.
__declspec(dllexport) void s2prof_renderer_starting(void) {
    hold_ran = TRUE;
    SetEvent(renderer_event);
}

static BOOL in_group(int index, const char *group) {
    return fix_records[index].counted && !strcmp(fix_group(fix_records[index].name), group);
}

static void append(char *out, size_t size, const char *text) {
    strncat(out, text, size - strlen(out) - 1);
}

// A group counts as one fix: refused when any part is, off when every part is.
static void log_fix_summary(ULONGLONG milliseconds) {
    int counts[3] = {0};
    char refused[900] = "";
    for (int i = 0; i < fix_count; i++) {
        if (!fix_records[i].counted) continue;
        const char *group = fix_group(fix_records[i].name);
        BOOL counted_before = FALSE;
        for (int j = 0; j < i; j++) counted_before |= in_group(j, group);
        if (counted_before) continue;
        FixState state = FIX_OFF;
        char parts[256] = "";
        for (int j = i; j < fix_count; j++) {
            if (!in_group(j, group)) continue;
            if (fix_records[j].state == FIX_REFUSED) {
                state = FIX_REFUSED;
                append(parts, sizeof parts, parts[0] ? ", " : "");
                append(parts, sizeof parts, fix_records[j].name);
            } else if (fix_records[j].state == FIX_INSTALLED && state == FIX_OFF) {
                state = FIX_INSTALLED;
            }
        }
        counts[state]++;
        if (state != FIX_REFUSED) continue;
        append(refused, sizeof refused, refused[0] ? ", " : ": ");
        append(refused, sizeof refused, group);
        if (!strcmp(parts, group)) continue;
        append(refused, sizeof refused, " (");
        append(refused, sizeof refused, parts);
        append(refused, sizeof refused, ")");
    }
    log_line("fixes: %d installed, %d off in s2prof.ini, %d refused%s (%llu ms)", counts[FIX_INSTALLED], counts[FIX_OFF], counts[FIX_REFUSED], refused,
             milliseconds);
}

// For the offline install check: s2prof's engine writes, and the fix each belongs to.
__declspec(dllexport) int s2prof_live_writes(LiveWrite *out, int capacity) {
    return list_live_writes(out, capacity);
}

__declspec(dllexport) const char *s2prof_fix(int group, int *state, BOOL *counted) {
    if (group < 1 || group > fix_count) return NULL;
    *state = fix_records[group - 1].state;
    *counted = fix_records[group - 1].counted;
    return fix_records[group - 1].name;
}

// For the offline install check, which has no frames: it names its own thread as the one drawing.
__declspec(dllexport) volatile DWORD *s2prof_render_thread(void) {
    return &render_thread;
}

static void on_frame_handoff(void (*callback)(void)) {
    AcquireSRWLockExclusive(&handoff_lock);
    LONG count = handoff_callback_count;
    if (count < MAX_HANDOFF_CALLBACKS) {
        handoff_callbacks[count] = callback;
        InterlockedExchange(&handoff_callback_count, count + 1);
    }
    ReleaseSRWLockExclusive(&handoff_lock);
    if (count == MAX_HANDOFF_CALLBACKS) log_line("frame handoff: more than %d callbacks; one is not called", MAX_HANDOFF_CALLBACKS);
}

static void frame_handoff(void) {
    for (LONG i = 0; i < handoff_callback_count; i++) handoff_callbacks[i]();
}

static S2Api module_api = {.fix_enabled = &fixes_enabled,
                           .log_line = log_line,
                           .hook = hook_function,
                           .register_switch = register_switch,
                           .patch = patch_checked,
                           .set_hook_owner = set_hook_owner,
                           .main_thread = &main_thread_id,
                           .end_fix = end_fix,
                           .begin_fix = begin_fix,
                           .check_engine = check_engine,
                           .request_graphics_reset = graphics_reset_request,
                           .on_graphics_reset = graphics_reset_listen,
                           .report_running = report_running,
                           .render_thread = &render_thread,
                           .graphics_reset_pending = graphics_reset_pending,
                           .frames_overlap = &frames_overlap,
                           .on_frame_handoff = on_frame_handoff,
                           .frame_handoff = frame_handoff};

static void load_module(const char *utf8_path) {
    wchar_t path[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, path, MAX_PATH);
    const char *name = strrchr(utf8_path, '\\') ? strrchr(utf8_path, '\\') + 1 : utf8_path;
    char fix_name[MAX_FIX_NAME];
    snprintf(fix_name, sizeof fix_name, "%.*s", (int)strcspn(name, "."), name);
    snprintf(loading_module, sizeof loading_module, "%.*s", (int)sizeof loading_module - 1, name);
    begin_fix(fix_name);
    static char error[96];
    HMODULE module = LoadLibraryW(path);
    S2ModuleMain module_main = module ? (S2ModuleMain)(void *)GetProcAddress(module, "s2_module_main") : NULL;
    if (!module) {
        snprintf(error, sizeof error, "LoadLibrary failed: %lu", GetLastError());
        end_fix(error);
    } else if (!module_main) {
        end_fix("no s2_module_main export");
    } else {
        module_api.engine = engine;
        set_hook_owner(name);
        end_fix(module_main(&module_api));
    }
    loading_module[0] = 0;
}

// Fixes that moved into another module: an older s2fix's file left in fixes\ would install them twice.
static BOOL retired_module(const wchar_t *file) {
    static const wchar_t *const retired[] = {L"maincore.dll"};
    for (size_t i = 0; i < sizeof retired / sizeof *retired; i++)
        if (!_wcsicmp(file, retired[i])) return TRUE;
    return FALSE;
}

static int compare_names(const void *a, const void *b) {
    return _wcsicmp(a, b);
}

static void load_modules(const wchar_t *dir) {
    wchar_t pattern[MAX_PATH];
    swprintf(pattern, MAX_PATH, L"%ls\\*.dll", dir);
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(pattern, &found);
    if (search == INVALID_HANDLE_VALUE) {
        log_line("no modules loaded from %ls (error %lu)", dir, GetLastError());
        return;
    }
    static wchar_t names[MAX_FIXES][MAX_PATH];
    int count = 0;
    do {
        if (count == MAX_FIXES) {
            log_line("more than %d files in %ls; the rest are not loaded", MAX_FIXES, dir);
            break;
        }
        wcscpy(names[count++], found.cFileName);
    } while (FindNextFileW(search, &found));
    FindClose(search);
    // Hooks on one function stack in load order, and Windows lists files in name order only on some file systems.
    qsort(names, (size_t)count, sizeof *names, compare_names);
    for (int i = 0; i < count; i++) {
        wchar_t path[MAX_PATH];
        char utf8_path[MAX_PATH * 3];
        if (retired_module(names[i])) {
            log_line("%ls: from an older s2fix, now part of another fix; not loaded (it can be deleted)", names[i]);
            continue;
        }
        swprintf(path, MAX_PATH, L"%ls\\%ls", dir, names[i]);
        WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8_path, sizeof utf8_path, NULL, NULL);
        load_module(utf8_path);
    }
}

// Closing a console ends the game, so it has no close button and ignores Ctrl+C.
static DWORD open_console(void) {
    if (!GetPrivateProfileIntW(L"s2prof", L"show_log_window", 0, config_path)) return ERROR_SUCCESS;
    // ACCESS_DENIED means the process already has a console, such as when started from one; that one is used.
    if (!AllocConsole() && GetLastError() != ERROR_ACCESS_DENIED) return GetLastError();
    SetConsoleTitleW(L"s2prof");
    SetConsoleCtrlHandler(NULL, TRUE);
    DeleteMenu(GetSystemMenu(GetConsoleWindow(), FALSE), SC_CLOSE, MF_BYCOMMAND);
    console_output = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (console_output == INVALID_HANDLE_VALUE) {
        console_output = NULL;
        return GetLastError();
    }
    return ERROR_SUCCESS;
}

static BYTE __attribute__((thiscall)) create_device_hook(BYTE *device, DWORD a, DWORD b, DWORD c, DWORD d, DWORD e, DWORD f) {
    s2prof_renderer_starting();
    if (!s2prof_wait_ready(HOLD_WAIT_MS)) log_line("the fixes were not installed after %d s; the device is created without them", HOLD_WAIT_MS / 1000);
    return original_create_device(device, a, b, c, d, e, f);
}

// The device may be created soon after the engine loads, so its patches go in at once.
static void engine_loaded(BYTE *base) {
    engine = base;
    const char *error = S2_CHECK_ENGINE(&module_api, device_checks);
    if (!error)
        error = hook_function(engine + CREATE_DEVICE_RVA, create_device_prologue, sizeof create_device_prologue, (const void *)create_device_hook,
                              (void **)&original_create_device);
    if (!error && GetPrivateProfileIntW(L"device", L"multithreaded_rendering", 1, config_path))
        device_flags_error = patch_checked(engine + DEVICE_FLAGS_RVA, single_threaded_flags, multithreaded_flags, sizeof multithreaded_flags);
    if (error) snprintf(device_hooks_error, sizeof device_hooks_error, "%s", error);
    SetEvent(engine_event);
}

static void CALLBACK dll_loaded(ULONG reason, const DllLoaded *loaded, void *context) {
    (void)context;
    size_t length = wcslen(ENGINE_MODULE);
    if (reason == DLL_LOADED && loaded->base_name->Length == length * sizeof(wchar_t) && !_wcsnicmp(loaded->base_name->Buffer, ENGINE_MODULE, length))
        engine_loaded(loaded->base);
}

static BYTE *created_device(void) {
    BYTE *device = *(BYTE *volatile *)(engine + DEVICE_GLOBAL_RVA);
    if (device && *(BYTE **)device == engine + D3D11_DEVICE_VTABLE_RVA && !*(void *volatile *)(device + D3D11_DEVICE_INTERFACE)) return NULL;
    return device;
}

// The fixes install as the engine starts its D3D11 renderer (the hold), or at once when its device already exists.
static BYTE *wait_for_renderer(void) {
    while (WaitForSingleObject(renderer_event, 50) != WAIT_OBJECT_0) {
        BYTE *device = created_device();
        if (device) return device;
    }
    return NULL;
}

static void install_fixes(void) {
    if (engine_build == ENGINE_MODIFIED || engine_build == ENGINE_OTHER) {
        if (GetPrivateProfileIntW(L"s2prof", L"skip_game_version_warning", 0, config_path)) {
            log_line("build check off (skip_game_version_warning=1): installing every fix whose engine code still matches");
        } else if (launch_on_other_build()) {
            log_line("build warning: Launch Game; installing every fix whose engine code still matches");
        } else {
            log_line("build warning: Exit Game; ending the game");
            TerminateProcess(GetCurrentProcess(), 0);
        }
    }
    ULONGLONG started = GetTickCount64();
    loading_fixes = TRUE;
    load_modules(fixes_dir);
    loading_fixes = FALSE;
    log_fix_summary(GetTickCount64() - started);
    set_apply_fixes(TRUE);
    log_help();
    SetEvent(ready_event);
}

static DWORD WINAPI controller(LPVOID unused) {
    (void)unused;
    // Another loader may bring s2fix into the game's helper processes too; there the engine never loads.
    WaitForSingleObject(engine_event, INFINITE);
    DWORD console_error = open_console();
    start_run();
    stack_copy = malloc(FULL_RATE_SCAN_BYTES);
    AddVectoredExceptionHandler(1, report_crash);
    if (console_error) log_line("console unavailable: error %lu", console_error);
    engine_build = classify_engine(engine);
    const char *device_mismatch = S2_CHECK_ENGINE(&module_api, s2prof_checks);
    device_readable = !device_mismatch;
    log_line("s2prof running inside the game (engine at 0x%lx, %s).", (unsigned long)(uintptr_t)engine, engine_build_names[engine_build]);
    if (device_mismatch) log_line("the DirectX 9 check and the report's device readout are off: %s", device_mismatch);
    if (device_hooks_error[0])
        log_line("device creation: not held for the fixes, multithreaded device off: %s", device_hooks_error);
    else if (device_flags_error)
        log_line("device creation: held for the fixes; multithreaded device off: %s", device_flags_error);
    else
        log_line("device creation: held for the fixes; multithreaded device %s", engine[DEVICE_FLAGS_RVA + 1] ? "off (multithreaded_rendering=0)" : "on");
    install_present_hook();
    module_api.drawing_slot = TlsAlloc();
    // Before the fixes load, so they can listen for rebuilds.
    const char *reset_error = S2_CHECK_ENGINE(&module_api, reset_checks);
    reset_error = graphics_reset_init(&(GraphicsResetHost){engine, log_line, hook_function, &render_thread}, reset_error);
    if (reset_error) log_line("graphics reset unavailable: %s", reset_error);
    BYTE *device = NULL;
    if (device_readable)
        device = wait_for_renderer();
    else if (!device_hooks_error[0])
        WaitForSingleObject(renderer_event, INFINITE);
    check_renderer();
    if (renderer_dx9) {
        SetEvent(ready_event);
    } else {
        if (device && !device_hooks_error[0] && !hold_ran) {
            log_line("s2fix was loaded after the game created its graphics device: the multithreaded device, the flip model and the startup "
                     "hold are off this session");
            show_notice(LATE_MESSAGE);
        }
        install_fixes();
    }
    for (;;) {
        Sleep(50);
        check_renderer();
        // While the report runs it owns the switches and the capture, so the other hotkeys wait.
        BOOL busy = report_running();
        if (hotkey_pressed(VK_F10) && !busy) toggle_apply_fixes();
        if (hotkey_pressed(VK_F9) && !busy) capture(CAPTURE_SECONDS, &switches[0]);
        if (hotkey_pressed(VK_F8) && !busy) capture(CAPTURE_SECONDS, NULL);
        if (hotkey_pressed(VK_F6)) start_report();
        if (hotkey_pressed(VK_F5)) snapshot_and_reset("Ctrl+Shift+F5");
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    // Present only when the process ends through ExitProcess; a fail-fast or TerminateProcess skips it.
    if (reason == DLL_PROCESS_DETACH && reserved) log_line("process exiting through ExitProcess");
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    // One s2fix per process: a second copy, from another loader or under another name, fails to load.
    wchar_t lock_name[64];
    swprintf(lock_name, sizeof lock_name / sizeof *lock_name, L"Local\\s2fix.%lu", GetCurrentProcessId());
    HANDLE instance_lock = CreateMutexW(NULL, FALSE, lock_name);
    if (!instance_lock || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (instance_lock) CloseHandle(instance_lock);
        return FALSE;
    }
    DisableThreadLibraryCalls(instance);
    ready_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    engine_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    renderer_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    GetModuleFileNameW(instance, output_dir, MAX_PATH);
    wcscpy(fixes_dir, output_dir);
    wcscpy(wcsrchr(fixes_dir, L'\\'), L"\\fixes");
    wcscpy(config_path, output_dir);
    wcscpy(wcsrchr(config_path, L'\\'), L"\\s2prof.ini");
    wcscpy(wcsrchr(output_dir, L'\\'), L"\\perf-logs");
    // The thread first, so a failed load leaves no hook behind.
    HANDLE thread = CreateThread(NULL, 0, controller, NULL, 0, NULL);
    if (!thread) return FALSE;
    CloseHandle(thread);
    void *notification;
    if ((engine = (BYTE *)GetModuleHandleW(ENGINE_MODULE)))
        engine_loaded(engine);
    else
        LdrRegisterDllNotification(0, dll_loaded, NULL, &notification);
    return TRUE;
}
