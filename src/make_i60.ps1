# make_i60.ps1 - build the in-between frame file for one Bink video.
# Output: raw yuv420p frames (full range, untouched Bink YUV), one per gap between original frames:
#   frame k (1..N-1) = RIFE frame halfway between original frames k and k+1.
# The file is named by the video's archive offset, which is how the in-game mod recognises it.
param(
    [Parameter(Mandatory)] [string] $Bk2,
    [Parameter(Mandatory)] [string] $OutFile,
    [int] $Width = 2560, [int] $Height = 1440,
    [string] $GameDir                                  # default: found automatically (gamedir.ps1)
)
$ErrorActionPreference = 'Stop'
$proj = Split-Path $PSScriptRoot -Parent
$env:Path = [Environment]::GetEnvironmentVariable('Path','User') + ';' + [Environment]::GetEnvironmentVariable('Path','Machine')
. "$PSScriptRoot\gamedir.ps1"
$dll  = Join-Path (Find-GameDir $GameDir) 'bink2w64.dll'
$rife = "$proj\tools\rife\rife-ncnn-vulkan-20221029-windows"
$work = "$proj\work\$([IO.Path]::GetFileNameWithoutExtension($Bk2))"
$in = "$work\in"; $out = "$work\out"
Remove-Item $work -Recurse -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $in, $out | Out-Null
$size = "${Width}x${Height}"

$sw = [Diagnostics.Stopwatch]::StartNew()
# 1. decode -> chroma-upsampled YUV packed into gbrp PNGs (no colour conversion)
cmd /c "`"$proj\tools\bk2dec.exe`" `"$dll`" `"$Bk2`" 1 0 2>NUL | ffmpeg -hide_banner -loglevel error -f rawvideo -pix_fmt yuv420p -s $size -i - -vf scale=flags=bicubic+accurate_rnd+full_chroma_int -pix_fmt yuv444p -f rawvideo - | ffmpeg -hide_banner -loglevel error -f rawvideo -pix_fmt gbrp -s $size -i - `"$in\%08d.png`""
$n = (Get-ChildItem $in).Count
"decoded $n frames ($([int]$sw.Elapsed.TotalSeconds)s)"

# 2. RIFE x2: out[2k-1] = original k, out[2k] = between k and k+1
# (run through cmd: RIFE prints status to stderr, which PowerShell 5.1 would treat as an error)
cmd /c "`"$rife\rife-ncnn-vulkan.exe`" -i `"$in`" -o `"$out`" -m `"$rife\rife-v4.6`" -g 0 -j 2:2:2 >NUL 2>NUL"
if ($LASTEXITCODE -ne 0) { throw "RIFE failed ($LASTEXITCODE)" }
"rife done: $((Get-ChildItem $out).Count) frames ($([int]$sw.Elapsed.TotalSeconds)s)"

# 3. keep only the in-between frames (out[2], out[4], ... out[2N-2]) and unpack back to yuv420p
$count = $n - 1
New-Item -ItemType Directory -Force (Split-Path $OutFile) | Out-Null
cmd /c "ffmpeg -hide_banner -loglevel error -framerate 60 -i `"$out\%08d.png`" -vf `"select='mod(n\,2)'`" -fps_mode passthrough -frames:v $count -pix_fmt gbrp -f rawvideo - | ffmpeg -hide_banner -loglevel error -y -f rawvideo -pix_fmt yuv444p -s $size -i - -vf scale=flags=bicubic+accurate_rnd -pix_fmt yuv420p -f rawvideo `"$OutFile`""
$frameBytes = $Width * $Height * 3 / 2
$got = (Get-Item $OutFile).Length / $frameBytes
"wrote $got in-between frames (expected $count) to $OutFile ($([int]$sw.Elapsed.TotalSeconds)s)"
if ($got -ne $count) { throw "frame count mismatch" }
Remove-Item $work -Recurse
