# FF16Movie60

Plays Final Fantasy XVI's pre-rendered (Bink 2, 30 fps) cutscenes at 60 fps, using in-between
frames generated offline with RIFE. Personal mod for the Steam version.

Status: working in-game for the first three New Game videos (60 fps confirmed, no tearing, audio in
sync, frame cap raised only while videos play). v0.11 plays every frame from pre-encoded H.264
files decoded on the GPU, with Bink reduced to audio only (removes Bink-decode stutter; ~250 MB per
34 s of 1440p video). Remaining: converting the rest of the cutscenes.

## Data format (v0.11+)

Per video, in `FF16Movie60\` next to the exe, named by archive offset:

- `<OFFSET>.mp4` - all 2N-1 frames at 60 fps (real, in-between, real, ...), H.264 High, untouched
  full-range Bink YUV (no colour conversion), made by `src/make_v60.ps1` (NVENC, `-cq 20`).
- `<OFFSET>.h.mp4` - the matching HDR highlight plane, stored in luma.

Decoded by `src/mfsource.c` (Media Foundation, DXVA hardware decode on a private D3D11 device) into
a ring of ready frames. The older `<OFFSET>.yuv` format (raw in-between frames only, real frames
from Bink) still works when no `.mp4` exists.

## How it works

- `ffxvi.exe` delay-loads `bink2w64.dll`. `FF16Movie60.asi` (loaded by Ultimate ASI Loader) replaces
  the 19 delay-import slots with wrappers. Videos without a prepared frame file pass straight through.
- The game identifies a video only by `BinkSetFileOffset(<archive offset>)` + `BinkOpen(<file handle>)`.
  If `FF16Movie60\<OFFSET>.yuv` exists next to the exe, the video is proxied:
  - the game gets a fake HBINK reporting 60 fps and 2N-1 frames; its movie loop paces by that rate;
  - the real Bink still decodes at 30 fps (so its own audio stays in sync), started one tick early so
    each decode gets ~33 ms;
  - the game's `FrameBuffers` pointer (HBINK+0xB0) is redirected to our planes (Y, Cb, Cr and the HDR
    highlight plane H), rotated over 4 physical buffers allocated through the game's own allocator.
- Each tick the game does `Wait -> Next -> DoAsync -> upload FrameBuffers[cur]`, so frames are
  completed and published at `Wait`.

### Findings that mattered (see comments in `src/FF16Movie60.c`)

| Symptom | Cause |
|---|---|
| Duplicated frames in decoder | Bink alternates plane sets by frame number; the `cur` field must be tracked |
| Wrong colours | Plane order is Y, Cb, Cr; data is full range (the game does its own colour processing) |
| Still 30 fps in-game | Game reads planes via HBINK+0xB0 (not the GetFrameBuffersInfo copy) and uploads after DoAsync |
| Crash `0xC0000409` | Writing more than Bink's 264-byte FrameBuffers struct into the game's stack buffer |
| Tearing | Bink's 5th "H" (HDR highlight) plane was left pointing at Bink's live buffer |
| Needs 60 fps render | The game draws videos at its normal frame cap; a 30 cap shows every other frame |

## Layout

| Path | What |
|---|---|
| `src/FF16Movie60.c` | The mod |
| `src/harness.c` | Drives the mod exactly like the game's movie loop, outputs uploaded frames |
| `src/bk2dec.c` | Decodes Bink 2 to raw YUV with the game's own `bink2w64.dll` |
| `src/make_i60.ps1` | Builds the in-between frame file for one video (decode -> RIFE -> raw yuv420p) |
| `src/BinkTrace.c` | Passive logger of the game's Bink calls (research tool) |
| `src/fbprobe.c`, `src/impdump.c` | Research tools (frame buffer layout, import table) |
| `src/disasm.py`, `src/binkcalls.py`, `src/callers.py` | Disassembly helpers (capstone + pefile) |
| `tools/*.ini` | Config files installed next to the game exe |
| `bk2_info.csv` | Index of the game's Bink videos (archive, offset, size, resolution, frames) |

## Build

```powershell
winget install zig.zig
.\build.ps1
```

Generating frame data also needs FFmpeg (`winget install Gyan.FFmpeg`), rife-ncnn-vulkan
(github.com/nihui/rife-ncnn-vulkan, extracted to `tools\rife\`), and the video extracted from the
game's `.pac` archive (offsets in `bk2_info.csv`).

## Install

Copy `tools\FF16Movie60.asi` and `tools\FF16Movie60.ini` into the game folder (next to `ffxvi.exe`,
with Ultimate ASI Loader present), and put generated `<OFFSET>.yuv` files in `FF16Movie60\` there.
Do not install `BinkTrace.asi` at the same time (both hook the same imports).

The game's frame cap must be at least 60 while these videos play.
