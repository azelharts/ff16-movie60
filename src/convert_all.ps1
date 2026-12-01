# convert_all.ps1 - convert every pre-rendered cutscene (not tutorial clips) to the 60 fps format.
# Resumable: videos whose finished files are already in the game folder (and have the right frame
# count) are skipped, and results are only moved into the game folder once complete.
#   .\src\convert_all.ps1                 # everything left
#   .\src\convert_all.ps1 -Limit 1        # just the next one (test)
#   .\src\convert_all.ps1 -GameDir 'D:\Games\FINAL FANTASY XVI'   # if the game isn't found
param([int] $Limit = 0, [string] $Only = '', [string] $GameDir)
$ErrorActionPreference = 'Stop'
$proj = Split-Path $PSScriptRoot -Parent
. "$PSScriptRoot\gamedir.ps1"
$game = Find-GameDir $GameDir
$dest = "$game\FF16Movie60"
$work = "$proj\work\batch"
$log  = "$proj\work\convert_all.log"
$env:Path = [Environment]::GetEnvironmentVariable('Path','User') + ';' + [Environment]::GetEnvironmentVariable('Path','Machine')
New-Item -ItemType Directory -Force $work, $dest | Out-Null

function Log($m) { $line = "{0:yyyy-MM-dd HH:mm:ss} {1}" -f (Get-Date), $m; Add-Content -Path $log -Value $line; $line }
function Frames($f) { [int](ffprobe -v error -select_streams v:0 -count_packets -show_entries stream=nb_read_packets -of csv=p=0 $f) }

$videos = Import-Csv "$proj\bk2_info.csv" | Where-Object { $_.Path -notmatch '/(howto|action)/' -and $_.Path -match $Only }
$todo = @(); $skipped = 0
foreach ($v in $videos) {
    $hex = '{0:X8}' -f [int64]$v.Off
    $want = 2 * [int]$v.Frames - 1
    if ((Test-Path "$dest\$hex.mp4") -and (Test-Path "$dest\$hex.h.mp4") -and (Frames "$dest\$hex.mp4") -eq $want) { $skipped++; continue }
    $todo += $v
}
if ($Limit -gt 0) { $todo = @($todo | Select-Object -First $Limit) }
Log "start: $($todo.Count) to convert, $skipped already done"

$i = 0; $ok = 0; $failed = @(); $sw = [Diagnostics.Stopwatch]::StartNew(); $doneFrames = 0
$totalFrames = ($todo | ForEach-Object { [int]$_.Frames } | Measure-Object -Sum).Sum
foreach ($v in $todo) {
    $i++
    $hex = '{0:X8}' -f [int64]$v.Off
    $name = [IO.Path]::GetFileNameWithoutExtension($v.Path)
    $bk2 = "$work\$hex.bk2"
    try {
        # extract the video from its archive; Bink 2 header: u32 at +4 = file size - 8
        $src = [IO.File]::OpenRead("$game\data\$($v.Pac).pac")
        try {
            $src.Position = [int64]$v.Off
            $hdr = New-Object byte[] 8; [void]$src.Read($hdr, 0, 8)
            if ([Text.Encoding]::ASCII.GetString($hdr, 0, 3) -ne 'KB2') { throw "no Bink 2 header at offset" }
            $size = [int64][BitConverter]::ToUInt32($hdr, 4) + 8
            $src.Position = [int64]$v.Off
            $dst = [IO.File]::Create($bk2); $buf = New-Object byte[] 4MB; $left = $size
            while ($left -gt 0) { $n = $src.Read($buf, 0, [math]::Min($buf.Length, $left)); if ($n -le 0) { throw "short read" }; $dst.Write($buf, 0, $n); $left -= $n }
            $dst.Close()
        } finally { $src.Close() }

        $t = [Diagnostics.Stopwatch]::StartNew()
        & "$PSScriptRoot\make_v60.ps1" -Bk2 $bk2 -OutBase "$work\$hex" -Width ([int]$v.W) -Height ([int]$v.H) -Quality 20 -GameDir $game | Out-Null
        $want = 2 * [int]$v.Frames - 1
        $got = Frames "$work\$hex.mp4"; $gotH = Frames "$work\$hex.h.mp4"
        if ($got -ne $want -or $gotH -ne $want) { throw "frame count $got/$gotH, expected $want" }
        Move-Item "$work\$hex.mp4", "$work\$hex.h.mp4" $dest -Force
        $ok++
        $doneFrames += [int]$v.Frames
        $mb = ((Get-Item "$dest\$hex.mp4").Length + (Get-Item "$dest\$hex.h.mp4").Length) / 1MB
        $eta = if ($doneFrames) { [TimeSpan]::FromSeconds($sw.Elapsed.TotalSeconds / $doneFrames * ($totalFrames - $doneFrames)) } else { 0 }
        Log ("[{0}/{1}] OK  {2} ({3}) {4} frames, {5:N0} MB, {6:N0}s  - ETA {7:hh\:mm}" -f $i, $todo.Count, $name, $hex, $v.Frames, $mb, $t.Elapsed.TotalSeconds, $eta)
    } catch {
        $failed += $name
        Log ("[{0}/{1}] FAILED {2} ({3}): {4}" -f $i, $todo.Count, $name, $hex, $_.Exception.Message)
    } finally {
        Remove-Item $bk2, "$work\$hex.mp4", "$work\$hex.h.mp4" -ErrorAction SilentlyContinue
    }
}
Log ("done: {0} converted, {1} failed, {2:N1} h" -f $ok, $failed.Count, $sw.Elapsed.TotalHours)
if ($failed) { Log ("failed: " + ($failed -join ', ')) }
