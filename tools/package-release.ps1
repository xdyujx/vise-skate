# Build the player release zip of vise-skate (developer tool).
#
#   .\tools\package-release.ps1 [-Version 0.1.0] [-SkateXma <skate-xma.exe>] [-Vicerpf <vicerpf.exe>] [-OutDir build\release]
#
# Layout of the zip (what Setup.cmd's player setup expects):
#   bin\vise-skate.asi, bin\SkateVRuntime.dll, bin\xex_image.exe, bin\skate-xma.exe   prebuilt (no compilers needed)
#   bin\vicerpf.exe + licenses\vicerpf\LICENSE                                       optional (vicerpf is MIT)
#   vise-skate.ini, Setup.cmd, setup-gui.ps1, setup.ps1, install.ps1, setup.config.example.ps1
#   tools\*.ps1 (setup tools), tools\gen\*.py, tools\skate3\*.py + upstreams.lock.json  scripts only
#   LICENSE, NOTICE, runtime\LICENSE, runtime\NOTICE
#   licenses\skate-xma\  the LGPL text + SOURCE.txt (where its source is: repo url @ commit)
#   README-player.md
#
# It REFUSES to package when the plugin compiles game-derived data in (generated\include\*_data.hpp included from
# src\): a release must not carry anything converted from the game. Those includes have to become runtime-loaded
# files first; this script only detects them.
#
# Build first (setup.ps1 -Mode Dev): build\Release\vise-skate.asi, runtime\target\release\SkateVRuntime.dll +
# xex_image.exe, generated\work\skate-xma\target\release\skate-xma.exe.
param(
    [string]$Version = '',
    [string]$SkateXma = '',
    [string]$Vicerpf = '',
    [string]$OutDir = ''
)
$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $Repo 'build\release' }

function Stop-Package([string]$msg) { Write-Host "package-release: $msg" -ForegroundColor Red; exit 1 }

# ---- 1. no game-derived data compiled into the plugin --------------------------------------------------------------
$embedded = @('ramp_models_data.hpp', 'skate_previews_data.hpp', 'park_rails_data.hpp')
$hits = @()
foreach ($f in Get-ChildItem -LiteralPath (Join-Path $Repo 'src') -Recurse -Include *.cpp, *.hpp, *.h, *.c) {
    $n = 0
    foreach ($line in [IO.File]::ReadAllLines($f.FullName)) {
        $n++
        if ($line -match '^\s*#\s*include\s*["<]([^">]+)[">]') {
            $inc = Split-Path $Matches[1] -Leaf
            $generated = ($inc -like '*_data.hpp') -and (Test-Path -LiteralPath (Join-Path $Repo "generated\include\$inc"))
            if (($embedded -contains $inc) -or $generated) {
                $hits += "  $($f.FullName.Substring($Repo.Length + 1)):$n  includes $inc"
            }
        }
    }
}
if ($hits) {
    Write-Host 'package-release: REFUSED. The plugin compiles game-derived data in:' -ForegroundColor Red
    $hits | ForEach-Object { Write-Host $_ }
    Write-Host ''
    Write-Host 'These headers are generated from the GTA VI dump (generated\include\), so a vise-skate.asi built with'
    Write-Host 'them carries converted game data and must not be distributed. Load that data at run time from the'
    Write-Host "player's generated\ folder (written by the player setup) instead, then package again."
    exit 2
}

# ---- 2. the prebuilt files ------------------------------------------------------------------------------------------
$bins = [ordered]@{
    'vise-skate.asi'    = Join-Path $Repo 'build\Release\vise-skate.asi'
    'SkateVRuntime.dll' = Join-Path $Repo 'runtime\target\release\SkateVRuntime.dll'
    'xex_image.exe'     = Join-Path $Repo 'runtime\target\release\xex_image.exe'
    'skate-xma.exe'     = $(if ($SkateXma) { $SkateXma } else { Join-Path $Repo 'generated\work\skate-xma\target\release\skate-xma.exe' })
}
$missing = @($bins.Keys | Where-Object { -not (Test-Path -LiteralPath $bins[$_]) } | ForEach-Object { "$_ ($($bins[$_]))" })
if ($missing) { Stop-Package "build these first (setup.ps1 -Mode Dev -SkateData):`n  $($missing -join "`n  ")" }

$lock = Get-Content -Raw -LiteralPath (Join-Path $Repo 'tools\skate3\upstreams.lock.json') | ConvertFrom-Json
$xmaSrc = $null
foreach ($p in $lock.PSObject.Properties) { if ("$($p.Value | ConvertTo-Json -Depth 5)" -match 'skate-xma') { $xmaSrc = $p.Value } }
$lgpl = @('COPYING.LESSER', 'COPYING', 'LICENSE', 'LICENSE.md') | ForEach-Object { Join-Path $Repo "generated\work\skate-xma\$_" } | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $lgpl) { $lgpl = Get-ChildItem -LiteralPath (Split-Path (Split-Path (Split-Path $bins['skate-xma.exe']))) -Filter 'COPYING*' -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName }
if (-not $lgpl) { Stop-Package 'the LGPL licence text of skate-xma was not found next to its source (COPYING.LESSER / COPYING / LICENSE): it must ship with skate-xma.exe' }

if (-not $Version) { $Version = (Get-Date -Format 'yyyy.MM.dd') }
$stage = Join-Path $OutDir "vise-skate-$Version"
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null
function Copy-In([string]$src, [string]$rel) {
    $dst = Join-Path $stage $rel
    New-Item -ItemType Directory -Force -Path (Split-Path $dst) | Out-Null
    Copy-Item -LiteralPath $src -Destination $dst -Force
}

foreach ($k in $bins.Keys) { Copy-In $bins[$k] "bin\$k" }
if ($Vicerpf) {
    if (-not (Test-Path -LiteralPath $Vicerpf)) { Stop-Package "vicerpf not found: $Vicerpf" }
    Copy-In $Vicerpf 'bin\vicerpf.exe'
    $vl = Get-ChildItem -LiteralPath (Split-Path (Split-Path (Split-Path $Vicerpf))) -Filter 'LICENSE*' -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $vl) { Stop-Package 'vicerpf is MIT: its LICENSE must ship with it, and none was found next to its source' }
    Copy-In $vl.FullName 'licenses\vicerpf\LICENSE'
}
# vise-skate-gen.exe (tools\vise-skate-gen, Rust: the world collision cache; setup.ps1 -WorldData runs bin\'s copy in
# player mode, the Python generator when it is missing). Build: cargo build --release --locked in tools\vise-skate-gen.
$genTool = Join-Path $Repo 'tools\vise-skate-gen\target\release\vise-skate-gen.exe'
if (Test-Path -LiteralPath $genTool) {
    Copy-In $genTool 'bin\vise-skate-gen.exe'
    Copy-In (Join-Path $Repo 'tools\vise-skate-gen\THIRD_PARTY_NOTICES.md') 'licenses\vise-skate-gen\THIRD_PARTY_NOTICES.md'
} else { Write-Host "package-release: $genTool not built: the release's -WorldData falls back to Python (slow)" -ForegroundColor Yellow }
foreach ($f in 'vise-skate.ini', 'Setup.cmd', 'setup-gui.ps1', 'setup.ps1', 'install.ps1', 'setup.config.example.ps1', 'LICENSE', 'NOTICE', 'runtime\LICENSE', 'runtime\NOTICE') {
    Copy-In (Join-Path $Repo $f) $f
}
foreach ($f in Get-ChildItem -LiteralPath (Join-Path $Repo 'tools') -Filter *.ps1) { if ($f.Name -ne 'package-release.ps1') { Copy-In $f.FullName "tools\$($f.Name)" } }
foreach ($f in Get-ChildItem -LiteralPath (Join-Path $Repo 'tools\gen') -Filter *.py) { Copy-In $f.FullName "tools\gen\$($f.Name)" }
foreach ($f in Get-ChildItem -LiteralPath (Join-Path $Repo 'tools\skate3') -File | Where-Object { $_.Extension -in '.py', '.json' }) { Copy-In $f.FullName "tools\skate3\$($f.Name)" }
Copy-In (Join-Path $Repo 'docs\README-player.md') 'README-player.md'
Copy-In $lgpl 'licenses\skate-xma\COPYING.LESSER'
$srcNote = if ($xmaSrc) { "$($xmaSrc.url) @ $($xmaSrc.commit), folder rust/skate-xma" } else { 'see tools\skate3\upstreams.lock.json' }
Set-Content -LiteralPath (Join-Path $stage 'licenses\skate-xma\SOURCE.txt') -Encoding ascii -Value @(
    'bin\skate-xma.exe is built unmodified from the skate-xma tool (LGPL-2.1-or-later).'
    "Source: $srcNote"
    'The licence text is COPYING.LESSER in this folder. The developer setup (setup.ps1 -Mode Dev -SkateData) rebuilds it from that source.'
)

# a last guard: nothing game-derived in the staged tree
$bad = @(Get-ChildItem -LiteralPath $stage -Recurse -File | Where-Object { $_.Extension -in '.zdr', '.zft', '.ydr', '.rpf', '.zbn', '.skwc', '.svwc', '.glb', '.xex', '.iso' })
if ($bad) { Stop-Package "game-derived files in the package: $($bad.FullName -join ', ')" }

$zip = "$stage.zip"
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip
Write-Host "package-release: $zip ($([math]::Round((Get-Item -LiteralPath $zip).Length / 1MB, 1)) MB)" -ForegroundColor Green
