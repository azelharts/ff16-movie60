# FF16Movie60: 60 FPS pre-rendered cutscenes mod for Final Fantasy XVI

[![Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/azelharts)

Plays Final Fantasy XVI's pre-rendered cutscenes at 60 fps instead of 30.

The game ships about a hundred of its big cinematic scenes as 30 fps Bink videos. Real-time frame
generation doesn't help with these, because they're videos, not rendered scenes. This mod swaps them
for 60 fps versions made offline with RIFE frame interpolation. It does that at playback, without
touching the game's files.

[![30 vs 60 fps comparison on YouTube](https://i.ytimg.com/vi/3lBGXyjIwxo/maxresdefault.jpg)](https://youtu.be/3lBGXyjIwxo)

**[Watch the 30 vs 60 fps comparison on YouTube](https://youtu.be/3lBGXyjIwxo)**. Left is the mod,
right is the original. Watch at 1440p60.

## Features

- Covers all 105 pre-rendered cutscenes: the main story, side quests and the DLC videos. Tutorial clips are left alone.
- Game files are not modified. The mod reads separate MP4 files from a folder next to the exe.
  Steam's "Verify integrity" won't undo it, and removing the folder brings back the original videos.
- Raises the game's frame cap to 60 only while a converted video plays, then restores your
  setting. You can keep playing at 30 fps + frame generation and still get 60 fps cutscenes.
- Audio is untouched. It still comes from the original Bink video, so it stays in sync.
- Videos without a converted file play normally.

## Requirements

- Final Fantasy XVI, Steam version, on Windows.
- About 25 GB of free disk space for the videos.
- A PC that runs the game at 60 fps during cutscenes. The videos are decoded on the graphics card.

## Installation

You need two downloads: the **mod** (small) and the **video pack** (about 25 GB).

**1. Download the mod.** On the right side of this page, under **Releases**, click the latest
version and download `FF16Movie60-v1.0.zip`. Don't use the green "Code" button; that's the source
code, not the mod.

**2. Open the game folder.** In Steam, right-click **FINAL FANTASY XVI** → **Manage** →
**Browse local files**. A folder opens that contains `ffxvi.exe`.

**3. Copy the mod files in.** Open the zip and drag these three files into that folder:

```
FF16Movie60.asi
FF16Movie60.ini
dinput8.dll
```

If Windows asks whether to replace `dinput8.dll`, you already have it from another mod, such as
FFXVIFix. Choose **Skip**; yours works too.

**4. Add the videos.** Download all five parts of the video pack (about 25 GB in total):

| Part | Size |
|---|---|
| [Part 1 of 5](https://pub-52d97fae402f46df96daafc6b43f9385.r2.dev/FF16Movie60-videos-part1of5.zip) | 5.0 GB |
| [Part 2 of 5](https://pub-52d97fae402f46df96daafc6b43f9385.r2.dev/FF16Movie60-videos-part2of5.zip) | 4.9 GB |
| [Part 3 of 5](https://pub-52d97fae402f46df96daafc6b43f9385.r2.dev/FF16Movie60-videos-part3of5.zip) | 5.1 GB |
| [Part 4 of 5](https://pub-52d97fae402f46df96daafc6b43f9385.r2.dev/FF16Movie60-videos-part4of5.zip) | 5.2 GB |
| [Part 5 of 5](https://pub-52d97fae402f46df96daafc6b43f9385.r2.dev/FF16Movie60-videos-part5of5.zip) | 4.6 GB |

Each part is a normal zip that works on its own. If one download fails, download only that part
again. Extract every part into the game folder: right-click the zip → **Extract All…** → **Browse**,
pick the `FINAL FANTASY XVI` folder, then click **Extract**. Check the path before you click
Extract: Windows adds the zip's name at the end, so delete that part if it's there. The zips
already contain the `FF16Movie60` folder. Afterwards it should look like this:

```
FINAL FANTASY XVI\
├── ffxvi.exe
├── dinput8.dll
├── FF16Movie60.asi
├── FF16Movie60.ini
└── FF16Movie60\
    ├── 00000578.mp4
    ├── 00000578.h.mp4
    └── ... (210 files)
```

You can also make the videos yourself from your own copy of the game instead of downloading them.
See [Converting the videos yourself](#converting-the-videos-yourself).

**5. Play.** Start the game as usual. To check it works, watch a pre-rendered cutscene; the opening
battle of a New Game is one. Then open `FF16Movie60.log` in the game folder with Notepad. A line
with `PROXY ON` means the 60 fps video played. If there's no log file at all, the mod didn't load:
check that `dinput8.dll` is in the folder.

### Turning it off or uninstalling

- **Off:** open `FF16Movie60.ini` with Notepad, change `Enabled = 1` to `Enabled = 0`, save, and
  restart the game.
- **Uninstall:** delete `FF16Movie60.asi`, `FF16Movie60.ini`, `FF16Movie60.log` and the
  `FF16Movie60` folder. Only delete `dinput8.dll` if no other mod uses it.

The mod doesn't change any game files, so there's nothing else to undo.

### Using it with FFXVIFix

The two mods work side by side. FFXVIFix's `[Cutscene Frame Generation]` and cutscene framerate
options apply to real-time cutscenes, which this mod doesn't touch. Pre-rendered videos need the
game to draw at 60 fps or more. This mod raises the cap for that itself (`[FrameCap]` in the ini).

## Configuration

`FF16Movie60.ini`:

| Setting | Default | Meaning |
|---|---|---|
| `Enabled` | 1 | 0 turns the mod off |
| `DataFolder` | FF16Movie60 | Folder next to the exe holding the videos |
| `PrefetchFrames` | 16 | Frames decoded ahead |
| `PictureBuffers` | 4 | Picture buffers rotated per video. Fewer can cause tearing |
| `Log` | 1 | Writes `FF16Movie60.log` next to the exe |
| `RaiseDuringVideos` | 1 | Raise the frame cap while a converted video plays |
| `VideoFrameCap` | 60 | The cap used during videos. Higher values are not recommended, see Known issues |

Leave `Diagnostics` and `PresentHook` at 0. They are debugging switches that crash the game on
normal setups.

## Converting the videos yourself

This rebuilds the same video pack from your own install. It takes several hours. A full run was about
10 hours on an RTX 5060.

You need:
- an NVIDIA GPU (the encoder is NVENC);
- [FFmpeg](https://www.gyan.dev/ffmpeg/builds/) on PATH (`winget install Gyan.FFmpeg`);
- [rife-ncnn-vulkan](https://github.com/nihui/rife-ncnn-vulkan/releases) 20221029, extracted to
  `tools\rife\rife-ncnn-vulkan-20221029-windows`;
- [Zig](https://ziglang.org/) to build the tools (`winget install zig.zig`).

```powershell
.\build.ps1                 # builds the mod and the helper tools into tools\
.\src\convert_all.ps1       # converts every cutscene into <game>\FF16Movie60\
```

The script finds the game through Steam. If it can't, pass
`-GameDir 'D:\Games\FINAL FANTASY XVI'`. It can be stopped and started again: finished videos are
checked and skipped. Progress goes to `work\convert_all.log`. Don't play the game while it runs,
because it uses the whole GPU.

## Known issues

- There's a slight micro-stutter in the heaviest part of the opening battle (Phoenix vs Ifrit). The
  game itself drops a few video frames there. The original 30 fps video does the same.
- `VideoFrameCap` above 60 makes things worse. The video decoder falls behind.
- Videos are matched by their position inside the game's archives. If a game patch repacks the
  archives, the converted files stop matching and the original 30 fps videos play instead (nothing
  breaks).
- Only tested at 2560x1440. All the videos are 1440p.

## Tested on

Windows 11, RTX 5060 8 GB, Ryzen 7 5700X, 32 GB RAM, 2560x1440. Game version 1.03 (Steam build
17373708), FFXVIFix 0.8.5, Ultimate ASI Loader 8.2.0.

## How it works

`ffxvi.exe` delay-loads `bink2w64.dll`, and the mod replaces the game's 19 Bink imports with its own
wrappers. When the game opens a video, it's identified by its archive offset. If
`FF16Movie60\<OFFSET>.mp4` exists:

- the game gets a stand-in video handle that reports 60 fps and twice the frame count, and its movie
  loop paces itself by that;
- frames come from the MP4, decoded with Media Foundation on the GPU, into picture buffers the game
  uploads like normal Bink frames;
- the real Bink video keeps running with video decoding off, as the audio source;
- `<OFFSET>.h.mp4` carries Bink 2's extra HDR highlight plane, which the game also reads.

The interpolation runs on the raw YUV data from the game's own Bink decoder, and the MP4s keep that
data full range with no colour conversion. In-game colours therefore match the original videos.

| Path | What |
|---|---|
| `src/FF16Movie60.c` | The mod |
| `src/mfsource.c` | MP4 decoder (Media Foundation + D3D11) |
| `src/convert_all.ps1` | Converts every cutscene |
| `src/make_v60.ps1`, `src/make_i60.ps1` | Converts one video (decode, RIFE, encode) |
| `src/bk2dec.c`, `src/seq60.c` | Bink decoding through the game's DLL, frame sequencing |
| `src/harness.c` | Replays the game's movie loop outside the game, for testing |
| `src/BinkTrace.c`, `src/fbprobe.c`, `src/impdump.c`, `src/*.py` | Research tools used to work out the game's video code |
| `bk2_info.csv` | Index of the game's Bink videos (archive, offset, resolution, frames) |

## Credits

- [RIFE](https://github.com/hzwer/ECCV2022-RIFE) and
  [rife-ncnn-vulkan](https://github.com/nihui/rife-ncnn-vulkan) for frame interpolation.
- [FFmpeg](https://ffmpeg.org/) for encoding.
- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) by ThirteenAG for
  loading the mod. Version 8.2.0 (`dinput8.dll`) is included in the release zip under its MIT
  license.
- [FFXVIFix](https://codeberg.org/Lyall/FFXVIFix) by Lyall. The game's frame-limit function is
  located with the same byte pattern FFXVIFix uses.
- tenshiken's [60 fps Pre-Rendered cutscenes](https://www.nexusmods.com/finalfantasy16/mods/84),
  an earlier take on the same idea that replaces the game's archives instead.

## License

The code is MIT licensed, see [LICENSE](LICENSE). Final Fantasy XVI and its videos belong to Square
Enix. No game files are included in this repository.

## Support

If this mod made the cutscenes nicer for you, you can buy me a coffee on
[Ko-fi](https://ko-fi.com/azelharts).
