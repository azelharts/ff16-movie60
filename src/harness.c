// harness - drives FF16Movie60's hooks the way ffxvi.exe does (call order taken from BinkTrace)
// and writes every frame the game would display to stdout as yuv420p.
// usage: harness <gameDir> <video.bk2> <archiveOffsetHex>
#include "FF16Movie60.c"
#include <io.h>
#include <fcntl.h>

// stand-in for the game's allocator (the game passes its own to BinkSetMemory at startup)
static U h_alloc(U a, U b, U c, U d, U e, U f, U g, U h) { (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; return (U)_aligned_malloc(a, 4096); }
static U h_free(U a, U b, U c, U d, U e, U f, U g, U h) { (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; _aligned_free((void *)a); return 0; }

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: harness gameDir video.bk2 offsetHex\n"); return 2; }
    QueryPerformanceFrequency(&g_qpf); QueryPerformanceCounter(&g_t0);
    InitializeCriticalSection(&g_logLock); InitializeCriticalSection(&g_pxLock); InitializeCriticalSection(&g_allocLock);
    g_log = stderr;
    g_diag = 0;   // same as in-game default (guard-page read detection predates the 4-buffer rotation)
    snprintf(g_dir, sizeof g_dir, "%s", argv[1]);
    snprintf(g_dataDir, sizeof g_dataDir, "%s\\FF16Movie60", argv[1]);
    _setmode(_fileno(stdout), _O_BINARY);

    hook_BinkSetMemory((U)h_alloc, (U)h_free, 0, 0, 0, 0, 0, 0);
    // the game starts Bink's 4 async decode threads once at startup (seen in BinkTrace)
    for (U t = 0; t < 4; t++) hook_BinkStartAsyncThread(t, 0, 0, 0, 0, 0, 0, 0);
    hook_BinkSetFileOffset(strtoull(argv[3], NULL, 16), 0, 0, 0, 0, 0, 0, 0);
    U h = hook_BinkOpen((U)argv[2], 0, 0, 0, 0, 0, 0, 0);     // by name here; the game passes a handle
    if (!h) { fprintf(stderr, "open failed\n"); return 1; }
    if (!find_proxy(h)) { fprintf(stderr, "video was NOT proxied (data file missing?)\n"); return 1; }

    uint32_t sum[64];
    hook_BinkGetSummary(h, (U)sum, 0x90, 0, 0, 0, 0, 0);
    // like the game: a buffer exactly as large as Bink's struct, followed by a canary
    static struct { union { FrameBuffers fb; uint8_t raw[BINK_FB_BYTES]; } u; } __attribute__((aligned(16))) gbuf;
    uint8_t *canary = (uint8_t *)&gbuf + BINK_FB_BYTES;
    static uint8_t backing[sizeof(FrameBuffers) + 1024];
    (void)gbuf;
    uint8_t *game = backing;                               // [0, 264) game buffer, [264, ...) canary
    memset(backing, 0xAB, sizeof backing);
    hook_BinkGetFrameBuffersInfo(h, (U)game, 0, 0, 0, 0, 0, 0);
    int smashed = 0;
    for (size_t i = BINK_FB_BYTES; i < sizeof backing; i++) if (backing[i] != 0xAB) { smashed = 1; break; }
    fprintf(stderr, "GetFrameBuffersInfo wrote past Bink's 264 bytes: %s\n", smashed ? "YES (BUG)" : "no");
    (void)canary;
    FrameBuffers fb; memcpy(&fb, game, sizeof fb);
    uint32_t *hd = (uint32_t *)h;
    fprintf(stderr, "game sees: %ux%u frames=%u rate=%u/%u  summary rate=%u/%u frames=%u\n",
            hd[0], hd[1], hd[2], hd[5], hd[6], sum[15], sum[16], sum[18]);

    // upload exactly like ffxvi.exe+0xa49c90: FrameBuffers pointer at handle+0xB0, set chosen by 'cur'
    #define UPLOAD() do { \
        FrameBuffers *gfb = *(FrameBuffers **)((uint8_t *)h + 0xB0); \
        PlaneSet *s = &gfb->sets[gfb->cur]; \
        Proxy *px = find_proxy(h); \
        if (px && px->hasH && (s->h.buf == px->realH[0] || s->h.buf == px->realH[1])) hFromBink++; \
        volatile uint8_t touch = s->y.buf[0]; (void)touch; \
        fwrite(s->y.buf, 1, (size_t)s->y.pitch * fb.yh, stdout); \
        fwrite(s->cb.buf, 1, (size_t)s->cb.pitch * fb.ch, stdout); \
        fwrite(s->cr.buf, 1, (size_t)s->cr.pitch * fb.ch, stdout); \
        shown++; } while (0)

    uint32_t threads[4] = {0, 1, 2, 3}, shown = 0, notReady = 0, hFromBink = 0;
    // open sequence (ffxvi.exe+0xa4a63d..0xa4a661): DoAsync, Wait(-1), upload
    hook_BinkDoFrameAsyncMulti(h, (U)threads, 4, 0, 0, 0, 0, 0);
    hook_BinkDoFrameAsyncWait(h, 0xFFFFFFFF, 0, 0, 0, 0, 0, 0);
    UPLOAD();
    hook_BinkPause(h, 0, 0, 0, 0, 0, 0, 0);

    // playback loop (ffxvi.exe+0xa4a7ba..0xa4a89c), one iteration per 16.7 ms tick, no catch-up:
    //   if FrameNum >= Frames: end;  if Wait(0)==1: Next, DoAsync;  upload
    for (;;) {
        Sleep(16);
        if (hd[3] >= hd[2]) break;
        if (hook_BinkDoFrameAsyncWait(h, 0, 0, 0, 0, 0, 0, 0) == 1) {
            hook_BinkNextFrame(h, 0, 0, 0, 0, 0, 0, 0);
            hook_BinkDoFrameAsyncMulti(h, (U)threads, 4, 0, 0, 0, 0, 0);
        } else notReady++;
        UPLOAD();
    }
    fprintf(stderr, "ticks where the frame was not ready yet: %u\n", notReady);
    fprintf(stderr, "uploads whose H plane still pointed at Bink's own buffer: %u\n", hFromBink);
    fprintf(stderr, "displayed %u frames\n", shown);
    hook_BinkClose(h, 0, 0, 0, 0, 0, 0, 0);
    return 0;
}
