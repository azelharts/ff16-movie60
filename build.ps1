# Builds everything into tools\ with Zig (winget install zig.zig).
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$env:Path = [Environment]::GetEnvironmentVariable('Path','User') + ';' + [Environment]::GetEnvironmentVariable('Path','Machine')
$out = "$root\tools"; New-Item -ItemType Directory -Force $out | Out-Null
$warn = '-Wall -Wno-unused-function -Wno-misleading-indentation -Wno-unused-variable -Wno-unused-but-set-variable'.Split(' ')
Push-Location "$root\src"
try {
    $mf = '-lmfplat -lmfreadwrite -lmfuuid -ld3d11 -ldxguid -lole32'.Split(' ')
    zig cc -target x86_64-windows-gnu -shared -O2 -s @warn -o "$out\FF16Movie60.asi" FF16Movie60.c @mf
    zig cc -target x86_64-windows-gnu -shared -O2 -s @warn -o "$out\BinkTrace.asi" BinkTrace.c
    zig cc -target x86_64-windows-gnu -O2 @warn -o "$out\bk2dec.exe" bk2dec.c
    zig cc -target x86_64-windows-gnu -O2 @warn -o "$out\harness.exe" harness.c @mf
    zig cc -target x86_64-windows-gnu -O2 @warn -o "$out\fbprobe.exe" fbprobe.c
    zig cc -target x86_64-windows-gnu -O1 @warn -o "$out\impdump.exe" impdump.c
    zig cc -target x86_64-windows-gnu -O2 @warn -o "$out\seq60.exe" seq60.c
} finally { Pop-Location }
Remove-Item "$out\*.lib" -ErrorAction SilentlyContinue
"built into $out"
