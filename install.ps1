# Install vise-skate into your VISE folder: the folder holding vise_core.dll (VISE must already be installed there),
# as chosen in the setup wizard (VisePath in setup.config.ps1). It works for any runtime that loads VISE.
#   .\install.ps1                 copy every built / generated file newer than the installed copy
#   .\install.ps1 -All            copy even files that are not newer
#   .\install.ps1 -VisePath <dir> install into this VISE folder for this run (instead of the configured one)
#   .\install.ps1 -WhatIf         print what would be copied (source -> target) and change nothing
#   .\install.ps1 -Config <file>  another configuration file (default setup.config.ps1)
#   .\install.ps1 -Stance Goofy   skate stance (default: Stance of the configuration, Regular): presentation_flags bit 3
# The script never closes or starts the game. While the game runs (vise_core.dll in use) it installs only a lone
# changed vise-skate.asi (VISE hot-reloads it when enable_plugin_watch = true in vise.ini); anything else (runtime,
# data, ini) is refused with a message: close the game and run it again.
# Installs (paths under the VISE folder):
#   plugins\vise-skate.asi                                 build\Release (setup.ps1 step 4)
#   plugins\vise-skate.ini                                 your installed ini is kept: only data_root / audio_cache
#                                                          (SkateDataDir) and the stance bit are set in it; a first
#                                                          install copies the repo's ini
#   plugins\skate\SkateVRuntime.dll                        runtime\target\release (setup.ps1 step 2, cargo)
#   mods\stream\vise_skate\mint_skateboards_dsp_01a.zdr    generated\ (vise-vfs loose file: the board model)
#   plugins\skate\data\skate_previews.bin, ramp_models.bin, park_rails.bin   generated\data (setup.ps1 step 3; the
#                                                          plugin reads them at startup, ini data_dir; 2026-12-09)
#   plugins\skate\worldcache\..., rails\prebake\..., cache\bounds\...   generated\world (only with setup.ps1 -WorldData)
# Replaced files are backed up to <BackupDir>\vise-bin-<time>\; the last session's logs to <BackupDir>\logs\<time>\.
# In a release folder (bin\ holds the prebuilt vise-skate.asi + SkateVRuntime.dll) those are installed instead of the
# build outputs.
param([switch]$All, [switch]$WhatIf, [string]$VisePath = '', [string]$Config = '', [ValidateSet('', 'Regular', 'Goofy')][string]$Stance = '')
$ErrorActionPreference = 'Stop'
$Repo = $PSScriptRoot
. (Join-Path $Repo 'tools\skate-config.ps1')
$C = Get-SkateConfig $Repo $Config
$bin = if ($VisePath) { $VisePath } else { $C.VisePath }
$gen = $C.GeneratedDir
if (-not $bin) { throw 'No VISE folder set: choose it in the setup wizard (VisePath in setup.config.ps1) or pass -VisePath <the folder holding vise_core.dll>' }
if (-not (Test-Path (Join-Path $bin 'vise_core.dll'))) { throw "vise_core.dll not in '$bin': that is not a VISE folder (install VISE there first, or choose the folder holding vise_core.dll)" }
if (-not (Test-Path (Join-Path $bin 'plugins'))) { throw "'$bin' has no plugins\ folder: install VISE there first" }

# The ini: your installed one (the repo's on a first install), with data_root / audio_cache pointed at SkateDataDir
# and the stance in presentation_flags bit 3; written to generated\ only when it changes.
$iniDst = "$bin\plugins\vise-skate.ini"
$text = [IO.File]::ReadAllText($(if (Test-Path $iniDst) { $iniDst } else { "$Repo\vise-skate.ini" }))
if (-not $Stance) { $Stance = if ($C.Stance) { $C.Stance } else { 'Regular' } }
if ($C.SkateDataDir) {
    $text = $text -replace '(?m)^data_root=.*$', "data_root=$(Join-Path $C.SkateDataDir 'assets')"
    $text = $text -replace '(?m)^audio_cache=.*$', "audio_cache=$(Join-Path $C.SkateDataDir 'audio')"
}
if ($text -match '(?m)^presentation_flags=(\d+)') {
    $pf = [int]$Matches[1]; $pf = if ($Stance -eq 'Goofy') { $pf -bor 8 } else { $pf -band (-bnot 8) }
    $text = $text -replace '(?m)^presentation_flags=\d+', "presentation_flags=$pf"
}
$ini = "$gen\vise-skate.ini"
New-Item -ItemType Directory -Force $gen | Out-Null
if (-not (Test-Path $ini) -or [IO.File]::ReadAllText($ini) -ne $text) { [IO.File]::WriteAllText($ini, $text) }
if (-not $C.SkateDataDir -and $text -match '(?m)^data_root=\s*$') { Write-Warning 'SkateDataDir not set: the installed ini has an empty data_root (layer mode, no Skate simulation)' }

# "<file>|<folder under the VISE folder>"; a release folder's bin\ holds the prebuilt plugin and runtime.
$asi = if (Test-Path "$Repo\bin\vise-skate.asi") { "$Repo\bin\vise-skate.asi" } else { "$Repo\build\Release\vise-skate.asi" }
$dll = if (Test-Path "$Repo\bin\SkateVRuntime.dll") { "$Repo\bin\SkateVRuntime.dll" } else { "$Repo\runtime\target\release\SkateVRuntime.dll" }
$entries = @(
    "$asi|plugins",
    "$dll|plugins\skate",
    "$Repo\teleports.txt|plugins\skate",  # 2026-12-10: built-in teleports (saved ones: teleports_user.txt, never overwritten)
    "$gen\mods\stream\vise_skate\mint_skateboards_dsp_01a.zdr|mods\stream\vise_skate",
    # 2026-12-09 runtime-data: the plugin's game-derived tables (card thumbnails, ramp models, park rails)
    "$gen\data\skate_previews.bin|plugins\skate\data",
    "$gen\data\ramp_models.bin|plugins\skate\data",
    "$gen\data\park_rails.bin|plugins\skate\data"
)
# Optional whole-map data (setup.ps1 -WorldData): folder trees copied as they are.
$trees = @(
    @{ Src = "$gen\world\worldcache"; Dst = 'plugins\skate\worldcache' },
    @{ Src = "$gen\world\rails_prebake"; Dst = 'plugins\skate\rails\prebake' },
    @{ Src = "$gen\world\bounds"; Dst = 'plugins\skate\cache\bounds' }
)
foreach ($t in $trees) {
    if (-not (Test-Path $t.Src)) { continue }
    $root = (Resolve-Path $t.Src).Path
    $entries += @(Get-ChildItem $root -Recurse -File | Where-Object { $_.Extension -notin '.log' } | ForEach-Object {
        $rel = Split-Path ($_.FullName.Substring($root.Length + 1))
        "$($_.FullName)|$(if ($rel) { Join-Path $t.Dst $rel } else { $t.Dst })"
    })
}

# What would be installed. The ini goes in when its text differs from the installed one (not by file time).
$todo = @()
if (-not (Test-Path $iniDst) -or [IO.File]::ReadAllText($iniDst) -ne $text) { $todo += [pscustomobject]@{ Src = $ini; Dst = $iniDst } }
foreach ($entry in $entries) {
    $src, $sub = $entry -split '\|', 2
    if (-not (Test-Path $src)) { Write-Host "skip (not built)  $src"; continue }
    $dst = Join-Path (Join-Path $bin $sub) (Split-Path $src -Leaf)
    if ((Test-Path $dst) -and -not $All -and (Get-Item $src).LastWriteTime -le (Get-Item $dst).LastWriteTime) { continue }
    $todo += [pscustomobject]@{ Src = $src; Dst = $dst }
}
if (-not $todo) { Write-Host "Nothing newer to install into $bin."; return }

# A running game keeps vise_core.dll loaded, so it cannot be opened for writing (works for any runtime).
$running = $false
try { ([IO.File]::Open("$bin\vise_core.dll", 'Open', 'ReadWrite', 'None')).Dispose() } catch { $running = $true }
if ($running) {
    $needRestart = @($todo | Where-Object { (Split-Path $_.Dst -Leaf) -ne 'vise-skate.asi' })
    if ($needRestart) {
        throw "The game is running (vise_core.dll in $bin is in use). These files are only read at game start, so nothing was installed:`n  $(($needRestart.Dst | Select-Object -First 12) -join "`n  ")`nClose the game, then run the install again."
    }
    Write-Host 'The game is running: installing the plugin alone (VISE hot-reloads it when enable_plugin_watch = true in vise.ini).'
}

if ($WhatIf) {
    Write-Host "Would install into ${bin}:"
    $todo | ForEach-Object { Write-Host "  $($_.Src) -> $($_.Dst)" }
    return
}

# Keep the last session's logs: a game start rewrites vise.log and the skate runtime logs.
$logs = @("$bin\vise.log", "$bin\plugins\skate\skatev-runtime.log", "$bin\plugins\skate\SkateVRuntime-crash.log") | Where-Object { Test-Path $_ }
if ($logs -and -not $running) {
    $dir = Join-Path $C.BackupDir "logs\$(Get-Date -Format yyyyMMdd-HHmmss)"
    New-Item -ItemType Directory -Force $dir | Out-Null
    foreach ($l in $logs) { Copy-Item $l $dir }
    Write-Host "Logs of the last session saved: $dir"
}

$backup = Join-Path $C.BackupDir "vise-bin-$(Get-Date -Format yyyyMMdd-HHmmss)"
$i = 0
foreach ($t in $todo) {
    # Big generated trees (world data) are not backed up: setup.ps1 rebuilds them.
    if ((Test-Path $t.Dst) -and $t.Dst -notmatch '\\plugins\\skate\\(worldcache|rails\\prebake|cache\\bounds)\\') {
        New-Item -ItemType Directory -Force $backup | Out-Null; Copy-Item $t.Dst $backup
    }
    New-Item -ItemType Directory -Force (Split-Path $t.Dst) | Out-Null
    Copy-Item $t.Src $t.Dst -Force
    $i++
}
# 2026-12-10: 0.10.0-exp put the board on mint_counter_deli_04a.zdr (reverted: that counter is placed in the world)
$old = "$bin\mods\stream\vise_skate\mint_counter_deli_04a.zdr"
if ((Test-Path $old) -and -not $running) {
    New-Item -ItemType Directory -Force $backup | Out-Null; Move-Item $old $backup -Force
    Write-Host "Removed the deli-counter board override (moved to $backup): $old"
}
$shownTodo = @($todo | Where-Object { $_.Dst -notmatch '\\plugins\\skate\\(worldcache|rails\\prebake|cache\\bounds)\\' })
if ($shownTodo) {
    Get-Item ($shownTodo.Dst) | Format-Table @{n='Installed'; e={$_.Name}}, @{n='Time'; e={$_.LastWriteTime.ToString('HH:mm:ss')}}, Length -AutoSize | Out-String  # a string: setup.ps1 re-formats each output object, which breaks Format-Table's objects
}
if ($i -gt $shownTodo.Count) { Write-Host "+ $($i - $shownTodo.Count) world data files" }
if (Test-Path $backup) { Write-Host "Previous copies: $backup" }
Write-Host "Installed into $bin"
