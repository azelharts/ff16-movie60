// fbprobe - dump BinkGetFrameBuffersInfo output so we can learn its layout.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

typedef void *HBINK;
typedef HBINK (*BinkOpen_t)(const char *, unsigned);
typedef int (*BinkDoFrame_t)(HBINK);
typedef void (*BinkNextFrame_t)(HBINK);
typedef void (*BinkGetFrameBuffersInfo_t)(HBINK, void *);
typedef void (*BinkClose_t)(HBINK);

int main(int argc, char **argv) {
    HMODULE m = LoadLibraryA(argv[1]);
    BinkOpen_t Open = (BinkOpen_t)GetProcAddress(m, "BinkOpen");
    BinkDoFrame_t Do = (BinkDoFrame_t)GetProcAddress(m, "BinkDoFrame");
    BinkNextFrame_t Next = (BinkNextFrame_t)GetProcAddress(m, "BinkNextFrame");
    BinkGetFrameBuffersInfo_t Info = (BinkGetFrameBuffersInfo_t)GetProcAddress(m, "BinkGetFrameBuffersInfo");
    BinkClose_t Close = (BinkClose_t)GetProcAddress(m, "BinkClose");
    HBINK b = Open(argv[2], 0);
    if (!b) { printf("open failed\n"); return 1; }

    unsigned char fb[1024];
    memset(fb, 0xCD, sizeof fb);
    for (int i = 0; i < 30; i++) { Do(b); Next(b); }
    Do(b);
    Info(b, fb);
    int used = sizeof fb;
    while (used > 0 && fb[used - 1] == 0xCD) used--;
    printf("bytes written: %d\n", used);
    for (int o = 0; o < used; o += 8) {
        uint64_t q; uint32_t a, c; memcpy(&q, fb + o, 8); memcpy(&a, fb + o, 4); memcpy(&c, fb + o + 4, 4);
        printf("+%3d  u32 %10u %10u   u64 0x%016llx\n", o, a, c, (unsigned long long)q);
    }
    // Try every pointer-looking value as a plane: print bytes at its start and middle.
    for (int o = 0; o + 8 <= used; o += 8) {
        uint64_t q; memcpy(&q, fb + o, 8);
        if (q > 0x10000 && q < 0x00007fffffffffffULL) {
            MEMORY_BASIC_INFORMATION mi;
            if (VirtualQuery((void *)q, &mi, sizeof mi) && mi.State == MEM_COMMIT) {
                unsigned char *p = (unsigned char *)q;
                printf("ptr@+%d region=%llu KB: ", o, (unsigned long long)mi.RegionSize / 1024);
                for (int k = 0; k < 8; k++) printf("%02x", p[k]);
                printf(" mid:");
                size_t mid = mi.RegionSize / 2 - ((uintptr_t)p - (uintptr_t)mi.BaseAddress) / 2;
                for (int k = 0; k < 8; k++) printf("%02x", p[mid + k]);
                printf("\n");
            }
        }
    }
    Close(b);
    return 0;
}
