# gamedir.ps1 - find the FINAL FANTASY XVI install folder (dot-sourced by the other scripts).
# Order: the -GameDir parameter, then the FF16_DIR environment variable, then every Steam library.
function Find-GameDir([string] $GameDir) {
    if ($GameDir) { $candidates = @($GameDir) }
    elseif ($env:FF16_DIR) { $candidates = @($env:FF16_DIR) }
    else {
        $candidates = @()
        $steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
        if ($steam) {
            $libs = @($steam)
            $vdf = Join-Path $steam 'steamapps\libraryfolders.vdf'
            if (Test-Path $vdf) {
                $libs += Select-String -Path $vdf -Pattern '"path"\s+"([^"]+)"' |
                    ForEach-Object { $_.Matches[0].Groups[1].Value -replace '\\\\', '\' }
            }
            # plain string join: Join-Path fails on libraries whose drive is not connected
            $candidates = $libs | ForEach-Object { $_.TrimEnd('\', '/') + '\steamapps\common\FINAL FANTASY XVI' }
        }
    }
    foreach ($c in $candidates) {
        if (Test-Path -LiteralPath ($c.TrimEnd('\', '/') + '\ffxvi.exe') -ErrorAction SilentlyContinue) { return (Resolve-Path -LiteralPath $c).Path }
    }
    throw "FINAL FANTASY XVI not found. Pass -GameDir 'X:\path\to\FINAL FANTASY XVI' or set FF16_DIR."
}
