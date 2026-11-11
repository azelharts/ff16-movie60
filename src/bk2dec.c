// bk2dec - decode a Bink 2 video to raw yuv420p frames on stdout, using the game's own bink2w64.dll.
// usage: bk2dec <bink2w64.dll> <video.bk2> [startFrame=1] [count=0 (all)]
// Prints "INFO w h frames fpsNum fpsDen" to stderr.
//
// BinkCopyToBuffer is a no-op in FF16's build, so we read Bink's internal YUV planes through
// BinkGetFrameBuffersInfo. Layout (learned with fbprobe.c):
//   +0 u32 TotalFrames, +4 YWidth, +8 YHeight, +12 CWidth, +16 CHeight, +20 FrameNum (current set)
//   +24 plane sets, 80 bytes each: 5 planes {void *Buffer; u32 Allocate; u32 Pitch} = Y, Cb, Cr, A, H
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <io.h>
#include <fcntl.h>

typedef void *HBINK;
typedef HBINK (*BinkOpen_t)(const char *, unsigned);
typedef int (*BinkDoFrame_t)(HBINK);
typedef void (*BinkNextFrame_t)(HBINK);
typedef void (*BinkGetFrameBuffersInfo_t)(HBINK, void *);
typedef void (*BinkClose_t)(HBINK);
typedef const char *(*BinkGetError_t)(void);

typedef struct { unsigned char *buf; uint32_t alloc, pitch; } Plane;
// Plane order verified visually (skin tones / eye colour): Y, Cb, Cr, A, H. Values are full range (0-255).
typedef struct { Plane y, cb, cr, a, h; } PlaneSet;
typedef struct {
    uint32_t total, yw, yh, cw, ch, cur;
    PlaneSet sets[8];
} FrameBuffers;

static int write_plane(const Plane *p, uint32_t w, uint32_t h) {
    for (uint32_t r = 0; r < h; r++)
        if (fwrite(p->buf + (size_t)r * p->pitch, 1, w, stdout) != w) return 0;
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: bk2dec dll video [start] [count]\n"); return 2; }
    unsigned start = argc > 3 ? (unsigned)atoi(argv[3]) : 1;
    unsigned count = argc > 4 ? (unsigned)atoi(argv[4]) : 0;
    if (start < 1) start = 1;

    HMODULE m = LoadLibraryA(argv[1]);
    if (!m) { fprintf(stderr, "cannot load %s (%lu)\n", argv[1], GetLastError()); return 1; }
    BinkOpen_t Open = (BinkOpen_t)GetProcAddress(m, "BinkOpen");
    BinkDoFrame_t Do = (BinkDoFrame_t)GetProcAddress(m, "BinkDoFrame");
    BinkNextFrame_t Next = (BinkNextFrame_t)GetProcAddress(m, "BinkNextFrame");
    BinkGetFrameBuffersInfo_t Info = (BinkGetFrameBuffersInfo_t)GetProcAddress(m, "BinkGetFrameBuffersInfo");
    BinkClose_t Close = (BinkClose_t)GetProcAddress(m, "BinkClose");
    BinkGetError_t Err = (BinkGetError_t)GetProcAddress(m, "BinkGetError");
    if (!Open || !Do || !Next || !Info || !Close) { fprintf(stderr, "missing Bink exports\n"); return 1; }

    HBINK b = Open(argv[2], 0);
    if (!b) { fprintf(stderr, "BinkOpen failed: %s\n", Err ? Err() : "?"); return 1; }
    uint32_t *hd = (uint32_t *)b; // Width, Height, Frames, FrameNum, LastFrameNum, FrameRate, FrameRateDiv
    uint32_t w = hd[0], ht = hd[1], frames = hd[2];
    fprintf(stderr, "INFO %u %u %u %u %u\n", w, ht, frames, hd[5], hd[6]);

    unsigned last = count ? start + count - 1 : frames;
    if (last > frames) last = frames;
    uint32_t cw = (w + 1) / 2, ch = (ht + 1) / 2;
    _setmode(_fileno(stdout), _O_BINARY);

    FrameBuffers fb;
    for (unsigned f = 1; f <= last; f++) {
        Do(b);
        if (f >= start) {
            memset(&fb, 0, sizeof fb);
            Info(b, &fb);
            if (fb.total == 0 || fb.total > 8 || fb.cur >= fb.total) {
                fprintf(stderr, "bad frame buffer info at frame %u (total=%u cur=%u)\n", f, fb.total, fb.cur);
                return 1;
            }
            // The +20 field is not the current set (it stays 0). Bink alternates sets by frame number:
            // even frames decode into set 0, odd frames into set 1 (verified with frame-difference test).
            unsigned idx = f % fb.total;
            if (getenv("BK2DEBUG")) {
                uint32_t *hb = (uint32_t *)b;
                fprintf(stderr, "frame %u cur=%u binkFrameNum=%u lastFrameNum=%u y0=%p y1=%p\n", f, fb.cur, hb[3], hb[4],
                        (void *)fb.sets[0].y.buf, (void *)fb.sets[1].y.buf);
            }
            PlaneSet *s = &fb.sets[idx];
            if (!s->y.buf || !s->cb.buf || !s->cr.buf) { fprintf(stderr, "null plane at frame %u\n", f); return 1; }
            const char *only = getenv("BK2PLANE");
            if (only && *only == 'h') {                 // debug: the 5th ("H") plane only, full res gray
                if (!s->h.buf) { fprintf(stderr, "no H plane\n"); return 1; }
                if (f == start) fprintf(stderr, "H plane pitch %u alloc %u\n", s->h.pitch, s->h.alloc);
                if (!write_plane(&s->h, w, ht)) break;
            } else
            // yuv420p order: Y, U (Cb), V (Cr)
            if (!write_plane(&s->y, w, ht) || !write_plane(&s->cb, cw, ch) || !write_plane(&s->cr, cw, ch)) break;
        }
        if (f < last) Next(b);
    }
    fflush(stdout);
    Close(b);
    return 0;
}
