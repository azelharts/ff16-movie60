# make_v60.ps1 - build the 60 fps video files the mod plays for one Bink video.
#   <OFFSET>.mp4    all 2N-1 frames (real + RIFE in-between), H.264, untouched full-range Bink YUV
#   <OFFSET>.h.mp4  the matching HDR highlight ("H") plane per frame, stored in the luma channel
# Needs: tools\bk2dec.exe, tools\seq60.exe, FFmpeg (h264_nvenc), and an in-between file from
# make_i60.ps1 (made here automatically if -InBetween is not given).
param(
    [Parameter(Mandatory)] [string] $Bk2,
    [Parameter(Mandatory)] [string] $OutBase,          # e.g. ...\FF16Movie60\9A3B2A7D  (no extension)
    [string] $InBetween,
    [int] $Width = 2560, [int] $Height = 1440,
    [int] $Quality = 16,                               # NVENC constant-quality value (lower = better)
    [string] $GameDir                                  # default: found automatically (gamedir.ps1)
)
$ErrorActionPreference = 'Stop'
$proj = Split-Path $PSScriptRoot -Parent
$env:Path = [Environment]::GetEnvironmentVariable('Path','User') + ';' + [Environment]::GetEnvironmentVariable('Path','Machine')
. "$PSScriptRoot\gamedir.ps1"
$GameDir = Find-GameDir $GameDir
$dll = Join-Path $GameDir 'bink2w64.dll'
$size = "${Width}x${Height}"
$sw = [Diagnostics.Stopwatch]::StartNew()

$tempMid = $null
if (-not $InBetween) {
    $tempMid = "$proj\work\$([IO.Path]::GetFileNameWithoutExtension($Bk2)).mid.yuv"
    & "$PSScriptRoot\make_i60.ps1" -Bk2 $Bk2 -OutFile $tempMid -Width $Width -Height $Height -GameDir $GameDir
    $InBetween = $tempMid
}
New-Item -ItemType Directory -Force (Split-Path $OutBase) | Out-Null
$enc = "-c:v h264_nvenc -preset p7 -tune hq -rc vbr -cq $Quality -b:v 0 -maxrate 120M -bufsize 240M -profile:v high -g 60 -bf 2 -pix_fmt yuv420p -color_range pc -movflags +faststart"

# picture
cmd /c "`"$proj\tools\bk2dec.exe`" `"$dll`" `"$Bk2`" 1 0 2>NUL | `"$proj\tools\seq60.exe`" main $Width $Height `"$InBetween`" | ffmpeg -hide_banner -loglevel error -y -f rawvideo -pix_fmt yuv420p -s $size -r 60 -color_range pc -i - $enc `"$OutBase.mp4`""
if ($LASTEXITCODE -ne 0) { throw "picture encode failed" }
# highlights (gray -> luma; chroma is a constant 128)
$env:BK2PLANE = 'h'
try {
    cmd /c "`"$proj\tools\bk2dec.exe`" `"$dll`" `"$Bk2`" 1 0 2>NUL | `"$proj\tools\seq60.exe`" hplane $Width $Height | ffmpeg -hide_banner -loglevel error -y -f rawvideo -pix_fmt gray -s $size -r 60 -color_range pc -i - -vf format=yuv420p $enc `"$OutBase.h.mp4`""
    if ($LASTEXITCODE -ne 0) { throw "highlight encode failed" }
} finally { Remove-Item Env:BK2PLANE }

if ($tempMid) { Remove-Item $tempMid }
$mb = ((Get-Item "$OutBase.mp4").Length + (Get-Item "$OutBase.h.mp4").Length) / 1MB
"wrote $OutBase.mp4 + .h.mp4 ({0:N0} MB) in {1:N0}s" -f $mb, $sw.Elapsed.TotalSeconds
