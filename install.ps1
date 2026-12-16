# Install vise-skate into your VISE folder: the folder holding vise_core.dll (VISE must already be installed there),
# as chosen in the setup wizard (VisePath in setup.config.ps1). It works for any runtime that loads VISE.
#   .\install.ps1                 copy every built / generated file whose content (SHA-256) differs from the installed
#                                 copy; an identical file is skipped whatever its file time
#   .\install.ps1 -All            same, and reset the ini to the repo's (new keys and defaults; your old ini goes to
#                                 the backup and the changed keys are listed)
#   .\install.ps1 -VisePath <dir> install into this VISE folder for this run (instead of the configured one)
#   .\install.ps1 -WhatIf         print what would be copied (source -> target) and change nothing (also while the
#                                 game runs)
#   .\install.ps1 -Config <file>  another configuration file (default setup.config.ps1)
#   .\install.ps1 -Stance Goofy   skate stance (default: Stance of the configuration, Regular): presentation_flags bit 3
# The script never closes or starts the game. While the game runs (vise_core.dll in use) it installs only a lone
# changed vise-skate.asi (VISE hot-reloads it when enable_plugin_watch = true in vise.ini); anything else (runtime,
# data, ini) is refused with a message: close the game and run it again.
# Installs (paths under the VISE folder):
#   plugins\vise-skate.asi                                 build\Release (setup.ps1 step 4)
#   plugins\vise-skate.ini                                 your installed ini is kept: only data_root / audio_cache
#                                                          (SkateDataDir), game_dir (GameDir) and the stance bit are
#                                                          set in it; a first install, -All, or deleting the installed
#                                                          ini takes the repo's (with those set)
#   plugins\skate\SkateVRuntime.dll                        runtime\target\release (setup.ps1 step 2, cargo)
#   mods\stream\vise_skate\mint_skateboards_dsp_01a.zdr    generated\ (vise-vfs loose file: the board model)
#   mods\stream\vise_skate\ss24\*.zdr                   generated\ (2026-12-14: the ss_24 park pieces over their donor props)
#   plugins\skate\data\skate_previews.bin, ramp_models.bin, park_rails.bin   generated\data (setup.ps1 step 3; the
#                                                          plugin reads them at startup, ini data_dir; 2026-12-09)
#   plugins\skate\cache\props.svpm                      generated\data (the prop bake, setup.ps1 -WorldData), only
#                                                          when it is the version the installed generator writes
#   plugins\skate\bake\vise-skate-gen.exe, names.txt     the generator (bin\ in a release, else tools\vise-skate-gen\
#                                                          target\release) and generated\work\names.txt: the runtime
#                                                          bakes props.svpm itself at game start when it is missing or
#                                                          stale; the ini's game_dir is set to GameDir (the folder the
#                                                          bake reads); every install deletes cache\props.bake.err (a
#                                                          failed bake's memo)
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
$bin = (Resolve-Path -LiteralPath $bin).Path.TrimEnd('\')

# The ini: your installed one (the repo's on a first install or with -All), with data_root / audio_cache pointed at
# SkateDataDir, game_dir at GameDir and the stance in presentation_flags bit 3; written to generated\ only when it
# changes.
$iniDst = "$bin\plugins\vise-skate.ini"
$text = [IO.File]::ReadAllText($(if ((Test-Path $iniDst) -and -not $All) { $iniDst } else { "$Repo\vise-skate.ini" }))
if (-not $Stance) { $Stance = if ($C.Stance) { $C.Stance } else { 'Regular' } }
# the game folder the runtime's prop bake reads (VISE does not expose it)
if ($C.GameDir) {
    if ($text -match '(?m)^game_dir=') { $text = $text -replace '(?m)^game_dir=.*$', "game_dir=$($C.GameDir)" }
    else { $text = $text.TrimEnd() + "`r`ngame_dir=$($C.GameDir)`r`n" }
}
if ($C.SkateDataDir) {
    $text = $text -replace '(?m)^data_root=.*$', "data_root=$(Join-Path $C.SkateDataDir 'assets')"
    $text = $text -replace '(?m)^audio_cache=.*$', "audio_cache=$(Join-Path $C.SkateDataDir 'audio')"
}
if ($text -match '(?m)^presentation_flags=(\d+)') {
    $pf = [int]$Matches[1]; $pf = if ($Stance -eq 'Goofy') { $pf -bor 8 } else { $pf -band (-bnot 8) }
    $text = $text -replace '(?m)^presentation_flags=\d+', "presentation_flags=$pf"
}
else { Write-Warning "no presentation_flags line in the ini: stance '$Stance' not applied (install -All to take the repo's ini)" }
$ini = "$gen\vise-skate.ini"
New-Item -ItemType Directory -Force $gen | Out-Null
if (-not (Test-Path $ini) -or [IO.File]::ReadAllText($ini) -ne $text) { [IO.File]::WriteAllText($ini, $text) }
if (-not $C.SkateDataDir -and $text -match '(?m)^data_root=\s*$') { Write-Warning 'SkateDataDir not set: the installed ini has an empty data_root (layer mode, no Skate simulation)' }

# "<file>|<folder under the VISE folder>"; a release folder's bin\ holds the prebuilt plugin and runtime.
$asi = if (Test-Path "$Repo\bin\vise-skate.asi") { "$Repo\bin\vise-skate.asi" } else { "$Repo\build\Release\vise-skate.asi" }
$dll = if (Test-Path "$Repo\bin\SkateVRuntime.dll") { "$Repo\bin\SkateVRuntime.dll" } else { "$Repo\runtime\target\release\SkateVRuntime.dll" }
$genExe = if (Test-Path "$Repo\bin\vise-skate-gen.exe") { "$Repo\bin\vise-skate-gen.exe" } else { "$Repo\tools\vise-skate-gen\target\release\vise-skate-gen.exe" }
$entries = @(
    "$asi|plugins",
    "$dll|plugins\skate",
    "$Repo\teleports.txt|plugins\skate",  # built-in teleports (saved ones: teleports_user.txt, never overwritten)
    "$gen\mods\stream\vise_skate\mint_skateboards_dsp_01a.zdr|mods\stream\vise_skate",
    # the plugin's game-derived tables (card thumbnails, ramp models, park rails)
    "$gen\data\skate_previews.bin|plugins\skate\data",
    "$gen\data\ramp_models.bin|plugins\skate\data",
    "$gen\data\park_rails.bin|plugins\skate\data",
    # the runtime's own prop bake (prop_bake_job.rs): the generator and the names list it reads the game's archives
    # with (no placement index: the bake takes every props-folder model)
    "$genExe|plugins\skate\bake",
    "$gen\work\names.txt|plugins\skate\bake"
)
# The Setup prop bake (setup.ps1 step prop-bake, -WorldData), only when it is the version the installed generator
# writes: an older one would replace a bake the runtime already made, and the runtime would only bake again.
$setupBake = "$gen\data\props.svpm"
if ((Test-Path $setupBake) -and (Test-Path $genExe)) {
    $want = "$(& $genExe --version-number)".Trim()
    $have = Get-PropBakeVersion $setupBake
    if ("$have" -eq $want) { $entries += "$setupBake|plugins\skate\cache" }
    else { Write-Host "skip (stale: format / generator $have, vise-skate-gen writes $want; the runtime bakes it at game start)  $setupBake" }
}
# Optional whole-map data (setup.ps1 -WorldData): folder trees copied as they are.
$trees = @(
    @{ Src = "$gen\world\worldcache"; Dst = 'plugins\skate\worldcache' },
    @{ Src = "$gen\world\rails_prebake"; Dst = 'plugins\skate\rails\prebake' },
    @{ Src = "$gen\world\bounds"; Dst = 'plugins\skate\cache\bounds' },
    # 2026-12-14: the ss_24 park pieces' drawables over their donor props (vise-skate-gen ramp-models; read at start)
    @{ Src = "$gen\mods\stream\vise_skate\ss24"; Dst = 'mods\stream\vise_skate\ss24' }
)
foreach ($t in $trees) {
    if (-not (Test-Path $t.Src)) { continue }
    $root = (Resolve-Path $t.Src).Path
    $entries += @(Get-ChildItem $root -Recurse -File | Where-Object { $_.Extension -notin '.log' } | ForEach-Object {
        $rel = Split-Path ($_.FullName.Substring($root.Length + 1))
        "$($_.FullName)|$(if ($rel) { Join-Path $t.Dst $rel } else { $t.Dst })"
    })
}
# 2026-12-14: an installed ss24 override the generator no longer writes (donor reassigned) would keep replacing that
# prop in every session: it is moved to the backup (read at game start, so not while the game runs)
$ss24Src = "$gen\mods\stream\vise_skate\ss24"; $ss24Dst = "$bin\mods\stream\vise_skate\ss24"
$stale = @(if ((Test-Path $ss24Src) -and (Test-Path $ss24Dst)) {
    Get-ChildItem $ss24Dst -Filter *.zdr -File | Where-Object { -not (Test-Path (Join-Path $ss24Src $_.Name)) } })

# What would be installed. The ini goes in when its text differs from the installed one (not by file time).
$todo = @()
if (-not (Test-Path $iniDst) -or [IO.File]::ReadAllText($iniDst) -ne $text) {
    $todo += [pscustomobject]@{ Src = $ini; Dst = $iniDst }
    if (Test-Path $iniDst) {
        # key=value lines (the last one wins, as in the plugin); a changed, new or removed key is listed
        function Get-IniKeys([string]$t) { $h = @{}; foreach ($m in [regex]::Matches($t, '(?m)^(\w+)=(.*?)\r?$')) { $h[$m.Groups[1].Value] = $m.Groups[2].Value }; $h }
        $old = Get-IniKeys ([IO.File]::ReadAllText($iniDst)); $new = Get-IniKeys $text
        $changed = @(@($old.Keys) + @($new.Keys) | Sort-Object -Unique | Where-Object { $old[$_] -cne $new[$_] } |
            ForEach-Object { "$_ = $(if ($old.ContainsKey($_)) { $old[$_] } else { '(new)' }) -> $(if ($new.ContainsKey($_)) { $new[$_] } else { '(removed)' })" })
        if ($changed) { Write-Host "vise-skate.ini keys that change ($($changed.Count)):`n  $($changed -join "`n  ")" }
    }
}
# 2026-12-11: "changed" = different content (SHA-256), never file time: a rebuild with the same bytes has a newer
# time and used to block an install into the running game. An identical file is never copied (-All included).
$same = @()
if ((Test-Path $iniDst) -and -not $todo) { $same += $iniDst }
foreach ($entry in $entries) {
    $src, $sub = $entry -split '\|', 2
    if (-not (Test-Path $src)) { Write-Host "skip (not built)  $src"; continue }
    $dst = Join-Path (Join-Path $bin $sub) (Split-Path $src -Leaf)
    if ((Test-Path $dst) -and (Get-Item $src).Length -eq (Get-Item $dst).Length -and
        (Get-FileHash $src -Algorithm SHA256).Hash -eq (Get-FileHash $dst -Algorithm SHA256).Hash) { $same += $dst; continue }
    $todo += [pscustomobject]@{ Src = $src; Dst = $dst }
}
$sameShown = @($same | Where-Object { $_ -notmatch '\\plugins\\skate\\(worldcache|rails\\prebake|cache\\bounds)\\' })
if ($WhatIf) {
    $sameShown | ForEach-Object { Write-Host "  identical, skipped  $_" }
    if ($same.Count -gt $sameShown.Count) { Write-Host "  identical, skipped  + $($same.Count - $sameShown.Count) world data files" }
}
# Every install clears the runtime's failed prop bake memo (cache\props.bake.err), so
# the next game start bakes again whatever changed
$bakeMemo = "$bin\plugins\skate\cache\props.bake.err"
if ($WhatIf) { if (Test-Path $bakeMemo) { Write-Host "Would delete the failed prop bake memo: $bakeMemo" } }
elseif (Test-Path $bakeMemo) {
    try { Remove-Item $bakeMemo -Force -ErrorAction Stop; Write-Host "Deleted the failed prop bake memo (the next game start bakes again): $bakeMemo" }
    catch { Write-Warning "The failed prop bake memo was not deleted ($($_.Exception.Message)): $bakeMemo" }
}
if (-not $todo -and -not $stale) { Write-Host "Nothing to install into ${bin}: every file is identical."; return }

$running = Test-ViseRunning $bin
$needRestart = @(if ($running) { $todo | Where-Object { (Split-Path $_.Dst -Leaf) -ne 'vise-skate.asi' } }) +
    @(if ($running) { $stale | ForEach-Object { [pscustomobject]@{ Dst = "$($_.FullName) (stale, to remove)" } } })
if ($WhatIf) {
    Write-Host "Would install into ${bin}:"
    $todo | ForEach-Object { Write-Host "  $($_.Src) -> $($_.Dst)" }
    $stale | ForEach-Object { Write-Host "  remove stale override  $($_.FullName)" }
    if ($needRestart) { Write-Host "The game is running: a real install would refuse ($($needRestart.Count) file(s) are only read at game start)." }
    return
}
if ($needRestart) {
    throw "The game is running (vise_core.dll in $bin is in use). These files are only read at game start, so nothing was installed:`n  $(($needRestart.Dst | Select-Object -First 12) -join "`n  ")`nClose the game, then run the install again."
}
if ($running) { Write-Host 'The game is running: installing the plugin alone (VISE hot-reloads it when enable_plugin_watch = true in vise.ini).' }
# A prop bake still running holds its exe; the bake's tools and the bake file are
# not replaced under it
$bakeExe = "$bin\plugins\skate\bake\vise-skate-gen.exe"
$bakeTodo = @($todo | Where-Object { $_.Dst -match '\\plugins\\skate\\(bake\\|cache\\props\.svpm$)' })
if ($bakeTodo -and (Test-Path $bakeExe) -and (Test-FileInUse $bakeExe)) {
    throw "A prop bake is running ($bakeExe is in use). Nothing was installed; run the install again when it has finished:`n  $(($bakeTodo.Dst | Select-Object -First 4) -join "`n  ")"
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
    # Big generated trees (world data), the prop bake (props.svpm, ~200 MB) and the bake's tools (bake\: the generator
    # and the 30 MB names list) are not backed up: setup.ps1 rebuilds them.
    if ((Test-Path $t.Dst) -and $t.Dst -notmatch '\\plugins\\skate\\((worldcache|rails\\prebake|cache\\bounds|bake)\\|cache\\props\.svpm$)') {
        New-Item -ItemType Directory -Force $backup | Out-Null; Copy-Item $t.Dst $backup
    }
    New-Item -ItemType Directory -Force (Split-Path $t.Dst) | Out-Null
    Copy-Item $t.Src $t.Dst -Force
    $i++
}
foreach ($f in $stale) {
    New-Item -ItemType Directory -Force $backup | Out-Null; Move-Item $f.FullName $backup -Force
    Write-Host "Removed a stale ss24 override (moved to $backup): $($f.FullName)"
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
# 2026-12-11: one line per real copy, so logs can be split by test phase (tools\log-slice.ps1 copies this file too).
$ph = "$bin\plugins\skate\test-phases.log"
$n = if (Test-Path $ph) { @(Get-Content $ph).Count + 1 } else { 1 }
$rev = try { "$(git -C $Repo rev-parse --short HEAD) $(git -C $Repo branch --show-current)" } catch { 'nogit' }
Add-Content $ph "$(Get-Date -Format s) phase $n $rev $((@($shownTodo | ForEach-Object { Split-Path $_.Dst -Leaf }) + @(if ($i -gt $shownTodo.Count) { "+$($i - $shownTodo.Count) world files" })) -join ',')"
Write-Host "Installed into $bin"
