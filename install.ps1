# Install vise-skate into larp's bin folder (VISE must already be installed there).
#   .\install.ps1                 copy every built / generated file newer than the installed copy. If the game is
#                                 running, a dialog (on top of the game) asks first:
#                                   Yes    = close the game, install, start the game again
#                                   No     = wait until you close the game yourself, then install (no restart)
#                                   Cancel = change nothing
#   .\install.ps1 -All            copy even files that are not newer
#   .\install.ps1 -ForceClose [-Restart]   close the game without asking; -Restart starts it again afterwards
#   .\install.ps1 -Config <file>  another configuration file (default setup.config.ps1)
# Installs (paths under LarpBin):
#   plugins\vise-skate.asi, plugins\vise-skate.ini          build\Release (setup.ps1 step 4) + the repo's ini
#   plugins\skate\SkateVRuntime.dll                        runtime\target\release (setup.ps1 step 2, cargo)
#   mods\stream\vise_skate\mint_counter_deli_04a.zdr       generated\ (vise-vfs loose file: the board model; an old
#                                                          mint_skateboards_dsp_01a.zdr there is removed, 2026-12-10)
#   plugins\skate\data\skate_previews.bin, ramp_models.bin, park_rails.bin   generated\data (setup.ps1 step 3; the
#                                                          plugin reads them at startup, ini data_dir; 2026-12-09)
#   plugins\skate\worldcache\..., rails\prebake\..., cache\bounds\...   generated\world (only with setup.ps1 -WorldData)
# Replaced files are backed up to <BackupDir>\vise-bin-<time>\; the last session's logs to <BackupDir>\logs\<time>\.
# Agents: run it in the background; the dialog blocks until it is answered.
#   .\install.ps1 -Stance Goofy   skate stance (default: Stance of the configuration, Regular): presentation_flags bit 3
# In a release folder (bin\ holds the prebuilt vise-skate.asi + SkateVRuntime.dll) those are installed instead of the
# build outputs.
param([switch]$ForceClose, [switch]$Restart, [switch]$All, [string]$Config = '', [ValidateSet('', 'Regular', 'Goofy')][string]$Stance = '')
$ErrorActionPreference = 'Stop'
$Repo = $PSScriptRoot
. (Join-Path $Repo 'tools\skate-config.ps1')
$C = Get-SkateConfig $Repo $Config
$bin = $C.LarpBin
$gen = $C.GeneratedDir
if (-not (Test-Path $bin)) { throw "LarpBin '$bin' not found (setup.config.ps1)" }
if (-not (Test-Path (Join-Path $bin 'vise_core.dll'))) { Write-Warning "vise_core.dll not in ${bin}: install VISE first (the plugin needs it)" }

# The ini: the repo's, with data_root / audio_cache pointed at SkateDataDir and the stance in presentation_flags bit 3
# (written to generated\ only when it changes, so an unchanged ini does not count as newer).
$ini = "$Repo\vise-skate.ini"
if (-not $Stance) { $Stance = if ($C.Stance) { $C.Stance } else { 'Regular' } }
$goofy = $Stance -eq 'Goofy'
if ($C.SkateDataDir -or $goofy) {
    $text = [IO.File]::ReadAllText($ini)
    if ($C.SkateDataDir) {
        $text = $text -replace '(?m)^data_root=.*$', "data_root=$(Join-Path $C.SkateDataDir 'assets')"
        $text = $text -replace '(?m)^audio_cache=.*$', "audio_cache=$(Join-Path $C.SkateDataDir 'audio')"
    }
    if ($text -match '(?m)^presentation_flags=(\d+)') {
        $pf = [int]$Matches[1]; $pf = if ($goofy) { $pf -bor 8 } else { $pf -band (-bnot 8) }
        $text = $text -replace '(?m)^presentation_flags=\d+', "presentation_flags=$pf"
    }
    $ini = "$gen\vise-skate.ini"
    New-Item -ItemType Directory -Force $gen | Out-Null
    if (-not (Test-Path $ini) -or [IO.File]::ReadAllText($ini) -ne $text) { [IO.File]::WriteAllText($ini, $text) }
}
if (-not $C.SkateDataDir) { Write-Warning 'SkateDataDir not set: the installed ini has an empty data_root (layer mode, no Skate simulation)' }

# "<file>|<folder under bin>"; a release folder's bin\ holds the prebuilt plugin and runtime.
$asi = if (Test-Path "$Repo\bin\vise-skate.asi") { "$Repo\bin\vise-skate.asi" } else { "$Repo\build\Release\vise-skate.asi" }
$dll = if (Test-Path "$Repo\bin\SkateVRuntime.dll") { "$Repo\bin\SkateVRuntime.dll" } else { "$Repo\runtime\target\release\SkateVRuntime.dll" }
$entries = @(
    "$asi|plugins",
    "$ini|plugins",
    "$dll|plugins\skate",
    "$gen\mods\stream\vise_skate\mint_counter_deli_04a.zdr|mods\stream\vise_skate",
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

$gameNames = 'larp', 'game_scarlett_master'
$wasRunning = $false
function Test-GameRunning { [bool](Get-Process -Name $gameNames -ErrorAction SilentlyContinue) }
function Wait-GameExit([int]$Seconds) {
    $deadline = if ($Seconds -gt 0) { (Get-Date).AddSeconds($Seconds) } else { [datetime]::MaxValue }
    while ((Test-GameRunning) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 500 }
    -not (Test-GameRunning)
}
function Show-InstallPrompt([string[]]$Files) {
    Add-Type -AssemblyName System.Windows.Forms
    # An invisible topmost owner keeps the box above the (borderless) game window.
    $owner = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true; ShowInTaskbar = $false; Opacity = 0 }
    $owner.Show(); $owner.Activate()
    $shown = if ($Files.Count -gt 12) { @($Files[0..11]) + "... and $($Files.Count - 12) more" } else { $Files }
    $text = "A new vise-skate build is ready:`n  $($shown -join "`n  ")`n`n" +
            "Yes:  close the game, install, start it again`n" +
            "No:  install when you close the game yourself`n" +
            "Cancel:  change nothing"
    try { "$([System.Windows.Forms.MessageBox]::Show($owner, $text, 'vise-skate install: restart the game?', 'YesNoCancel', 'Question', 'Button1'))" }
    finally { $owner.Close(); $owner.Dispose() }
}

# What would be installed (decided before asking, so an up-to-date install never prompts).
$todo = @()
foreach ($entry in $entries) {
    $src, $sub = $entry -split '\|', 2
    if (-not (Test-Path $src)) { Write-Host "skip (not built)  $src"; continue }
    $dst = Join-Path (Join-Path $bin $sub) (Split-Path $src -Leaf)
    if ((Test-Path $dst) -and -not $All -and (Get-Item $src).LastWriteTime -le (Get-Item $dst).LastWriteTime) { continue }
    $todo += [pscustomobject]@{ Src = $src; Dst = $dst }
}
if (-not $todo) { Write-Host 'Nothing newer to install.'; return }

# Keep the last session's logs: a game start rewrites vise.log and the skate runtime logs.
function Save-GameLogs {
    $logs = @("$bin\vise.log", "$bin\plugins\skate\skatev-runtime.log", "$bin\plugins\skate\SkateVRuntime-crash.log") | Where-Object { Test-Path $_ }
    if (-not $logs) { return }
    $dir = Join-Path $C.BackupDir "logs\$(Get-Date -Format yyyyMMdd-HHmmss)"
    New-Item -ItemType Directory -Force $dir | Out-Null
    foreach ($l in $logs) { Copy-Item $l $dir }
    Write-Host "Logs of the last session saved: $dir"
}

if (Test-GameRunning) {
    $close = [bool]$ForceClose
    if (-not $ForceClose) {
        $answer = Show-InstallPrompt ($todo | ForEach-Object { Split-Path $_.Src -Leaf })
        Write-Host "Install prompt answered: $answer at $(Get-Date -Format HH:mm:ss)"
        switch ($answer) {
            'Yes'   { $close = $true; $Restart = $true }
            'No'    {
                Write-Host 'Waiting for you to close the game ...'
                [void](Wait-GameExit 0)
                Start-Sleep -Milliseconds 1000  # let file handles on the .asi files go
                Write-Host "Game closed by you at $(Get-Date -Format HH:mm:ss)."
            }
            default { Write-Host 'Cancelled: nothing was changed.'; return }
        }
    }
    if ($close -and (Test-GameRunning)) {
        $running = @(Get-Process -Name $gameNames -ErrorAction SilentlyContinue)
        $wasRunning = $true
        Write-Host "Closing the game: $($running.Name -join ', ') (pid $($running.Id -join ', '))"
        $running | Stop-Process -Force
        if (-not (Wait-GameExit 20)) { throw 'The game did not exit within 20 s. Nothing was changed.' }
        Start-Sleep -Milliseconds 500  # let file handles on the .asi files go
        Write-Host 'Game closed.'
    }
}

Save-GameLogs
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
# 2026-12-10 board-archetype: the board moved to mint_counter_deli_04a.zdr; the old rack override would keep
# turning the shops' stock racks into one board.
$old = "$bin\mods\stream\vise_skate\mint_skateboards_dsp_01a.zdr"
if (Test-Path $old) {
    New-Item -ItemType Directory -Force $backup | Out-Null; Move-Item $old $backup -Force
    Write-Host "Removed the old board override (moved to $backup): $old"
}
$shownTodo = @($todo | Where-Object { $_.Dst -notmatch '\\plugins\\skate\\(worldcache|rails\\prebake|cache\\bounds)\\' })
if ($shownTodo) {
    Get-Item ($shownTodo.Dst) | Format-Table @{n='Installed'; e={$_.Name}}, @{n='Time'; e={$_.LastWriteTime.ToString('HH:mm:ss')}}, Length -AutoSize | Out-String  # a string: setup.ps1 re-formats each output object, which breaks Format-Table's objects
}
if ($i -gt $shownTodo.Count) { Write-Host "+ $($i - $shownTodo.Count) world data files" }
if (Test-Path $backup) { Write-Host "Previous copies: $backup" }

if ($Restart -and $wasRunning) {
    if (-not (Test-Path $C.Launcher)) { throw "Launcher '$($C.Launcher)' not found: start the game yourself." }
    Start-Process -FilePath $C.Launcher -WorkingDirectory (Split-Path $C.Launcher)
    Write-Host "Game restarted ($($C.Launcher)) at $(Get-Date -Format HH:mm:ss)."
}
elseif ($Restart) { Write-Host 'The game was not running: not started.' }
