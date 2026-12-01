# Builds the player download: dist\FF16Movie60-v<Version>.zip
#   .\package.ps1 -Version 1.0
# Bundles Ultimate ASI Loader 8.2.0 x64 (dinput8.dll, MIT), the version the mod is tested with.
param([Parameter(Mandatory)] [string] $Version)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
& "$root\build.ps1" | Out-Null

$stage = "$root\dist\stage"
Remove-Item $stage -Recurse -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $stage | Out-Null

$loader = "$root\dist\asiloader"
if (-not (Test-Path "$loader\dinput8.dll")) {
    New-Item -ItemType Directory -Force $loader | Out-Null
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $base = 'https://github.com/ThirteenAG/Ultimate-ASI-Loader'
    Invoke-WebRequest "$base/releases/download/v8.2.0/Ultimate-ASI-Loader_x64.zip" -OutFile "$loader\loader.zip" -UseBasicParsing
    Expand-Archive "$loader\loader.zip" $loader -Force
    Invoke-WebRequest 'https://raw.githubusercontent.com/ThirteenAG/Ultimate-ASI-Loader/v8.2.0/license' -OutFile "$loader\license.txt" -UseBasicParsing
}

Copy-Item "$root\tools\FF16Movie60.asi", "$root\tools\FF16Movie60.ini", "$root\tools\How to install.txt" $stage
Copy-Item "$loader\dinput8.dll" $stage
Copy-Item "$loader\license.txt" "$stage\dinput8 (Ultimate ASI Loader) license.txt"
Copy-Item "$root\LICENSE" "$stage\FF16Movie60 license.txt"

$zip = "$root\dist\FF16Movie60-v$Version.zip"
Remove-Item $zip -ErrorAction SilentlyContinue
Compress-Archive "$stage\*" $zip
Remove-Item $stage -Recurse
"packaged $zip"
