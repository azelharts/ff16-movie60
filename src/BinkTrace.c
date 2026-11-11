// BinkTrace.asi - passive logger for FF16's Bink 2 usage (stage 1 of the 60 fps movie mod).
// Replaces the game's delay-load import slots for bink2w64.dll with wrappers that log each call
// and forward it unchanged to the real DLL. Changes nothing about playback.
//
// Output: FF16BinkTrace.log next to the game exe.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>

typedef uintptr_t U;
typedef U (*Fn8)(U, U, U, U, U, U, U, U);

static FILE *g_log;
static CRITICAL_SECTION g_lock;
static LARGE_INTEGER g_qpf, g_t0;
static char g_dir[MAX_PATH];
static HMODULE g_bink;
static volatile LONG g_total;     // total calls logged in detail since last BinkOpen
static const LONG DETAIL_LIMIT = 1500;

static double now_ms(void) {
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - g_t0.QuadPart) * 1000.0 / (double)g_qpf.QuadPart;
}

static void tlog(const char *fmt, ...) {
    if (!g_log) return;
    EnterCriticalSection(&g_lock);
    fprintf(g_log, "%10.3f [%5lu] ", now_ms(), GetCurrentThreadId());
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
    fputc('\n', g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_lock);
}

static void dump_handle(const char *tag, U h) {
    if (!h) return;
    uint32_t *p = (uint32_t *)h;
    tlog("  %s HBINK %p: W=%u H=%u Frames=%u FrameNum=%u LastFrameNum=%u FrameRate=%u/%u | next u32: %u %u %u %u %u %u %u %u %u",
         tag, (void *)h, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]);
}

// ---- wrapped functions ------------------------------------------------------------------------
#define BINK_FUNCS(X)                                                                                  \
    X(BinkClose) X(BinkDoFrameAsyncMulti) X(BinkDoFrameAsyncWait) X(BinkFreeGlobals)                   \
    X(BinkGetFrameBuffersInfo) X(BinkGetSummary) X(BinkGoto) X(BinkNextFrame) X(BinkOpen)              \
    X(BinkOpenDirectSound) X(BinkPause) X(BinkRequestStopAsyncThread) X(BinkSetFileOffset)             \
    X(BinkSetMemory) X(BinkSetSoundSystem) X(BinkSetSoundTrack) X(BinkSetVolume)                      \
    X(BinkStartAsyncThread) X(BinkWaitStopAsyncThread)

#define DECL_REAL(n) static Fn8 real_##n; static volatile LONG cnt_##n;
BINK_FUNCS(DECL_REAL)

static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK resolve(PINIT_ONCE o, PVOID p, PVOID *c) {
    (void)o; (void)p; (void)c;
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\bink2w64.dll", g_dir);
    g_bink = LoadLibraryA(path);
    if (!g_bink) { tlog("ERROR: cannot load %s (%lu)", path, GetLastError()); return TRUE; }
#define RESOLVE(n) real_##n = (Fn8)GetProcAddress(g_bink, #n); if (!real_##n) tlog("ERROR: missing export " #n);
    BINK_FUNCS(RESOLVE)
    tlog("resolved real bink2w64.dll at %p", (void *)g_bink);
    return TRUE;
}
static void ensure(void) { InitOnceExecuteOnce(&g_once, resolve, NULL, NULL); }

static int detail(void) { return InterlockedIncrement(&g_total) <= DETAIL_LIMIT; }

// Generic wrapper: logs raw args, forwards 8 integer args (Bink's API has no float args here).
#define GENERIC(n)                                                                                     \
    static U hook_##n(U a, U b, U c, U d, U e, U f, U g, U h) {                                        \
        ensure();                                                                                      \
        LONG k = InterlockedIncrement(&cnt_##n);                                                       \
        if (g_total < DETAIL_LIMIT) tlog("  > " #n "(%p, %p, %p, %p)", (void *)a, (void *)b, (void *)c, (void *)d); \
        U r = real_##n ? real_##n(a, b, c, d, e, f, g, h) : 0;                                         \
        if (detail()) tlog(#n "(%p, %p, %p, %p) -> %p  [#%ld]", (void *)a, (void *)b, (void *)c, (void *)d, (void *)r, k); \
        return r;                                                                                      \
    }

GENERIC(BinkDoFrameAsyncMulti)
GENERIC(BinkDoFrameAsyncWait)
GENERIC(BinkFreeGlobals)
GENERIC(BinkOpenDirectSound)
GENERIC(BinkPause)
GENERIC(BinkRequestStopAsyncThread)
GENERIC(BinkSetMemory)

// ---- experiment: report a different frame rate for one video and measure the game's tick rate ----
static unsigned long long g_lastOffset;   // from BinkSetFileOffset, identifies the next BinkOpen
static unsigned long long g_expOffset;    // video to experiment on (FF16BinkTrace.ini)
static unsigned g_expRate;                // frame rate to report (0 = off)
static U g_expHandle;
static double g_lastTick, g_sumDt, g_minDt = 1e9, g_maxDt;
static int g_ticks;

static U hook_BinkSetFileOffset(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    InterlockedIncrement(&cnt_BinkSetFileOffset);
    g_lastOffset = a;
    U r = real_BinkSetFileOffset ? real_BinkSetFileOffset(a, b, c, d, e, f, g, h) : 0;
    tlog("BinkSetFileOffset(offset=0x%llx)%s", (unsigned long long)a, (g_expRate && a == g_expOffset) ? "  <-- EXPERIMENT VIDEO" : "");
    return r;
}

static U hook_BinkGetSummary(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    LONG k = InterlockedIncrement(&cnt_BinkGetSummary);
    U r = real_BinkGetSummary ? real_BinkGetSummary(a, b, c, d, e, f, g, h) : 0;
    if (k <= 8 && b) {
        uint32_t *s = (uint32_t *)b;
        char line[600]; int n = 0;
        for (int i = 0; i < 36; i++) n += snprintf(line + n, sizeof line - n, "%u ", s[i]);
        tlog("BinkGetSummary(%p, size=0x%llx) [#%ld] -> %p  u32[0..35]: %s", (void *)a, (unsigned long long)c, k, (void *)r, line);
    }
    return r;
}
GENERIC(BinkSetSoundSystem)
GENERIC(BinkSetSoundTrack)
GENERIC(BinkSetVolume)
GENERIC(BinkStartAsyncThread)
GENERIC(BinkWaitStopAsyncThread)

static U hook_BinkOpen(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    InterlockedIncrement(&cnt_BinkOpen);
    // FF16 passes an open file HANDLE (flag 0x00800000), not a name, plus a prior BinkSetFileOffset.
    // Never dereference 'a' as a string.
    tlog("  > BinkOpen(handleOrName=%p, flags=0x%llx, c=%p, d=%p)", (void *)a, (unsigned long long)b, (void *)c, (void *)d);
    U r = real_BinkOpen ? real_BinkOpen(a, b, c, d, e, f, g, h) : 0;
    InterlockedExchange(&g_total, 0);
    tlog("BinkOpen(handleOrName=%p, flags=0x%llx) -> %p", (void *)a, (unsigned long long)b, (void *)r);
    dump_handle("open", r);
    if (r && g_expRate && g_lastOffset == g_expOffset) {
        g_expHandle = r;
        ((uint32_t *)r)[5] = g_expRate;   // FrameRate
        ((uint32_t *)r)[6] = 1;           // FrameRateDiv
        g_ticks = 0; g_lastTick = 0; g_sumDt = 0; g_minDt = 1e9; g_maxDt = 0;
        tlog("EXPERIMENT: reporting FrameRate=%u/1 for handle %p", g_expRate, (void *)r);
    }
    return r;
}

static U hook_BinkClose(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    InterlockedIncrement(&cnt_BinkClose);
    dump_handle("close", a);
    tlog("BinkClose(%p)  totals: DoFrameAsyncMulti=%ld DoFrameAsyncWait=%ld NextFrame=%ld GetFrameBuffersInfo=%ld Goto=%ld Pause=%ld",
         (void *)a, cnt_BinkDoFrameAsyncMulti, cnt_BinkDoFrameAsyncWait, cnt_BinkNextFrame, cnt_BinkGetFrameBuffersInfo,
         cnt_BinkGoto, cnt_BinkPause);
    return real_BinkClose ? real_BinkClose(a, b, c, d, e, f, g, h) : 0;
}

static U hook_BinkNextFrame(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    LONG k = InterlockedIncrement(&cnt_BinkNextFrame);
    U r = real_BinkNextFrame ? real_BinkNextFrame(a, b, c, d, e, f, g, h) : 0;
    if (detail()) { tlog("BinkNextFrame(%p)  [#%ld]", (void *)a, k); if (k <= 3) dump_handle("after next", a); }
    // tick statistics for every video (30-tick windows) so normal and experiment videos can be compared
    double t = now_ms();
    static U lastH; static double lt, sum, mn = 1e9, mx; static int n;
    if (a != lastH) { lastH = a; lt = 0; sum = 0; mn = 1e9; mx = 0; n = 0; }
    if (lt > 0) { double dt = t - lt; sum += dt; if (dt < mn) mn = dt; if (dt > mx) mx = dt; n++; }
    lt = t;
    if (n == 30) {
        uint32_t *p = (uint32_t *)a;
        tlog("TICKS %p%s: avg %.2f ms (min %.2f max %.2f) FrameNum=%u/%u rate=%u/%u", (void *)a, a == g_expHandle ? " [EXP]" : "",
             sum / n, mn, mx, p[3], p[2], p[5], p[6]);
        sum = 0; mn = 1e9; mx = 0; n = 0;
    }
    return r;
}

static U hook_BinkGoto(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    InterlockedIncrement(&cnt_BinkGoto);
    U r = real_BinkGoto ? real_BinkGoto(a, b, c, d, e, f, g, h) : 0;
    tlog("BinkGoto(%p, frame=%llu, flags=0x%llx) -> %p", (void *)a, (unsigned long long)b, (unsigned long long)c, (void *)r);
    return r;
}

static U hook_BinkGetFrameBuffersInfo(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    LONG k = InterlockedIncrement(&cnt_BinkGetFrameBuffersInfo);
    U r = real_BinkGetFrameBuffersInfo ? real_BinkGetFrameBuffersInfo(a, b, c, d, e, f, g, h) : 0;
    if (detail() && b) {
        uint32_t *fb = (uint32_t *)b;
        tlog("BinkGetFrameBuffersInfo(%p, %p)  [#%ld] total=%u Y=%ux%u C=%ux%u cur=%u set0.Y=%p set1.Y=%p binkFrameNum=%u",
             (void *)a, (void *)b, k, fb[0], fb[1], fb[2], fb[3], fb[4], fb[5],
             *(void **)(fb + 6), *(void **)(fb + 6 + 20), a ? ((uint32_t *)a)[3] : 0);
    }
    return r;
}

// ---- crash capture ----------------------------------------------------------------------------
static volatile LONG g_exc;
static LONG CALLBACK veh(EXCEPTION_POINTERS *ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    // skip C++ throws / debugger noise; log real faults
    if (code == 0xE06D7363 || code == 0x406D1388 || code == DBG_PRINTEXCEPTION_C || code == 0x4001000A) return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedIncrement(&g_exc) > 20) return EXCEPTION_CONTINUE_SEARCH;
    void *addr = ep->ExceptionRecord->ExceptionAddress;
    HMODULE mod = NULL; char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, addr, &mod))
        GetModuleFileNameA(mod, name, MAX_PATH);
    tlog("EXCEPTION 0x%08lx at %p (%s+0x%llx) info0=%p info1=%p rcx=%p rdx=%p", code, addr, strrchr(name, '\\') ? strrchr(name, '\\') + 1 : name,
         (unsigned long long)((BYTE *)addr - (BYTE *)mod), (void *)ep->ExceptionRecord->ExceptionInformation[0],
         (void *)ep->ExceptionRecord->ExceptionInformation[1], (void *)ep->ContextRecord->Rcx, (void *)ep->ContextRecord->Rdx);
    return EXCEPTION_CONTINUE_SEARCH;
}

// ---- delay-load IAT patching ------------------------------------------------------------------
typedef struct { const char *name; void *hook; } Entry;
#define ENTRY(n) {#n, (void *)hook_##n},
static const Entry g_entries[] = { BINK_FUNCS(ENTRY) };

static void patch_delay_iat(void) {
    HMODULE exe = GetModuleHandleA(NULL);
    BYTE *base = (BYTE *)exe;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (!dd.VirtualAddress) { tlog("ERROR: exe has no delay-load imports"); return; }
    for (IMAGE_DELAYLOAD_DESCRIPTOR *d = (void *)(base + dd.VirtualAddress); d->DllNameRVA; d++) {
        const char *dll = (const char *)(base + d->DllNameRVA);
        if (_stricmp(dll, "bink2w64.dll")) continue;
        IMAGE_THUNK_DATA *names = (void *)(base + d->ImportNameTableRVA);
        void **iat = (void **)(base + d->ImportAddressTableRVA);
        int patched = 0;
        for (int i = 0; names[i].u1.AddressOfData; i++) {
            if (IMAGE_SNAP_BY_ORDINAL(names[i].u1.Ordinal)) continue;
            const char *fn = (const char *)((IMAGE_IMPORT_BY_NAME *)(base + names[i].u1.AddressOfData))->Name;
            for (size_t j = 0; j < sizeof g_entries / sizeof g_entries[0]; j++) {
                if (strcmp(fn, g_entries[j].name)) continue;
                DWORD old;
                if (VirtualProtect(&iat[i], sizeof(void *), PAGE_READWRITE, &old)) {
                    iat[i] = g_entries[j].hook;
                    VirtualProtect(&iat[i], sizeof(void *), old, &old);
                    patched++;
                } else {
                    tlog("ERROR: VirtualProtect failed for %s (%lu)", fn, GetLastError());
                }
            }
        }
        tlog("patched %d bink2w64.dll delay-load slots", patched);
        return;
    }
    tlog("ERROR: bink2w64.dll not found among delay-load imports");
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID r) {
    (void)r;
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(inst);
    InitializeCriticalSection(&g_lock);
    QueryPerformanceFrequency(&g_qpf); QueryPerformanceCounter(&g_t0);
    GetModuleFileNameA(inst, g_dir, MAX_PATH);
    char *s = strrchr(g_dir, '\\'); if (s) *s = 0;
    char lp[MAX_PATH];
    snprintf(lp, sizeof lp, "%s\\FF16BinkTrace.log", g_dir);
    g_log = fopen(lp, "w");
    char ini[MAX_PATH], buf[64];
    snprintf(ini, sizeof ini, "%s\\FF16BinkTrace.ini", g_dir);
    GetPrivateProfileStringA("Experiment", "VideoOffset", "0", buf, sizeof buf, ini);
    g_expOffset = strtoull(buf, NULL, 0);
    g_expRate = GetPrivateProfileIntA("Experiment", "FrameRate", 0, ini);
    tlog("BinkTrace v4 loaded. experiment: offset=0x%llx rate=%u", g_expOffset, g_expRate);
    AddVectoredExceptionHandler(1, veh);
    patch_delay_iat(); // only writes pointers; the real DLL is loaded lazily on first call
    return TRUE;
}
