// FF16Movie60.asi - plays FF16's pre-rendered (Bink 2) cutscenes at 60 fps using pre-computed
// RIFE in-between frames.
//
// How it works
//  * ffxvi.exe delay-loads bink2w64.dll; we overwrite its 19 delay-import slots with our wrappers.
//  * The game identifies a video only by BinkSetFileOffset(archive offset) + BinkOpen(file handle).
//    If FF16Movie60\<OFFSET>.yuv exists, the video is "proxied":
//      - the game receives a fake HBINK (copy of the real header) reporting 60 fps and 2N-1 frames;
//        the game then ticks at 60 Hz (verified experimentally);
//      - the real Bink handle still decodes at 30 fps, advancing on odd virtual frames only, so the
//        audio, which Bink plays itself, stays in sync;
//      - the game gets its own pair of picture buffers. Odd virtual frames receive a copy of the real
//        decoded frame, even ones the in-between frame read from the .yuv file.
//  * Every other video is passed straight through.
//
// Game's per-tick call order (from BinkTrace): DoFrameAsyncWait -> NextFrame -> DoFrameAsyncMulti.
// Bink decodes frame f into plane set f % 2. Plane order in BinkGetFrameBuffersInfo: Y, Cb, Cr, A, H.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>
#define COBJMACROS
#include <dxgi.h>
#include "mfsource.c"

typedef uintptr_t U;
typedef U (*Fn8)(U, U, U, U, U, U, U, U);

// ---------------------------------------------------------------- logging / config
static FILE *g_log;
static CRITICAL_SECTION g_logLock;
static LARGE_INTEGER g_qpf, g_t0;
static char g_dir[MAX_PATH], g_dataDir[MAX_PATH];
static int g_enabled = 1, g_bothSets = 0, g_ringFrames = 8, g_buffers = 4;

static double now_ms(void) {
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - g_t0.QuadPart) * 1000.0 / (double)g_qpf.QuadPart;
}
static void mlog(const char *fmt, ...) {
    if (!g_log) return;
    EnterCriticalSection(&g_logLock);
    fprintf(g_log, "%10.3f ", now_ms());
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
    fputc('\n', g_log); fflush(g_log);
    LeaveCriticalSection(&g_logLock);
}

// ---------------------------------------------------------------- real Bink
#define BINK_FUNCS(X)                                                                                  \
    X(BinkClose) X(BinkDoFrameAsyncMulti) X(BinkDoFrameAsyncWait) X(BinkFreeGlobals)                   \
    X(BinkGetFrameBuffersInfo) X(BinkGetSummary) X(BinkGoto) X(BinkNextFrame) X(BinkOpen)              \
    X(BinkOpenDirectSound) X(BinkPause) X(BinkRequestStopAsyncThread) X(BinkSetFileOffset)             \
    X(BinkSetMemory) X(BinkSetSoundSystem) X(BinkSetSoundTrack) X(BinkSetVolume)                      \
    X(BinkStartAsyncThread) X(BinkWaitStopAsyncThread)
#define DECL_REAL(n) static Fn8 real_##n;
BINK_FUNCS(DECL_REAL)
static Fn8 real_BinkSetVideoOnOff;       // not imported by the game; looked up for stream mode

static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK resolve(PINIT_ONCE o, PVOID p, PVOID *c) {
    (void)o; (void)p; (void)c;
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\bink2w64.dll", g_dir);
    HMODULE m = LoadLibraryA(path);
    if (!m) { mlog("ERROR: cannot load %s (%lu)", path, GetLastError()); return TRUE; }
#define RESOLVE(n) real_##n = (Fn8)GetProcAddress(m, #n); if (!real_##n) mlog("ERROR: missing export " #n);
    BINK_FUNCS(RESOLVE)
    real_BinkSetVideoOnOff = (Fn8)GetProcAddress(m, "BinkSetVideoOnOff");
    return TRUE;
}
static void ensure(void) { InitOnceExecuteOnce(&g_once, resolve, NULL, NULL); }

// ---------------------------------------------------------------- frame buffer layout
typedef struct { uint8_t *buf; uint32_t alloc, pitch; } Plane;
typedef struct { Plane y, cb, cr, a, h; } PlaneSet;
typedef struct { uint32_t total, yw, yh, cw, ch, cur; PlaneSet sets[8]; } FrameBuffers;
#define BINK_FB_BYTES 264   // bytes Bink's BinkGetFrameBuffersInfo actually writes (fbprobe.c); never write more

// game allocator (defined further down)
static Fn8 g_gameAlloc, g_gameFree;
typedef struct { uint8_t *ptr; U a1, a2, a3, a4; } AllocRec;
static int find_alloc(const uint8_t *ptr, AllocRec *out);

// ---------------------------------------------------------------- proxy state
#define FAKE_BYTES 0x400
typedef struct Proxy {
    uint8_t fake[FAKE_BYTES];      // MUST be first: the game holds a pointer to this
    U real;
    size_t copyLen;
    uint32_t N, W, H, CW, CH;      // real frame count / dimensions
    uint32_t v;                    // current virtual frame (1..2N-1)
    int pending;                   // a real async decode is outstanding
    int started;                   // the initial decode (real frame 1) has been issued
    uint32_t published;            // virtual frame currently published to the game (cur)
    uint32_t lastReal;             // real frame number last copied into our buffers
    unsigned long long offset;
    // our picture buffers (2 sets) + real ones (for copying)
    uint8_t *mine[2][3];
    uint32_t pitch[3];
    uint8_t *realPlanes[2][3];
    int haveFB;
    // The game reads the plane pointers through a FrameBuffers pointer stored inside the Bink handle
    // (v0.4.1 showed it never touched the buffers returned by BinkGetFrameBuffersInfo).
    int fbOff;                     // offset of that pointer in the handle, -1 if not found
    FrameBuffers *realFB;
    FrameBuffers myFB;
    uint8_t *block[2], *blockSrc[2];   // our plane blocks from the game allocator (+ the Bink block they mirror)
    int ownVA[2][3];                   // plane allocated with VirtualAlloc instead
    AllocRec rec0;                     // Bink's allocation holding set 0 (args reused for extra blocks)
    uint8_t *phys[4][4];               // physical picture buffers rotated behind the 2 sets: Y, Cb, Cr, H
    // H = Bink 2's 5th plane: full-res HDR highlight data the game also uploads. Left pointing at Bink's
    // buffers (v0.5-v0.8) it came from another frame / was written mid-upload -> visible tearing.
    uint8_t *realH[2];
    uint32_t pitchH;
    int hasH, lastRealPhys;
    uint8_t *ownH[4];                  // H planes we had to VirtualAlloc
    int nphys;
    uint8_t *extraBlock;
    // in-between frame source
    HANDLE file;
    uint32_t count;                // in-between frames in file (should be N-1)
    size_t frameBytes;
    uint8_t *ring;                 // g_ringFrames slots
    volatile LONG slotFrame[64];   // which k (0-based) is in each slot, -1 = empty
    volatile LONG want;            // next k the game will need
    volatile LONG stop;
    HANDLE thread;
    // stats
    int misses, served, copied, lateWaits, forcedWaits;
    double maxLateMs;
    int countedPlaying;            // counted in g_playing (frame cap raised while > 0)
    // stream mode: every frame (real + in-between + highlights) comes from <OFFSET>.mp4/.h.mp4,
    // decoded ahead by mfsource.c; Bink only plays the audio (video decoding switched off)
    int stream;
    VSource *vs;
    int streamTimeouts;
    double maxStreamWait;
    int binkBehind, binkMaxLag;    // stream mode: ticks where Bink (audio) lagged, and by how many frames
    uint32_t finalRealFN;
    // diagnostics: guard page on the first page of each set's Y plane detects when the game reads it
    volatile LONG armed[2];
    volatile LONG content[2];      // virtual frame currently stored in each set
    volatile LONG reads, readsWin, dropped, droppedWin, detailReads;
    volatile LONG lastReadContent;
    volatile DWORD readerTid;
    double lastTick, sumDt; int nDt;
} Proxy;

#define MAX_PROXIES 4
static Proxy *g_proxies[MAX_PROXIES];
static CRITICAL_SECTION g_pxLock;
static unsigned long long g_lastOffset;

static Proxy *find_proxy(U h) {
    if (!h) return NULL;
    for (int i = 0; i < MAX_PROXIES; i++) if (g_proxies[i] && (U)g_proxies[i] == h) return g_proxies[i];
    return NULL;
}

static void sync_fake(Proxy *p) {
    memcpy(p->fake, (void *)p->real, p->copyLen);
    if (p->fbOff >= 0) *(FrameBuffers **)(p->fake + p->fbOff) = &p->myFB;
    uint32_t *f = (uint32_t *)p->fake;
    f[2] = 2 * p->N - 1;   // Frames
    f[3] = p->v;           // FrameNum
    if (p->v > 1) f[4] = p->v - 1; // LastFrameNum (keep Bink's value before the first advance)
    f[5] = 60; f[6] = 1;   // FrameRate / FrameRateDiv
}

static int read_frame(Proxy *p, LONG k, uint8_t *dst) {
    LARGE_INTEGER off; off.QuadPart = (LONGLONG)k * (LONGLONG)p->frameBytes;
    OVERLAPPED ov = {0}; ov.Offset = off.LowPart; ov.OffsetHigh = (DWORD)off.HighPart;
    DWORD got = 0;
    if (!ReadFile(p->file, dst, (DWORD)p->frameBytes, &got, &ov)) {
        if (GetLastError() == ERROR_IO_PENDING) GetOverlappedResult(p->file, &ov, &got, TRUE);
    }
    return got == p->frameBytes;
}

static DWORD WINAPI prefetch_thread(LPVOID arg) {
    Proxy *p = arg;
    LONG next = 0;
    while (!p->stop) {
        LONG want = p->want;
        if (next < want) next = want;                      // skipped ahead (e.g. Goto)
        if (next >= (LONG)p->count || next >= want + g_ringFrames) { Sleep(1); continue; }
        int slot = next % g_ringFrames;
        if (p->slotFrame[slot] != next) {
            p->slotFrame[slot] = -1;
            if (read_frame(p, next, p->ring + (size_t)slot * p->frameBytes)) p->slotFrame[slot] = next;
        }
        next++;
    }
    return 0;
}

// ---- read detection (diagnostics) ----
static int g_diag = 1;
static void disarm(Proxy *p, int set) {
    if (!g_diag || !p->mine[set][0]) return;
    DWORD old;
    if (InterlockedExchange(&p->armed[set], 0)) {
        // still armed = the game never read the previous frame in this set
        InterlockedIncrement(&p->dropped); InterlockedIncrement(&p->droppedWin);
        VirtualProtect(p->mine[set][0], 4096, PAGE_READWRITE, &old);
    }
}
static void arm(Proxy *p, int set, uint32_t v) {
    if (!g_diag || !p->mine[set][0]) return;
    DWORD old;
    p->content[set] = (LONG)v;
    VirtualProtect(p->mine[set][0], 4096, PAGE_READWRITE | PAGE_GUARD, &old);
    InterlockedExchange(&p->armed[set], 1);
}

// copy a yuv420p frame (packed planes) into physical buffer b
static void put_frame(Proxy *p, int b, const uint8_t *src) {
    const uint8_t *s = src;
    uint32_t w[3] = {p->W, p->CW, p->CW}, h[3] = {p->H, p->CH, p->CH};
    for (int pl = 0; pl < 3; pl++) {
        for (uint32_t r = 0; r < h[pl]; r++) memcpy(p->phys[b][pl] + (size_t)r * p->pitch[pl], s + (size_t)r * w[pl], w[pl]);
        s += (size_t)w[pl] * h[pl];
    }
}

// Make physical buffer b the game's "current" frame. With 4 physical buffers rotating behind Bink's
// 2 sets, each buffer is rewritten only every 4 frames (~66 ms at 60 fps, same as Bink's own 2 buffers
// at 30 fps), so the GPU never reads a buffer while we overwrite it (v0.6.1 showed tearing).
static void copy_h(Proxy *p, uint8_t *dst, const uint8_t *src) {
    for (uint32_t r = 0; r < p->H; r++) memcpy(dst + (size_t)r * p->pitchH, src + (size_t)r * p->pitchH, p->W);
}

static void publish(Proxy *p, uint32_t v, int b) {
    int s = v % 2;
    p->myFB.sets[s].y.buf = p->phys[b][0];
    p->myFB.sets[s].cb.buf = p->phys[b][1];
    p->myFB.sets[s].cr.buf = p->phys[b][2];
    if (p->hasH) p->myFB.sets[s].h.buf = p->phys[b][3];
    MemoryBarrier();
    p->myFB.cur = (uint32_t)s;
}

static void fill_inbetween(Proxy *p, uint32_t v) {
    // Chosen from the real frame actually shown last (not from v), so the sequence can never jump
    // backwards even if the game and Bink drift: between real r and r+1 is file frame r-1.
    LONG k = (LONG)p->lastReal - 1;
    int set = v % 2;
    if (k < 0 || k >= (LONG)p->count) { mlog("WARN: in-between %ld out of range", k); return; }
    int slot = k % g_ringFrames;
    const uint8_t *src;
    static uint8_t *tmp; static size_t tmpSize;
    if (p->slotFrame[slot] == k) {
        src = p->ring + (size_t)slot * p->frameBytes;
    } else {
        if (tmpSize < p->frameBytes) { free(tmp); tmp = malloc(p->frameBytes); tmpSize = p->frameBytes; }
        if (!tmp || !read_frame(p, k, tmp)) { mlog("ERROR: read of in-between %ld failed", k); return; }
        src = tmp;
        if (p->misses++ < 20) mlog("prefetch miss at in-between %ld (read synchronously)", k);
    }
    int b = (int)(v % (uint32_t)p->nphys);
    disarm(p, set);
    put_frame(p, b, src);
    // highlights: reuse the H plane of the real frame shown just before (no interpolated H data yet)
    if (p->hasH && p->lastRealPhys != b) copy_h(p, p->phys[b][3], p->phys[p->lastRealPhys][3]);
    publish(p, v, b);
    arm(p, set, v);
    p->served++;
    InterlockedExchange(&p->want, k + 1);
}

static void copy_real(Proxy *p, uint32_t v) {
    if (!p->haveFB) return;
    uint32_t rf = ((uint32_t *)p->real)[3];      // real FrameNum = frame just decoded
    int rs = rf % 2, b = (int)(v % (uint32_t)p->nphys);
    uint32_t w[3] = {p->W, p->CW, p->CW}, h[3] = {p->H, p->CH, p->CH};
    disarm(p, v % 2);
    for (int pl = 0; pl < 3; pl++)
        for (uint32_t r = 0; r < h[pl]; r++)
            memcpy(p->phys[b][pl] + (size_t)r * p->pitch[pl], p->realPlanes[rs][pl] + (size_t)r * p->pitch[pl], w[pl]);
    if (p->hasH) copy_h(p, p->phys[b][3], p->realH[rs]);
    p->lastRealPhys = b;
    publish(p, v, b);
    arm(p, v % 2, v);
    if (p->realFB && p->copied < 8) mlog("  real frame %u decoded: real FrameBuffers cur field = %u (set used by our copy: %d)", rf, p->realFB->cur, rs);
    p->copied++;
    p->lastReal = rf;
}

static Proxy *create_proxy(U real, unsigned long long offset) {
    char path[MAX_PATH], mp4[MAX_PATH], hmp4[MAX_PATH];
    snprintf(mp4, sizeof mp4, "%s\\%08llX.mp4", g_dataDir, offset);
    snprintf(hmp4, sizeof hmp4, "%s\\%08llX.h.mp4", g_dataDir, offset);
    snprintf(path, sizeof path, "%s\\%08llX.yuv", g_dataDir, offset);
    int stream = GetFileAttributesA(mp4) != INVALID_FILE_ATTRIBUTES;
    HANDLE f = INVALID_HANDLE_VALUE;
    if (!stream) {
        f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (f == INVALID_HANDLE_VALUE) return NULL;
    }

    uint32_t *rh = (uint32_t *)real;
    Proxy *p = VirtualAlloc(NULL, sizeof(Proxy), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p) { if (f != INVALID_HANDLE_VALUE) CloseHandle(f); return NULL; }
    p->real = real; p->offset = offset; p->file = f; p->stream = stream;
    p->W = rh[0]; p->H = rh[1]; p->N = rh[2]; p->CW = (p->W + 1) / 2; p->CH = (p->H + 1) / 2;
    p->frameBytes = (size_t)p->W * p->H + 2 * (size_t)p->CW * p->CH;
    if (stream) {
        p->count = p->N - 1;
        p->vs = vs_open(mp4, hmp4, p->W, p->H, g_ringFrames, mlog);
        if (!p->vs) { mlog("ERROR: cannot start decoder for %s", mp4); VirtualFree(p, 0, MEM_RELEASE); return NULL; }
        if (real_BinkSetVideoOnOff) real_BinkSetVideoOnOff(real, 0, 0, 0, 0, 0, 0, 0);   // Bink: audio only
        mlog("stream mode: %s (Bink video decoding %s)", mp4, real_BinkSetVideoOnOff ? "off" : "STILL ON - export missing");
    } else {
        LARGE_INTEGER sz; GetFileSizeEx(f, &sz);
        p->count = (uint32_t)(sz.QuadPart / (LONGLONG)p->frameBytes);
        if (p->count + 1 != p->N) {
            mlog("ERROR: %s has %u frames, expected %u - not using it", path, p->count, p->N - 1);
            CloseHandle(f); VirtualFree(p, 0, MEM_RELEASE); return NULL;
        }
    }
    MEMORY_BASIC_INFORMATION mi;
    VirtualQuery((void *)real, &mi, sizeof mi);
    size_t avail = (size_t)((uint8_t *)mi.BaseAddress + mi.RegionSize - (uint8_t *)real);
    p->copyLen = avail < FAKE_BYTES ? avail : FAKE_BYTES;
    p->v = 1;
    for (int i = 0; i < 64; i++) p->slotFrame[i] = -1;

    // find the FrameBuffers pointer inside the handle: a pointer to {2, W, H, W/2, H/2, ...}
    p->fbOff = -1;
    for (size_t o = 0; o + 8 <= p->copyLen; o += 8) {
        FrameBuffers *c = *(FrameBuffers **)((uint8_t *)real + o);
        if ((uintptr_t)c < 0x10000 || (uintptr_t)c > 0x7FFFFFFFFFFFULL) continue;
        MEMORY_BASIC_INFORMATION cm;
        if (!VirtualQuery(c, &cm, sizeof cm) || cm.State != MEM_COMMIT || (cm.Protect & (PAGE_NOACCESS | PAGE_GUARD))) continue;
        if (c->total >= 2 && c->total <= 8 && c->yw == p->W && c->yh == p->H && c->cw == p->CW && c->ch == p->CH) {
            p->fbOff = (int)o; p->realFB = c; break;
        }
    }
    if (p->fbOff >= 0) {
        // our own copy of the struct, with our own planes, allocated through the game's allocator in a
        // block shaped like Bink's (same size, planes at the same offsets)
        memset(&p->myFB, 0, sizeof p->myFB);
        memcpy(&p->myFB, p->realFB, BINK_FB_BYTES);  // only Bink's real struct size (measured: 264 bytes)
        uint32_t rows[3] = {p->H, p->CH, p->CH};
        for (int s = 0; s < 2; s++) {
            Plane *rp[3] = {&p->realFB->sets[s].y, &p->realFB->sets[s].cb, &p->realFB->sets[s].cr};
            Plane *mp[3] = {&p->myFB.sets[s].y, &p->myFB.sets[s].cb, &p->myFB.sets[s].cr};
            AllocRec rec;
            uint8_t *block = NULL;
            if (g_gameAlloc && find_alloc(rp[0]->buf, &rec)) {
                if (s == 1 && p->blockSrc[0] == rec.ptr) {
                    block = p->block[0];                        // both sets share one Bink block
                } else {
                    block = (uint8_t *)g_gameAlloc(rec.a1, rec.a2, rec.a3, rec.a4, 0, 0, 0, 0);
                    if (block) { p->block[s] = block; p->blockSrc[s] = rec.ptr; }
                }
                if (block)
                    mlog("set %d: Bink block %p (%llu bytes) -> our block %p from the game allocator", s, rec.ptr,
                         (unsigned long long)rec.a1, block);
            }
            for (int i = 0; i < 3; i++) {
                p->realPlanes[s][i] = rp[i]->buf;
                p->pitch[i] = rp[i]->pitch;
                if (block && rp[i]->buf >= rec.ptr && rp[i]->buf < rec.ptr + rec.a1) {
                    p->mine[s][i] = block + (rp[i]->buf - rec.ptr);
                } else {
                    if (i == 0) mlog("WARNING: set %d plane %d not inside a known game allocation - using VirtualAlloc", s, i);
                    p->mine[s][i] = VirtualAlloc(NULL, (size_t)rp[i]->pitch * (rows[i] + 256) + 65536, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                    p->ownVA[s][i] = 1;
                }
                mp[i]->buf = p->mine[s][i];
            }
            if (s == 0 && block) p->rec0 = rec;
        }
        // physical buffers 0/1 = the block above; 2/3 = a second identical block, if allowed and possible
        for (int s = 0; s < 2; s++) for (int i = 0; i < 3; i++) p->phys[s][i] = p->mine[s][i];
        p->nphys = 2;
        if (g_buffers >= 4 && p->block[0] && (!p->block[1] || p->block[1] == p->block[0]) && p->rec0.ptr) {
            uint8_t *x = (uint8_t *)g_gameAlloc(p->rec0.a1, p->rec0.a2, p->rec0.a3, p->rec0.a4, 0, 0, 0, 0);
            if (x) {
                p->extraBlock = x;
                for (int s = 0; s < 2; s++)
                    for (int i = 0; i < 3; i++) p->phys[2 + s][i] = x + (p->realPlanes[s][i] - p->rec0.ptr);
                p->nphys = 4;
            }
        }
        // H (highlight) planes: one per physical buffer, at Bink's offset inside our block when possible
        p->realH[0] = p->realFB->sets[0].h.buf; p->realH[1] = p->realFB->sets[1].h.buf;
        p->pitchH = p->realFB->sets[0].h.pitch;
        p->hasH = p->realH[0] && p->realH[1] && p->pitchH >= p->W;
        if (p->hasH) {
            for (int b = 0; b < p->nphys; b++) {
                uint8_t *blk = b < 2 ? p->block[0] : p->extraBlock;
                const uint8_t *src = p->realH[b % 2];
                if (blk && p->rec0.ptr && src >= p->rec0.ptr && src + (size_t)p->pitchH * p->H <= p->rec0.ptr + p->rec0.a1) {
                    p->phys[b][3] = blk + (src - p->rec0.ptr);
                } else {
                    p->phys[b][3] = p->ownH[b] = VirtualAlloc(NULL, (size_t)p->pitchH * (p->H + 256), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                }
            }
        }
        mlog("using %d rotating picture buffers, HDR highlight plane %s", p->nphys, p->hasH ? "handled" : "absent");
        p->haveFB = 1;
        mlog("found FrameBuffers pointer at handle+0x%x (sets=%u, cur field=%u); game will be pointed at our buffers",
             p->fbOff, p->realFB->total, p->realFB->cur);
    } else {
        mlog("WARNING: FrameBuffers pointer not found in handle header - the game may keep showing Bink's own buffers");
    }
    sync_fake(p);
    if (!p->stream) {
        p->ring = VirtualAlloc(NULL, (size_t)g_ringFrames * p->frameBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        p->thread = CreateThread(NULL, 0, prefetch_thread, p, 0, NULL);
    }
    mlog("PROXY ON offset=0x%llX %ux%u, %u frames -> %u virtual @60fps, %u in-between frames, header copy %zu bytes",
         offset, p->W, p->H, p->N, 2 * p->N - 1, p->count, p->copyLen);
    return p;
}

static void destroy_proxy(Proxy *p) {
    p->stop = 1;
    if (p->thread) { WaitForSingleObject(p->thread, 2000); CloseHandle(p->thread); }
    if (p->stream)
        mlog("PROXY OFF offset=0x%llX (stream): reached virtual frame %u/%u, frames shown %d, decoder late %d times (longest wait %.1f ms), Bink audio at real frame %u/%u, lagged %d ticks (max %d frames, never waited on)",
             p->offset, p->v, 2 * p->N - 1, p->served, p->streamTimeouts, p->maxStreamWait, p->finalRealFN, p->N, p->binkBehind, p->binkMaxLag);
    else
        mlog("PROXY OFF offset=0x%llX: reached virtual frame %u/%u, real frames copied %d, in-between served %d, prefetch misses %d, game reads %ld, frames never read %ld",
             p->offset, p->v, 2 * p->N - 1, p->copied, p->served, p->misses, p->reads, p->dropped);
    if (p->vs) vs_close(p->vs);
    if (p->file != INVALID_HANDLE_VALUE) CloseHandle(p->file);
    if (p->fbOff >= 0) {
        for (int s = 0; s < 2; s++) for (int pl = 0; pl < 3; pl++) if (p->ownVA[s][pl]) VirtualFree(p->mine[s][pl], 0, MEM_RELEASE);
        if (p->block[0] && g_gameFree) g_gameFree((U)p->block[0], 0, 0, 0, 0, 0, 0, 0);
        if (p->block[1] && p->block[1] != p->block[0] && g_gameFree) g_gameFree((U)p->block[1], 0, 0, 0, 0, 0, 0, 0);
        if (p->extraBlock && g_gameFree) g_gameFree((U)p->extraBlock, 0, 0, 0, 0, 0, 0, 0);
        for (int b = 0; b < 4; b++) if (p->ownH[b]) VirtualFree(p->ownH[b], 0, MEM_RELEASE);
    } else {
        for (int s = 0; s < 2; s++) for (int pl = 0; pl < 3; pl++) if (p->mine[s][pl]) VirtualFree(p->mine[s][pl], 0, MEM_RELEASE);
    }
    if (p->ring) VirtualFree(p->ring, 0, MEM_RELEASE);
    VirtualFree(p, 0, MEM_RELEASE);
}

// ---------------------------------------------------------------- diagnostics: reads + presents
static LONG CALLBACK guard_veh(EXCEPTION_POINTERS *ep) {
    if (ep->ExceptionRecord->ExceptionCode != STATUS_GUARD_PAGE_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    uint8_t *addr = (uint8_t *)ep->ExceptionRecord->ExceptionInformation[1];
    for (int i = 0; i < MAX_PROXIES; i++) {
        Proxy *p = g_proxies[i];
        if (!p) continue;
        for (int s = 0; s < 2; s++) {
            uint8_t *b = p->mine[s][0];
            if (!b || addr < b || addr >= b + 4096) continue;
            if (InterlockedExchange(&p->armed[s], 0)) {
                InterlockedIncrement(&p->reads); InterlockedIncrement(&p->readsWin);
                p->readerTid = GetCurrentThreadId();
                LONG c = p->content[s];
                if (InterlockedIncrement(&p->detailReads) <= 24)
                    mlog("  game read set %d holding virtual frame %ld (game is at v=%u) on thread %lu, previous read was frame %ld",
                         s, c, p->v, GetCurrentThreadId(), p->lastReadContent);
                p->lastReadContent = c;
            }
            return EXCEPTION_CONTINUE_EXECUTION;   // the guard bit is already cleared; retry the access
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

typedef struct { volatile DWORD tid; volatile LONG n; } PresentCount;
static PresentCount g_pc[8];
static void *g_origPresent, *g_origPresent1;
static volatile LONG g_presentHooked;
static void count_present(void) {
    DWORD t = GetCurrentThreadId();
    for (int i = 0; i < 8; i++) {
        if (g_pc[i].tid == t) { InterlockedIncrement(&g_pc[i].n); return; }
        if (g_pc[i].tid == 0 && InterlockedCompareExchange((volatile LONG *)&g_pc[i].tid, (LONG)t, 0) == 0) {
            InterlockedIncrement(&g_pc[i].n); return;
        }
    }
}
static HRESULT STDMETHODCALLTYPE hook_Present(void *sc, UINT sync, UINT flags) {
    count_present();
    return ((HRESULT(STDMETHODCALLTYPE *)(void *, UINT, UINT))g_origPresent)(sc, sync, flags);
}
static HRESULT STDMETHODCALLTYPE hook_Present1(void *sc, UINT sync, UINT flags, const void *params) {
    count_present();
    return ((HRESULT(STDMETHODCALLTYPE *)(void *, UINT, UINT, const void *))g_origPresent1)(sc, sync, flags, params);
}
static void format_presents(char *out, size_t n) {
    size_t k = 0; out[0] = 0;
    for (int i = 0; i < 8 && g_pc[i].tid; i++) {
        LONG c = InterlockedExchange(&g_pc[i].n, 0);
        k += snprintf(out + k, n - k, "thread %lu: %ld  ", g_pc[i].tid, c);
        if (k >= n) break;
    }
    if (!g_presentHooked) snprintf(out, n, "(present hook not installed)");
}

// Get IDXGISwapChain's vtable from a throwaway D3D11 swap chain and patch Present/Present1.
typedef HRESULT(WINAPI *D3D11CreateDeviceAndSwapChain_t)(void *, int, HMODULE, UINT, const void *, UINT, UINT,
                                                         const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **, void **, void *, void **);
static DWORD WINAPI install_present_hook(LPVOID arg) {
    (void)arg;
    HMODULE d3d11 = LoadLibraryA("d3d11.dll");
    D3D11CreateDeviceAndSwapChain_t create = d3d11 ? (D3D11CreateDeviceAndSwapChain_t)GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain") : NULL;
    if (!create) { mlog("present hook: d3d11 unavailable"); return 0; }
    HWND wnd = CreateWindowExA(0, "STATIC", "ff16movie60", WS_OVERLAPPED, 0, 0, 64, 64, NULL, NULL, NULL, NULL);
    DXGI_SWAP_CHAIN_DESC sd; memset(&sd, 0, sizeof sd);
    sd.BufferCount = 2; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = wnd; sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    IDXGISwapChain *sc = NULL; IUnknown *dev = NULL, *ctx = NULL;
    HRESULT hr = create(NULL, 1 /*HARDWARE*/, NULL, 0, NULL, 0, 7 /*SDK_VERSION*/, &sd, &sc, (void **)&dev, NULL, (void **)&ctx);
    if (FAILED(hr) || !sc) { mlog("present hook: dummy swap chain failed 0x%08lx", hr); if (wnd) DestroyWindow(wnd); return 0; }
    void **vt = *(void ***)sc;
    DWORD old;
    if (VirtualProtect(&vt[8], sizeof(void *) * 16, PAGE_READWRITE, &old)) {
        g_origPresent = vt[8];  InterlockedExchangePointer(&vt[8], (void *)hook_Present);
        g_origPresent1 = vt[22]; InterlockedExchangePointer(&vt[22], (void *)hook_Present1);
        VirtualProtect(&vt[8], sizeof(void *) * 16, old, &old);
        g_presentHooked = 1;
        mlog("present hook installed");
    }
    IDXGISwapChain_Release(sc);
    if (ctx) ctx->lpVtbl->Release(ctx);
    if (dev) dev->lpVtbl->Release(dev);
    DestroyWindow(wnd);
    return 0;
}

// ---------------------------------------------------------------- the game's allocator
// The game gives Bink its own allocator (BinkSetMemory). v0.5 crashed with a fail-fast inside the game
// as soon as it read picture planes we had allocated ourselves, so our planes now come from the same
// allocator, in a block shaped exactly like the one Bink got.
#define MAX_ALLOCS 1024
static AllocRec g_allocs[MAX_ALLOCS];
static volatile LONG g_allocCount, g_allocLogged;
static CRITICAL_SECTION g_allocLock;

static U wrap_alloc(U a, U b, U c, U d, U e, U f, U g, U h) {
    U r = g_gameAlloc(a, b, c, d, e, f, g, h);
    EnterCriticalSection(&g_allocLock);
    LONG i = g_allocCount++ % MAX_ALLOCS;
    g_allocs[i].ptr = (uint8_t *)r; g_allocs[i].a1 = a; g_allocs[i].a2 = b; g_allocs[i].a3 = c; g_allocs[i].a4 = d;
    LeaveCriticalSection(&g_allocLock);
    if (InterlockedIncrement(&g_allocLogged) <= 40 && a > 1024 * 1024)
        mlog("  bink alloc(%llu bytes, %p, %p) -> %p", (unsigned long long)a, (void *)b, (void *)c, (void *)r);
    return r;
}
static U wrap_free(U a, U b, U c, U d, U e, U f, U g, U h) {
    EnterCriticalSection(&g_allocLock);
    for (int i = 0; i < MAX_ALLOCS; i++) if (g_allocs[i].ptr == (uint8_t *)a) { g_allocs[i].ptr = NULL; break; }
    LeaveCriticalSection(&g_allocLock);
    return g_gameFree(a, b, c, d, e, f, g, h);
}
// find the live game allocation that contains ptr (a1 is the size in bytes)
static int find_alloc(const uint8_t *ptr, AllocRec *out) {
    int found = 0;
    EnterCriticalSection(&g_allocLock);
    for (int i = 0; i < MAX_ALLOCS; i++) {
        AllocRec *r = &g_allocs[i];
        if (r->ptr && ptr >= r->ptr && ptr < r->ptr + r->a1) { *out = *r; found = 1; break; }
    }
    LeaveCriticalSection(&g_allocLock);
    return found;
}

// ---------------------------------------------------------------- frame cap while a video plays
// The game draws videos at its normal frame cap; with a 30 cap only every other 60 fps frame is shown.
// ffxvi.exe has a small "set frame rate limit" function (found via FFXVIFix's Custom Framerate pattern,
// at +0x2173ac in the current build):
//     mov rax,[rip+settingsGlobal] ; ... store edx/edx>>32 to settings+0x105010+0x1f8/0x1fc
//     mov rcx,[rip+rendererGlobal] ; ... store rdx to renderer+0x1ab0, set dirty bit
// It takes the cap as rdx = (denominator << 32) | numerator (30 fps = 120/4) and ignores rcx.
// We call it to raise the cap to 60 while a converted video plays and restore the old value after.
typedef void (*SetFrameRate_t)(U unused, U rational);
static SetFrameRate_t g_setFrameRate;
static U *g_frSettingsGlobal;            // address of the settings object pointer
static int g_raiseCap = 1, g_videoCap = 60;
static LONG g_playing;                   // converted videos currently playing
static U g_savedRational;
static int g_capRaised;

static uint8_t *find_pattern(const char *pat) {
    uint8_t bytes[64]; int mask[64], n = 0;
    for (const char *s = pat; *s && n < 64;) {
        while (*s == ' ') s++;
        if (!*s) break;
        if (s[0] == '?') { mask[n] = 0; bytes[n++] = 0; s += (s[1] == '?') ? 2 : 1; }
        else { mask[n] = 1; bytes[n++] = (uint8_t)strtoul(s, (char **)&s, 16); }
    }
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t *p = base + sec->VirtualAddress, *end = p + sec->Misc.VirtualSize - n;
        for (; p < end; p++) {
            int k = 0;
            while (k < n && (!mask[k] || p[k] == bytes[k])) k++;
            if (k == n) return p;
        }
    }
    return NULL;
}

static void init_frame_cap(void) {
    if (!g_raiseCap) return;
    uint8_t *hit = find_pattern("48 ?? ?? ?? ?? 48 ?? ?? ?? ?? ?? ?? 48 ?? ?? 4D ?? ?? 4C ?? ?? 74 ??");
    // the pattern starts at the 2nd instruction; the function begins with mov rax,[rip+disp32] (48 8B 05)
    uint8_t *fn = hit ? hit - 7 : NULL;
    if (!fn || fn[0] != 0x48 || fn[1] != 0x8B || fn[2] != 0x05 || fn[-1] != 0xC3) {
        mlog("frame cap: setter not found (pattern %s) - videos will use the game's own cap", hit ? "matched, layout differs" : "not found");
        return;
    }
    int32_t disp; memcpy(&disp, fn + 3, 4);
    g_frSettingsGlobal = (U *)(fn + 7 + disp);
    g_setFrameRate = (SetFrameRate_t)fn;
    mlog("frame cap: setter at exe+0x%llx, settings pointer at exe+0x%llx",
         (unsigned long long)(fn - (uint8_t *)GetModuleHandleA(NULL)),
         (unsigned long long)((uint8_t *)g_frSettingsGlobal - (uint8_t *)GetModuleHandleA(NULL)));
}

static void video_started(Proxy *p) {
    if (p->countedPlaying) return;
    p->countedPlaying = 1;
    if (InterlockedIncrement(&g_playing) != 1 || !g_setFrameRate || !g_frSettingsGlobal) return;
    U settings = *g_frSettingsGlobal;
    if (!settings) return;
    uint32_t *cur = (uint32_t *)(settings + 0x105010 + 0x1f8);
    uint32_t num = cur[0], den = cur[1];
    if (!den || (double)num / den >= g_videoCap - 0.5) { mlog("frame cap: already %u/%u, leaving it", num, den); return; }
    g_savedRational = ((U)den << 32) | num;
    g_setFrameRate(0, ((U)100 << 32) | (U)(g_videoCap * 100));
    g_capRaised = 1;
    mlog("frame cap: raised from %u/%u (%.2f fps) to %d fps for the video", num, den, (double)num / den, g_videoCap);
}

static void video_ended(Proxy *p) {
    if (!p->countedPlaying) return;
    p->countedPlaying = 0;
    if (InterlockedDecrement(&g_playing) != 0 || !g_capRaised) return;
    g_setFrameRate(0, g_savedRational);
    g_capRaised = 0;
    mlog("frame cap: restored to %u/%u", (uint32_t)g_savedRational, (uint32_t)(g_savedRational >> 32));
}

// ---------------------------------------------------------------- hooks
#define PASS(n) static U hook_##n(U a, U b, U c, U d, U e, U f, U g, U h) { ensure(); return real_##n(a, b, c, d, e, f, g, h); }
PASS(BinkFreeGlobals) PASS(BinkOpenDirectSound) PASS(BinkRequestStopAsyncThread)

static U hook_BinkSetMemory(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    if (a && b && !g_gameAlloc) {
        g_gameAlloc = (Fn8)a; g_gameFree = (Fn8)b;
        mlog("game allocator captured: alloc=%p free=%p", (void *)a, (void *)b);
        return real_BinkSetMemory((U)wrap_alloc, (U)wrap_free, c, d, e, f, g, h);
    }
    return real_BinkSetMemory(a, b, c, d, e, f, g, h);
}
PASS(BinkSetSoundSystem) PASS(BinkSetSoundTrack) PASS(BinkStartAsyncThread) PASS(BinkWaitStopAsyncThread)

// handle-taking functions: translate proxy -> real
#define XLATE(n) static U hook_##n(U a, U b, U c, U d, U e, U f, U g, U h) { ensure(); Proxy *p = find_proxy(a); \
    U r = real_##n(p ? p->real : a, b, c, d, e, f, g, h); if (p) sync_fake(p); return r; }
XLATE(BinkPause) XLATE(BinkSetVolume)

static U hook_BinkSetFileOffset(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    g_lastOffset = a;
    return real_BinkSetFileOffset(a, b, c, d, e, f, g, h);
}

static U hook_BinkOpen(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    unsigned long long off = g_lastOffset;
    U r = real_BinkOpen(a, b, c, d, e, f, g, h);
    if (!r || !g_enabled) return r;
    Proxy *p = create_proxy(r, off);
    if (!p) return r;
    EnterCriticalSection(&g_pxLock);
    for (int i = 0; i < MAX_PROXIES; i++) if (!g_proxies[i]) { g_proxies[i] = p; break; }
    LeaveCriticalSection(&g_pxLock);
    return (U)p;
}

static U hook_BinkClose(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    Proxy *p = find_proxy(a);
    if (!p) return real_BinkClose(a, b, c, d, e, f, g, h);
    EnterCriticalSection(&g_pxLock);
    for (int i = 0; i < MAX_PROXIES; i++) if (g_proxies[i] == p) g_proxies[i] = NULL;
    LeaveCriticalSection(&g_pxLock);
    p->finalRealFN = ((uint32_t *)p->real)[3];       // read before Bink frees the handle
    U r = real_BinkClose(p->real, b, c, d, e, f, g, h);
    video_ended(p);
    destroy_proxy(p);
    return r;
}

static U hook_BinkGetSummary(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    Proxy *p = find_proxy(a);
    U r = real_BinkGetSummary(p ? p->real : a, b, c, d, e, f, g, h);
    if (p && b) {
        uint32_t *s = (uint32_t *)b;    // layout seen in BinkTrace: [15]/[16] FrameRate, [18] TotalFrames
        s[15] = 60; s[16] = 1; s[18] = 2 * p->N - 1;
    }
    return r;
}

static U hook_BinkGetFrameBuffersInfo(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    Proxy *p = find_proxy(a);
    U r = real_BinkGetFrameBuffersInfo(p ? p->real : a, b, c, d, e, f, g, h);
    if (!p || !b) return r;
    FrameBuffers *fb = (FrameBuffers *)b;
    if (fb->total < 2) { mlog("ERROR: unexpected frame buffer count %u", fb->total); return r; }
    if (p->fbOff >= 0) {
        // planes already set up from the handle's pointer. Patch fields IN PLACE: the game's buffer is
        // only as large as Bink's struct (264 bytes); copying our whole FrameBuffers (664 bytes) here
        // overflowed the game's stack in v0.5/v0.6 (fail-fast in __report_gsfailure).
        for (int s = 0; s < 2; s++) {
            fb->sets[s].y.buf = p->myFB.sets[s].y.buf;
            fb->sets[s].cb.buf = p->myFB.sets[s].cb.buf;
            fb->sets[s].cr.buf = p->myFB.sets[s].cr.buf;
            fb->sets[s].h.buf = p->myFB.sets[s].h.buf;
        }
        fb->cur = p->myFB.cur;
        return r;
    }
    for (int s = 0; s < 2; s++) {
        Plane *pl[3] = {&fb->sets[s].y, &fb->sets[s].cb, &fb->sets[s].cr};
        uint32_t rows[3] = {fb->yh, fb->ch, fb->ch};
        for (int i = 0; i < 3; i++) {
            p->realPlanes[s][i] = pl[i]->buf;
            p->pitch[i] = pl[i]->pitch;
            if (!p->mine[s][i])
                p->mine[s][i] = VirtualAlloc(NULL, (size_t)pl[i]->pitch * rows[i], MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            pl[i]->buf = p->mine[s][i];
            p->phys[s][i] = p->mine[s][i];
            p->nphys = 2;
        }
    }
    if (!p->haveFB) mlog("frame buffers: Y %ux%u pitch %u, C %ux%u pitch %u/%u", fb->yw, fb->yh, p->pitch[0], fb->cw, fb->ch, p->pitch[1], p->pitch[2]);
    p->haveFB = 1;
    return r;
}

// Pipeline, matching the game's movie loop (disassembled at ffxvi.exe+0xa49fb8):
//   per tick: Wait(h,0) -> if done: Next -> DoAsync -> upload(FrameBuffers[cur])   (catch-up: DoAsync,Next,Wait..)
//   i.e. the game UPLOADS AFTER DoAsync, showing the frame that completed at this tick's Wait.
// So frame v is completed and published (cur) at Wait(v). Real frame r is virtual v = 2r-1, the
// in-between (r, r+1) is v = 2r. The real decode of r+1 is started at DoAsync(v = 2r), giving Bink two
// ticks (~33 ms, like original 30 fps playback) before Wait(2r+1) needs it.
static void finish_real_decode(Proxy *p) {
    U r = real_BinkDoFrameAsyncWait(p->real, 0, 0, 0, 0, 0, 0, 0);
    if (!r) {
        p->lateWaits++;
        double t0 = now_ms();
        real_BinkDoFrameAsyncWait(p->real, (U)-1, 0, 0, 0, 0, 0, 0);
        double waited = now_ms() - t0;
        if (waited > p->maxLateMs) p->maxLateMs = waited;
    }
    p->pending = 0;
}

// stream mode, Bink side: Bink only produces audio now, so the game must never wait for it. v0.11
// still blocked on late Bink decodes (up to 152 ms in heavy scenes), which made the game fall behind
// its clock and skip frames = the remaining micro-stutter. Now we only poll Bink and let it catch up.
static void bink_poll(Proxy *p) {
    if (p->pending && real_BinkDoFrameAsyncWait(p->real, 0, 0, 0, 0, 0, 0, 0)) p->pending = 0;
}
static U bink_pump(Proxy *p, U threads, U count) {
    bink_poll(p);
    uint32_t realFN = ((uint32_t *)p->real)[3];
    uint32_t want = p->v / 2 + 1;                      // real frame that should be decoding by now
    if (want > p->N) want = p->N;
    if (want > realFN + 1) {                           // Bink is behind: note it, it catches up 1/tick
        p->binkBehind++;
        if (want - realFN > (uint32_t)p->binkMaxLag) p->binkMaxLag = (int)(want - realFN);
    }
    if (!p->pending && realFN < want) {
        real_BinkNextFrame(p->real, 0, 0, 0, 0, 0, 0, 0);
        p->pending = 1;
        U r = real_BinkDoFrameAsyncMulti(p->real, threads, count, 0, 0, 0, 0, 0);
        sync_fake(p);
        return r;
    }
    return 1;
}

// stream mode: frame v (1-based) is decoded frame v-1 of the 60 fps file
static void show_stream_frame(Proxy *p) {
    double waited = 0;
    LONG idx = (LONG)p->v - 1;
    // decoder start-up (Media Foundation + D3D11) takes ~0.5 s; the first frames may wait for it
    const uint8_t *src = vs_get(p->vs, idx, idx < 4 ? 3000 : 250, &waited);
    if (waited > p->maxStreamWait) p->maxStreamWait = waited;
    if (!src) {                                   // decoder failed/late: keep showing the previous frame
        if (p->streamTimeouts++ < 20) mlog("WARN: stream frame %ld not ready (decoder %s)", idx, p->vs->failed ? "failed" : "late");
        return;
    }
    if (waited > 4.0) p->streamTimeouts++;
    int b = (int)(p->v % (uint32_t)p->nphys);
    put_frame(p, b, src);                         // Y, Cb, Cr (same packed layout as the .yuv files)
    if (p->hasH) {
        const uint8_t *hs = src + p->vs->ySize + 2 * p->vs->cSize;
        for (uint32_t r = 0; r < p->H; r++) memcpy(p->phys[b][3] + (size_t)r * p->pitchH, hs + (size_t)r * p->W, p->W);
    }
    publish(p, p->v, b);
    vs_release(p->vs, idx);
    p->served++;
}

static void complete_frame(Proxy *p) {
    if (p->published == p->v) return;
    if (p->stream) {
        bink_poll(p);                             // never block on Bink in stream mode
        show_stream_frame(p);
        p->published = p->v;
        return;
    }
    if (p->v % 2 == 1) {
        if (p->pending) finish_real_decode(p);
        copy_real(p, p->v);
    } else {
        fill_inbetween(p, p->v);
    }
    p->published = p->v;
}

static U hook_BinkDoFrameAsyncMulti(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    Proxy *p = find_proxy(a);
    if (!p) return real_BinkDoFrameAsyncMulti(a, b, c, d, e, f, g, h);
    if (!p->started) {                                // initial decode of real frame 1 (or after Goto)
        p->started = 1; p->pending = 1;
        return real_BinkDoFrameAsyncMulti(p->real, b, c, d, e, f, g, h);
    }
    if (p->stream) return bink_pump(p, b, c);         // audio only: advance Bink without ever waiting
    if (p->v % 2 == 0) {
        if (p->pending) {                             // game skipped ahead (catch-up): finish & account
            finish_real_decode(p);
            p->lastReal = ((uint32_t *)p->real)[3];
        }
        if (((uint32_t *)p->real)[3] < p->N) {        // advance the real Bink and decode the next real frame
            real_BinkNextFrame(p->real, 0, 0, 0, 0, 0, 0, 0);
            p->pending = 1;
            U r = real_BinkDoFrameAsyncMulti(p->real, b, c, d, e, f, g, h);
            sync_fake(p);
            return r;
        }
    }
    return 1;
}

static U hook_BinkDoFrameAsyncWait(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    Proxy *p = find_proxy(a);
    if (!p) return real_BinkDoFrameAsyncWait(a, b, c, d, e, f, g, h);
    complete_frame(p);                                // always ready: we block on real decodes if needed
    sync_fake(p);
    return 1;
}

static U hook_BinkNextFrame(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    Proxy *p = find_proxy(a);
    if (!p) return real_BinkNextFrame(a, b, c, d, e, f, g, h);
    U r = 0;
    if (p->v + 1 > 2 * p->N - 1) { sync_fake(p); return 0; }
    video_started(p);                                 // first advance = playback really started
    p->v++;                                           // real Bink is advanced in DoAsync, not here
    sync_fake(p);
    double t = now_ms();
    if (p->lastTick > 0) { p->sumDt += t - p->lastTick; p->nDt++; }
    p->lastTick = t;
    if (p->nDt == 120) {
        char pres[256]; format_presents(pres, sizeof pres);
        mlog("ticks: avg %.2f ms, virtual %u/%u, real %u, shown real %u, late decodes %d (longest extra wait %.1f ms)",
             p->sumDt / p->nDt, p->v, 2 * p->N - 1, ((uint32_t *)p->real)[3], p->lastReal, p->lateWaits, p->maxLateMs);
        mlog("   last 2 s: game read %ld of 120 frames (never read: %ld) on thread %lu | presents: %s",
             InterlockedExchange(&p->readsWin, 0), InterlockedExchange(&p->droppedWin, 0), p->readerTid, pres);
        p->sumDt = 0; p->nDt = 0;
    }
    return r;
}

static U hook_BinkGoto(U a, U b, U c, U d, U e, U f, U g, U h) {
    ensure();
    Proxy *p = find_proxy(a);
    if (!p) return real_BinkGoto(a, b, c, d, e, f, g, h);
    uint32_t v = (uint32_t)b; if (v < 1) v = 1; if (v > 2 * p->N - 1) v = 2 * p->N - 1;
    v |= 1;                                            // land on a real frame
    U r = real_BinkGoto(p->real, (v + 1) / 2, c, d, e, f, g, h);
    p->v = v; p->pending = 0; p->started = 0; p->published = 0;   // next DoAsync re-issues the real decode
    InterlockedExchange(&p->want, (LONG)(v / 2));
    mlog("Goto virtual %u (real %u)", v, (v + 1) / 2);
    sync_fake(p);
    return r;
}

// ---------------------------------------------------------------- install
typedef struct { const char *name; void *hook; } Entry;
#define ENTRY(n) {#n, (void *)hook_##n},
static const Entry g_entries[] = { BINK_FUNCS(ENTRY) };

static void patch_delay_iat(void) {
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
    if (!dd.VirtualAddress) { mlog("ERROR: no delay-load imports"); return; }
    for (IMAGE_DELAYLOAD_DESCRIPTOR *d = (void *)(base + dd.VirtualAddress); d->DllNameRVA; d++) {
        if (_stricmp((const char *)(base + d->DllNameRVA), "bink2w64.dll")) continue;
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
                }
            }
        }
        mlog("patched %d/19 bink2w64.dll imports", patched);
        return;
    }
    mlog("ERROR: bink2w64.dll not among delay-load imports");
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID r) {
    (void)r;
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(inst);
    InitializeCriticalSection(&g_logLock);
    InitializeCriticalSection(&g_pxLock);
    InitializeCriticalSection(&g_allocLock);
    QueryPerformanceFrequency(&g_qpf); QueryPerformanceCounter(&g_t0);
    GetModuleFileNameA(inst, g_dir, MAX_PATH);
    char *s = strrchr(g_dir, '\\'); if (s) *s = 0;
    char ini[MAX_PATH], sub[MAX_PATH];
    snprintf(ini, sizeof ini, "%s\\FF16Movie60.ini", g_dir);
    g_enabled = GetPrivateProfileIntA("Main", "Enabled", 1, ini);
    g_bothSets = GetPrivateProfileIntA("Main", "WriteBothSets", 0, ini);
    g_ringFrames = GetPrivateProfileIntA("Main", "PrefetchFrames", 8, ini);
    if (g_ringFrames < 2) g_ringFrames = 2; if (g_ringFrames > 64) g_ringFrames = 64;
    GetPrivateProfileStringA("Main", "DataFolder", "FF16Movie60", sub, sizeof sub, ini);
    snprintf(g_dataDir, sizeof g_dataDir, "%s\\%s", g_dir, sub);
    if (GetPrivateProfileIntA("Main", "Log", 1, ini)) {
        char lp[MAX_PATH]; snprintf(lp, sizeof lp, "%s\\FF16Movie60.log", g_dir);
        g_log = fopen(lp, "w");
    }
    // Off by default: the guard-page trick crashed the game (0xC0000409) once it started reading our
    // buffers in v0.5 - the game's own exception handling sees the guard fault first.
    g_diag = GetPrivateProfileIntA("Main", "Diagnostics", 0, ini);
    g_buffers = GetPrivateProfileIntA("Main", "PictureBuffers", 4, ini);
    g_raiseCap = GetPrivateProfileIntA("FrameCap", "RaiseDuringVideos", 1, ini);
    g_videoCap = GetPrivateProfileIntA("FrameCap", "VideoFrameCap", 60, ini);
    mlog("FF16Movie60 0.12 loaded. enabled=%d data=%s buffers=%d prefetch=%d diagnostics=%d raiseCap=%d videoCap=%d",
         g_enabled, g_dataDir, g_buffers, g_ringFrames, g_diag, g_raiseCap, g_videoCap);
    patch_delay_iat();
    init_frame_cap();
    if (g_diag) AddVectoredExceptionHandler(1, guard_veh);
    // Present counting crashed the game at startup in v0.4 (conflict with DLSS/Streamline or
    // FFXVIFix hooks), so it is opt-in and off by default.
    if (GetPrivateProfileIntA("Main", "PresentHook", 0, ini)) {
        HANDLE t = CreateThread(NULL, 0, install_present_hook, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
