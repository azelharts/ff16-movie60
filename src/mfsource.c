// mfsource.c - decodes the 60 fps H.264 files (picture + highlight plane) with Media Foundation,
// hardware-accelerated (DXVA/NVDEC via a private D3D11 device) when possible, into a ring of ready
// frames that the mod copies from. Included by FF16Movie60.c (single translation unit).
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

#ifndef MF_SOURCE_READER_FIRST_VIDEO_STREAM_ID
#define MF_SOURCE_READER_FIRST_VIDEO_STREAM_ID 0xFFFFFFFC
#endif

typedef void (*VsLog)(const char *fmt, ...);

typedef struct VSource {
    uint32_t W, H, CW, CH;
    int ring;
    size_t ySize, cSize, slotSize;
    uint8_t *mem;                       // ring slots: Y | Cb | Cr | H
    volatile LONG *slotIdx;             // frame index held by each slot (-1 = none)
    volatile LONG want;                 // next frame the consumer needs
    volatile LONG stop, eof, failed;
    volatile LONG decoded;
    HANDLE thread;
    WCHAR mainPath[MAX_PATH], hPath[MAX_PATH];
    int hasH, hw;
    VsLog log;
} VSource;

typedef struct { IMFSourceReader *rd; uint32_t w, h; } Reader;

static HRESULT open_reader(VSource *vs, const WCHAR *path, IMFDXGIDeviceManager *mgr, Reader *out) {
    IMFAttributes *attr = NULL;
    HRESULT hr = MFCreateAttributes(&attr, 3);
    if (FAILED(hr)) return hr;
    if (mgr) {
        IMFAttributes_SetUnknown(attr, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)mgr);
        IMFAttributes_SetUINT32(attr, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    }
    hr = MFCreateSourceReaderFromURL(path, attr, &out->rd);
    IMFAttributes_Release(attr);
    if (FAILED(hr)) return hr;
    IMFMediaType *mt = NULL;
    MFCreateMediaType(&mt);
    IMFMediaType_SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(mt, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
    hr = IMFSourceReader_SetCurrentMediaType(out->rd, MF_SOURCE_READER_FIRST_VIDEO_STREAM_ID, NULL, mt);
    IMFMediaType_Release(mt);
    if (FAILED(hr)) { IMFSourceReader_Release(out->rd); out->rd = NULL; return hr; }
    IMFMediaType *cur = NULL;
    if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(out->rd, MF_SOURCE_READER_FIRST_VIDEO_STREAM_ID, &cur))) {
        UINT64 fs = 0;
        IMFMediaType_GetUINT64(cur, &MF_MT_FRAME_SIZE, &fs);
        out->w = (uint32_t)(fs >> 32); out->h = (uint32_t)fs;
        IMFMediaType_Release(cur);
    }
    (void)vs;
    return S_OK;
}

// read the next frame as NV12; calls back with (luma, uvInterleaved, pitch, rows). returns 0 at EOF/error
static int read_nv12(Reader *r, void (*sink)(void *, const uint8_t *, const uint8_t *, LONG, uint32_t), void *ctx) {
    for (;;) {
        DWORD idx, flags = 0; LONGLONG ts; IMFSample *s = NULL;
        HRESULT hr = IMFSourceReader_ReadSample(r->rd, MF_SOURCE_READER_FIRST_VIDEO_STREAM_ID, 0, &idx, &flags, &ts, &s);
        if (FAILED(hr)) return 0;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { if (s) IMFSample_Release(s); return 0; }
        if (!s) continue;
        IMFMediaBuffer *mb = NULL;
        int ok = 0;
        if (SUCCEEDED(IMFSample_GetBufferByIndex(s, 0, &mb))) {
            IMF2DBuffer *b2 = NULL;
            BYTE *p = NULL; LONG pitch = 0;
            if (SUCCEEDED(IMFMediaBuffer_QueryInterface(mb, &IID_IMF2DBuffer, (void **)&b2)) &&
                SUCCEEDED(IMF2DBuffer_Lock2D(b2, &p, &pitch))) {
                sink(ctx, p, p + (size_t)pitch * r->h, pitch, r->h);
                IMF2DBuffer_Unlock2D(b2);
                ok = 1;
            } else {
                DWORD max = 0, len = 0;
                if (SUCCEEDED(IMFMediaBuffer_Lock(mb, &p, &max, &len))) {
                    sink(ctx, p, p + (size_t)r->w * r->h, (LONG)r->w, r->h);
                    IMFMediaBuffer_Unlock(mb);
                    ok = 1;
                }
            }
            if (b2) IMF2DBuffer_Release(b2);
            IMFMediaBuffer_Release(mb);
        }
        IMFSample_Release(s);
        return ok;
    }
}

typedef struct { VSource *vs; uint8_t *slot; } SinkCtx;
static void sink_main(void *c, const uint8_t *y, const uint8_t *uv, LONG pitch, uint32_t rows) {
    SinkCtx *k = c; VSource *vs = k->vs; (void)rows;
    uint8_t *Y = k->slot, *Cb = Y + vs->ySize, *Cr = Cb + vs->cSize;
    for (uint32_t r = 0; r < vs->H; r++) memcpy(Y + (size_t)r * vs->W, y + (size_t)r * pitch, vs->W);
    for (uint32_t r = 0; r < vs->CH; r++) {
        const uint8_t *s = uv + (size_t)r * pitch;
        uint8_t *cb = Cb + (size_t)r * vs->CW, *cr = Cr + (size_t)r * vs->CW;
        for (uint32_t x = 0; x < vs->CW; x++) { cb[x] = s[2 * x]; cr[x] = s[2 * x + 1]; }
    }
}
static void sink_h(void *c, const uint8_t *y, const uint8_t *uv, LONG pitch, uint32_t rows) {
    SinkCtx *k = c; VSource *vs = k->vs; (void)uv; (void)rows;
    uint8_t *H = k->slot + vs->ySize + 2 * vs->cSize;
    for (uint32_t r = 0; r < vs->H; r++) memcpy(H + (size_t)r * vs->W, y + (size_t)r * pitch, vs->W);
}

static DWORD WINAPI vs_thread(LPVOID arg) {
    VSource *vs = arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    ID3D11Device *dev = NULL; ID3D11DeviceContext *ctx = NULL;
    IMFDXGIDeviceManager *mgr = NULL; UINT token = 0;
    if (SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                    NULL, 0, D3D11_SDK_VERSION, &dev, NULL, &ctx))) {
        ID3D10Multithread *mt = NULL;
        if (SUCCEEDED(ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D10Multithread, (void **)&mt))) {
            ID3D10Multithread_SetMultithreadProtected(mt, TRUE); ID3D10Multithread_Release(mt);
        }
        if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &mgr))) IMFDXGIDeviceManager_ResetDevice(mgr, (IUnknown *)dev, token);
    }
    Reader rm = {0}, rh = {0};
    HRESULT hr = open_reader(vs, vs->mainPath, mgr, &rm);
    vs->hw = SUCCEEDED(hr) && mgr;
    if (FAILED(hr) && mgr) hr = open_reader(vs, vs->mainPath, NULL, &rm);    // software fallback
    if (FAILED(hr) || rm.w != vs->W || rm.h != vs->H) {
        vs->log("ERROR: cannot decode %ls (hr=0x%08lx, %ux%u)", vs->mainPath, hr, rm.w, rm.h);
        vs->failed = 1;
    }
    if (!vs->failed && vs->hasH) {
        if (FAILED(open_reader(vs, vs->hPath, vs->hw ? mgr : NULL, &rh)) || rh.w != vs->W || rh.h != vs->H) {
            vs->log("WARNING: cannot decode highlight file %ls - highlights disabled", vs->hPath);
            vs->hasH = 0;
        }
    }
    if (!vs->failed) vs->log("video decoder ready: %s, %ux%u, highlight stream %s", vs->hw ? "hardware (DXVA)" : "software",
                            vs->W, vs->H, vs->hasH ? "yes" : "no");
    for (LONG i = 0; !vs->failed && !vs->stop; i++) {
        while (!vs->stop && i >= vs->want + vs->ring) Sleep(1);
        if (vs->stop) break;
        int slot = i % vs->ring;
        InterlockedExchange(&vs->slotIdx[slot], -1);
        SinkCtx k = {vs, vs->mem + (size_t)slot * vs->slotSize};
        if (!read_nv12(&rm, sink_main, &k)) { vs->eof = 1; break; }
        if (vs->hasH) { if (!read_nv12(&rh, sink_h, &k)) memset(k.slot + vs->ySize + 2 * vs->cSize, 0, vs->ySize); }
        else memset(k.slot + vs->ySize + 2 * vs->cSize, 0, vs->ySize);
        InterlockedExchange(&vs->slotIdx[slot], i);
        InterlockedIncrement(&vs->decoded);
    }
    if (rh.rd) IMFSourceReader_Release(rh.rd);
    if (rm.rd) IMFSourceReader_Release(rm.rd);
    if (mgr) IMFDXGIDeviceManager_Release(mgr);
    if (ctx) ID3D11DeviceContext_Release(ctx);
    if (dev) ID3D11Device_Release(dev);
    MFShutdown();
    CoUninitialize();
    return 0;
}

static VSource *vs_open(const char *mainPath, const char *hPath, uint32_t W, uint32_t H, int ring, VsLog log) {
    VSource *vs = calloc(1, sizeof *vs);
    vs->W = W; vs->H = H; vs->CW = (W + 1) / 2; vs->CH = (H + 1) / 2; vs->ring = ring; vs->log = log;
    vs->ySize = (size_t)W * H; vs->cSize = (size_t)vs->CW * vs->CH;
    vs->slotSize = 2 * vs->ySize + 2 * vs->cSize;
    vs->mem = VirtualAlloc(NULL, vs->slotSize * ring, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    vs->slotIdx = calloc(ring, sizeof(LONG));
    if (!vs->mem || !vs->slotIdx) { free(vs); return NULL; }
    for (int i = 0; i < ring; i++) vs->slotIdx[i] = -1;
    MultiByteToWideChar(CP_ACP, 0, mainPath, -1, vs->mainPath, MAX_PATH);
    vs->hasH = hPath && GetFileAttributesA(hPath) != INVALID_FILE_ATTRIBUTES;
    if (vs->hasH) MultiByteToWideChar(CP_ACP, 0, hPath, -1, vs->hPath, MAX_PATH);
    vs->thread = CreateThread(NULL, 0, vs_thread, vs, 0, NULL);
    return vs;
}

// Wait (up to timeoutMs) for frame idx; returns a pointer to its slot (Y|Cb|Cr|H) or NULL.
static const uint8_t *vs_get(VSource *vs, LONG idx, int timeoutMs, double *waitedMs) {
    int slot = idx % vs->ring;
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    if (idx > vs->want) InterlockedExchange(&vs->want, idx);       // skipped ahead: let the decoder run on
    for (;;) {
        if (vs->slotIdx[slot] == idx) break;
        if (vs->failed || (vs->eof && vs->decoded <= idx)) return NULL;
        QueryPerformanceCounter(&t1);
        if ((t1.QuadPart - t0.QuadPart) * 1000 / f.QuadPart >= timeoutMs) return NULL;
        Sleep(0);
    }
    QueryPerformanceCounter(&t1);
    if (waitedMs) *waitedMs = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
    return vs->mem + (size_t)slot * vs->slotSize;
}
static void vs_release(VSource *vs, LONG idx) { if (idx + 1 > vs->want) InterlockedExchange(&vs->want, idx + 1); }

static void vs_close(VSource *vs) {
    if (!vs) return;
    vs->stop = 1;
    if (vs->thread) { WaitForSingleObject(vs->thread, 3000); CloseHandle(vs->thread); }
    VirtualFree(vs->mem, 0, MEM_RELEASE);
    free((void *)vs->slotIdx);
    free(vs);
}
