// seq60 - build the 60 fps frame sequence for one video, for encoding.
//
//   seq60 main <w> <h> <inbetween.yuv>   stdin: N real yuv420p frames (bk2dec)
//                                         stdout: real1, mid1, real2, mid2, ..., realN   (2N-1 frames)
//   seq60 hplane <w> <h>                 stdin: N real H planes (bk2dec, BK2PLANE=h), gray w*h
//                                         stdout: H1, H1, H2, H2, ..., HN                (2N-1 frames)
//                                         (in-between frames reuse the previous real frame's highlights)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include <fcntl.h>

static int rd(FILE *f, unsigned char *b, size_t n) { return fread(b, 1, n, f) == n; }
static int wr(const unsigned char *b, size_t n) { return fwrite(b, 1, n, stdout) == n; }

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: seq60 main|hplane w h [inbetween.yuv]\n"); return 2; }
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    size_t w = strtoul(argv[2], 0, 10), h = strtoul(argv[3], 0, 10);
    int hplane = !strcmp(argv[1], "hplane");
    size_t fb = hplane ? w * h : w * h + 2 * ((w + 1) / 2) * ((h + 1) / 2);
    unsigned char *cur = malloc(fb), *mid = malloc(fb);
    FILE *mids = NULL;
    if (!hplane) {
        if (argc < 5 || !(mids = fopen(argv[4], "rb"))) { fprintf(stderr, "cannot open in-between file\n"); return 1; }
    }
    long reals = 0, out = 0;
    if (!rd(stdin, cur, fb)) { fprintf(stderr, "no input\n"); return 1; }
    for (;;) {
        reals++;
        if (!wr(cur, fb)) return 1;
        out++;
        // is there another real frame? read it first so we never emit a trailing in-between
        unsigned char *next = malloc(fb);
        int more = rd(stdin, next, fb);
        if (!more) { free(next); break; }
        if (hplane) { if (!wr(cur, fb)) return 1; }
        else {
            if (!rd(mids, mid, fb)) { fprintf(stderr, "in-between file ended early at %ld\n", reals); return 1; }
            if (!wr(mid, fb)) return 1;
        }
        out++;
        free(cur); cur = next;
    }
    fflush(stdout);
    fprintf(stderr, "seq60 %s: %ld real frames -> %ld output frames\n", argv[1], reals, out);
    return 0;
}
