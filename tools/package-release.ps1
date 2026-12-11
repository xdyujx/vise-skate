# Build the player release zip of vise-skate (developer tool).
#
#   .\tools\package-release.ps1 [-Version 0.1.0] [-SkateXma <skate-xma.exe>] [-Vicerpf <vicerpf.exe>] [-OutDir build\release]
#                               [-Publish [-NotesFile <notes.md>]]
#
# -Publish (2026-12-10): after the zip is built, publish it as GitHub release v<Version> with the GitHub CLI (gh, signed
# in as the repo owner). Needs -Version, a clean tree and HEAD pushed to origin (the tag is made on that commit). A
# version with '-' (0.10.0-exp) is a pre-release. An existing release of that tag gets the zip replaced (--clobber).
# Notes: -NotesFile, else GitHub's generated notes.
#
# Layout of the zip: at the root only Setup.cmd (starts files\setup-gui.ps1 -Mode Player) and README.md
# (docs\README-player.md); everything below is in files\:
#   bin\vise-skate.asi, bin\SkateVRuntime.dll, bin\xex_image.exe, bin\skate-xma.exe   prebuilt (no compilers needed)
#   bin\vicerpf.exe + licenses\vicerpf\LICENSE                                       optional (vicerpf is MIT)
#   vise-skate.ini, Setup - Player.cmd, setup-gui.ps1, setup.ps1, install.ps1, setup.config.example.ps1
#   tools\*.ps1 (setup tools), tools\skate3\*.py + upstreams.lock.json  scripts only (no tools\gen: players use
#                       bin\vise-skate-gen.exe)
#   LICENSE, NOTICE, runtime\LICENSE, runtime\NOTICE
#   licenses\skate-xma\  the LGPL text + SOURCE.txt (where its source is: repo url @ commit)
#   downloads.json + downloads\: the redistributable downloads ("bundle": true; none since 0.11.0: the embeddable
#                       Python and its wheels are fetched by the player), taken verified from this checkout's downloads\ (the wizard's Downloads page
#                       fetches them); each with licenses\<id>\: its licence files from inside the archive + SOURCE.txt
#                       (url, version, SHA-256). The donor engine (no licence for most of it) and SK8V's source are
#                       never bundled: the player's Downloads page offers the donor.
#   README-player.md
#
# It REFUSES to package when the plugin carries game-derived data: a source file including a generated header, or the
# built .asi containing the old tables (PNG thumbnails, ramp / rail archetype names). Since 2026-12-09 runtime-data the
# plugin reads that data at run time from files the player setup generates (generated\data\*.bin ->
# bin\plugins\skate\data\); nothing from generated\ goes into the zip (checked at the end).
#
# Build first (setup.ps1 -Mode Dev): build\Release\vise-skate.asi, runtime\target\release\SkateVRuntime.dll +
# xex_image.exe, generated\work\skate-xma\target\release\skate-xma.exe.
param(
    [string]$Version = '',
    [string]$SkateXma = '',
    [string]$Vicerpf = '',
    [string]$OutDir = '',
    [switch]$Publish,
    [string]$NotesFile = ''
)
$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $Repo 'build\release' }

function Stop-Package([string]$msg) { Write-Host "package-release: $msg" -ForegroundColor Red; exit 1 }

# -Publish preconditions first, so a refused publish costs no packaging
if ($Publish) {
    if (-not $Version) { Stop-Package '-Publish needs -Version (the tag is v<Version>)' }
    $gh = (Get-Command gh -ErrorAction SilentlyContinue).Source
    if (-not $gh -and (Test-Path 'C:\Program Files\GitHub CLI\gh.exe')) { $gh = 'C:\Program Files\GitHub CLI\gh.exe' }
    if (-not $gh) { Stop-Package '-Publish needs the GitHub CLI (winget install GitHub.cli, then gh auth login)' }
    if ($NotesFile -and -not (Test-Path -LiteralPath $NotesFile)) { Stop-Package "notes file not found: $NotesFile" }
    if (git -C $Repo status --porcelain --untracked-files=no) { Stop-Package '-Publish: commit or stash your changes first (the release must match a pushed commit)' }
    git -C $Repo fetch -q origin
    $head = (git -C $Repo rev-parse HEAD).Trim()
    git -C $Repo merge-base --is-ancestor $head origin/main
    if ($LASTEXITCODE) { Stop-Package "-Publish: HEAD $($head.Substring(0, 7)) is not on origin/main: push first" }
}

# ---- 1. no game-derived data in the plugin (2026-12-09 runtime-data: a positive check) --------------------------------
# The plugin reads the card thumbnails, ramp models and park rails at run time (src\skate_data.cpp, from the files the
# player's own setup generates into generated\data\ and installs to bin\plugins\skate\data\). Two guards:
#   a. no source file includes a generated header (generated\include\*_data.hpp: those are test / tool references);
#   b. the built vise-skate.asi contains none of the old tables: no PNG image, no archetype name of a ramp model or a
#      park rail template (names taken from the generated reference headers when present, plus a fixed list).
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
$asiPath = Join-Path $Repo 'build\Release\vise-skate.asi'
if (Test-Path -LiteralPath $asiPath) {
    $markers = [System.Collections.Generic.HashSet[string]]::new()
    foreach ($m in 'prop_am_racing_ramp_papa_3x5_10deg_01a', 'prop_am_jersey_barrier', 'prop_am_barrier_concrete_03b',
                   'prop_am_bench_22a', 'prop_am_busstop_02a', 'ss_24_pipe_01', 'prop_am_statue_block_01a') { [void]$markers.Add($m) }
    foreach ($h in 'ramp_models_data.hpp', 'park_rails_data.hpp') {
        $hp = Join-Path $Repo "generated\include\$h"
        if (Test-Path -LiteralPath $hp) {
            foreach ($mm in [regex]::Matches([IO.File]::ReadAllText($hp), '"((?:prop|ss)_[a-z0-9_]+)"')) { [void]$markers.Add($mm.Groups[1].Value) }
        }
    }
    # Latin-1 maps every byte to one char: byte-exact substring search over the binary
    $bytes = [IO.File]::ReadAllBytes($asiPath)
    $text = [Text.Encoding]::GetEncoding(28591).GetString($bytes)
    foreach ($m in $markers) { if ($text.Contains($m)) { $hits += "  build\Release\vise-skate.asi contains '$m' (a model table)" } }
    $png = [Text.Encoding]::GetEncoding(28591).GetString([byte[]](0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A))
    $npng = ([regex]::Matches($text, [regex]::Escape($png))).Count
    if ($npng) { $hits += "  build\Release\vise-skate.asi contains $npng PNG image(s) (card thumbnails)" }
    Write-Host "package-release: vise-skate.asi $([math]::Round($bytes.Length / 1MB, 2)) MB checked against $($markers.Count) model names + PNG signature: $(if ($hits) { 'FOUND' } else { 'clean' })"
}
if ($hits) {
    Write-Host 'package-release: REFUSED. The plugin carries game-derived data:' -ForegroundColor Red
    $hits | ForEach-Object { Write-Host $_ }
    Write-Host ''
    Write-Host 'A vise-skate.asi built with converted game data must not be distributed. That data is loaded at run time'
    Write-Host '(src\skate_data.cpp: plugins\skate\data\*.bin from the player setup): rebuild from a clean tree, then package again.'
    exit 2
}

# ---- 2. the prebuilt files ------------------------------------------------------------------------------------------
$bins = [ordered]@{
    'vise-skate.asi'    = Join-Path $Repo 'build\Release\vise-skate.asi'
    'SkateVRuntime.dll' = Join-Path $Repo 'runtime\target\release\SkateVRuntime.dll'
    'xex_image.exe'     = Join-Path $Repo 'runtime\target\release\xex_image.exe'
    'skate-xma.exe'     = $(if ($SkateXma) { $SkateXma } else { Join-Path $Repo 'generated\work\skate-xma\target\release\skate-xma.exe' })
}
# 2026-12-09 runtime-data: the rail census tool (our code + the Apache-2.0 runtime crate, no game data), so the player
# setup can generate park_rails.bin without Rust. Optional: without it the player setup skips the park rails.
$census = Join-Path $Repo 'generated\work\skate_rail_census\target\release\skate_rail_census.exe'
$missing = @($bins.Keys | Where-Object { -not (Test-Path -LiteralPath $bins[$_]) } | ForEach-Object { "$_ ($($bins[$_]))" })
if ($missing) { Stop-Package "build these first (setup.ps1 -Mode Dev -SkateData):`n  $($missing -join "`n  ")" }

$lock = Get-Content -Raw -LiteralPath (Join-Path $Repo 'tools\skate3\upstreams.lock.json') | ConvertFrom-Json
$xmaSrc = $null
foreach ($p in $lock.PSObject.Properties) { if ("$($p.Value | ConvertTo-Json -Depth 5)" -match 'skate-xma') { $xmaSrc = $p.Value } }
$lgpl = @('COPYING.LESSER', 'COPYING', 'LICENSE', 'LICENSE.md') | ForEach-Object { Join-Path $Repo "generated\work\skate-xma\$_" } | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $lgpl) { $lgpl = Get-ChildItem -LiteralPath (Split-Path (Split-Path (Split-Path $bins['skate-xma.exe']))) -Filter 'COPYING*' -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName }
# since the downloads change setup builds skate-xma from the SK8V source zip unpacked in <work>\upstream\SK8V
if (-not $lgpl) { $lgpl = Join-Path (Split-Path (Split-Path (Split-Path (Split-Path $bins['skate-xma.exe'])))) 'upstream\SK8V\rust\skate-xma\COPYING.LGPL'; if (-not (Test-Path -LiteralPath $lgpl)) { $lgpl = $null } }
if (-not $lgpl) { Stop-Package 'the LGPL licence text of skate-xma was not found next to its source (COPYING.LESSER / COPYING / LICENSE): it must ship with skate-xma.exe' }

if (-not $Version) { $Version = (Get-Date -Format 'yyyy.MM.dd') }
# The zip's root holds only Setup.cmd and README.md (what players open); everything else is the usual tree in files\,
# where the scripts find it relative to themselves.
$root = Join-Path $OutDir "vise-skate-$Version"
if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }
$stage = Join-Path $root 'files'
New-Item -ItemType Directory -Force -Path $stage | Out-Null
function Copy-In([string]$src, [string]$rel) {
    $dst = Join-Path $stage $rel
    New-Item -ItemType Directory -Force -Path (Split-Path $dst) | Out-Null
    Copy-Item -LiteralPath $src -Destination $dst -Force
}

foreach ($k in $bins.Keys) { Copy-In $bins[$k] "bin\$k" }
if (Test-Path -LiteralPath $census) { Copy-In $census 'bin\skate_rail_census.exe' }
else { Write-Host "package-release: no $census (setup.ps1 -Mode Dev builds it): the player setup will skip the park rails" -ForegroundColor Yellow }
if ($Vicerpf) {
    if (-not (Test-Path -LiteralPath $Vicerpf)) { Stop-Package "vicerpf not found: $Vicerpf" }
    Copy-In $Vicerpf 'bin\vicerpf.exe'
    $vl = Get-ChildItem -LiteralPath (Split-Path (Split-Path (Split-Path $Vicerpf))) -Filter 'LICENSE*' -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $vl) { Stop-Package 'vicerpf is MIT: its LICENSE must ship with it, and none was found next to its source' }
    Copy-In $vl.FullName 'licenses\vicerpf\LICENSE'
}
# vise-skate-gen.exe (tools\vise-skate-gen, Rust): every generator of the player setup (the release has no Python ones).
# Build: cargo build --release --locked in tools\vise-skate-gen.
$genTool = Join-Path $Repo 'tools\vise-skate-gen\target\release\vise-skate-gen.exe'
if (-not (Test-Path -LiteralPath $genTool)) { Stop-Package "$genTool not built (cargo build --release --locked in tools\vise-skate-gen)" }
Copy-In $genTool 'bin\vise-skate-gen.exe'
Copy-In (Join-Path $Repo 'tools\vise-skate-gen\THIRD_PARTY_NOTICES.md') 'licenses\vise-skate-gen\THIRD_PARTY_NOTICES.md'
if (Select-String -LiteralPath (Join-Path $Repo 'vise-skate.ini') -Pattern '^\s*test_bridge\s*=\s*0*[1-9]' -Quiet) { Stop-Package 'vise-skate.ini has test_bridge on: the test bridge never ships enabled' }
foreach ($f in 'vise-skate.ini', 'teleports.txt', 'setup-gui.ps1', 'setup.ps1', 'install.ps1', 'setup.config.example.ps1', 'downloads.json', 'LICENSE', 'NOTICE', 'runtime\LICENSE', 'runtime\NOTICE') {
    Copy-In (Join-Path $Repo $f) $f
}
foreach ($f in Get-ChildItem -LiteralPath (Join-Path $Repo 'tools') -Filter *.ps1) { if ($f.Name -ne 'package-release.ps1') { Copy-In $f.FullName "tools\$($f.Name)" } }
# tools\gen\*.py (the Python references) stay out: players run bin\vise-skate-gen.exe; developers clone the repo
foreach ($f in Get-ChildItem -LiteralPath (Join-Path $Repo 'tools\skate3') -File | Where-Object { $_.Extension -in '.py', '.json' }) { Copy-In $f.FullName "tools\skate3\$($f.Name)" }
Copy-Item -LiteralPath (Join-Path $Repo 'docs\README-player.md') -Destination (Join-Path $root 'README.md')
Set-Content -LiteralPath (Join-Path $root 'Setup.cmd') -Encoding ascii -Value @(
    '@echo off'
    'rem vise-skate setup: double-click it (the wizard; the files it uses are in files\).'
    'start "" powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -WindowStyle Hidden -File "%~dp0files\setup-gui.ps1" -Mode Player %*'
)
Copy-In $lgpl 'licenses\skate-xma\COPYING.LESSER'
$srcNote = if ($xmaSrc) { "$($xmaSrc.url) @ $($xmaSrc.commit), folder rust/skate-xma" } else { 'see tools\skate3\upstreams.lock.json' }
Set-Content -LiteralPath (Join-Path $stage 'licenses\skate-xma\SOURCE.txt') -Encoding ascii -Value @(
    'bin\skate-xma.exe is built unmodified from the skate-xma tool (LGPL-2.1-or-later).'
    "Source: $srcNote"
    'The licence text is COPYING.LESSER in this folder. The developer setup (setup.ps1 -Mode Dev -SkateData) rebuilds it from that source.'
)
# The bundled downloads: exactly the pinned files (hash-checked), their licence files from inside each archive (the
# root or *.dist-info licence files, and numpy's per-module ones; numpy's LICENSE.txt carries its bundled libraries'
# notices), and where each came from.
. (Join-Path $Repo 'tools\setup-checks.ps1')
Add-Type -AssemblyName System.IO.Compression.FileSystem
foreach ($it in @(Get-VsDownloads $Repo | Where-Object { $_.bundle })) {
    $t = Test-VsDownload $Repo $it
    if ($t.State -ne 'ok') { Stop-Package "bundled download $($it.id): $($t.Text) (fetch it on the wizard's Downloads page or with setup.ps1 -Fetch)" }
    Copy-In $t.Path "downloads\$($it.file)"
    $lic = Join-Path $stage "licenses\$($it.id)"
    $z = [IO.Compression.ZipFile]::OpenRead($t.Path)
    try {
        $n = 0
        foreach ($e in $z.Entries | Where-Object { $_.FullName -match '(^|/)(LICEN[CS]E|COPYING|NOTICE)[^/]*$' }) {
            $dst = Join-Path $lic ($e.FullName -replace '/', '\')
            New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $dst, $true); $n++
        }
    } finally { $z.Dispose() }
    if (-not $n) { Stop-Package "no licence file inside $($it.file): it must ship with its licence" }
    Set-Content -LiteralPath (Join-Path $lic 'SOURCE.txt') -Encoding ascii -Value @(
        "downloads\$($it.file) is $($it.name), unmodified."
        "Source: $($it.url)"
        "Version: $($it.version) ($($it.versionUrl))"
        "SHA-256: $($it.sha256)"
        "Licence: $($it.licence) (the licence files in this folder are copied from inside the archive)"
    )
}

# a last guard: nothing game-derived in the staged tree
$bad = @(Get-ChildItem -LiteralPath $root -Recurse -File | Where-Object {
    $_.Extension -in '.zdr', '.zft', '.ydr', '.rpf', '.zbn', '.skwc', '.svwc', '.glb', '.xex', '.iso', '.bin' -or
    $_.Name -like '*_data.hpp' -or $_.Name -in 'board_models.json', 'ramp_models.json', 'park_assets.json' -or $_.Extension -eq '.png' })
if ($bad) { Stop-Package "game-derived files in the package: $($bad.FullName -join ', ')" }
# 2026-12-10: no file may carry this machine's home folder (Rust panic paths did: build with
# RUSTFLAGS=--remap-path-prefix=<home>=~). Checked as ASCII and UTF-16.
$homeDir = [Environment]::GetFolderPath('UserProfile')
$leak = @(Get-ChildItem -LiteralPath $root -Recurse -File | Where-Object {
    $b = [IO.File]::ReadAllBytes($_.FullName)
    [Text.Encoding]::ASCII.GetString($b).Contains($homeDir) -or [Text.Encoding]::Unicode.GetString($b).Contains($homeDir)
})
if ($leak) { Stop-Package "files carry the home folder ${homeDir} (rebuild Rust with RUSTFLAGS=--remap-path-prefix=${homeDir}=~): $($leak.Name -join ', ')" }

$zip = "$root.zip"
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
# entry paths with '/', which every unzip tool reads (5.1's Compress-Archive and .NET Framework's ZipFile write '\')
$za = [IO.Compression.ZipFile]::Open($zip, 'Create')
try {
    foreach ($f in Get-ChildItem -LiteralPath $root -Recurse -File) {
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($za, $f.FullName, $f.FullName.Substring($root.Length + 1).Replace('\', '/'), 'Optimal')
    }
} finally { $za.Dispose() }
Write-Host "package-release: $zip ($([math]::Round((Get-Item -LiteralPath $zip).Length / 1MB, 1)) MB)" -ForegroundColor Green

if ($Publish) {
    $tag = "v$Version"
    $ErrorActionPreference = 'Continue'  # PowerShell 5.1 turns gh's stderr ("release not found") into a stop; exit codes decide
    Push-Location $Repo
    try {
        & $gh release view $tag *> $null
        if ($LASTEXITCODE -eq 0) {
            & $gh release upload $tag $zip --clobber
            if ($LASTEXITCODE) { Stop-Package "gh release upload $tag failed" }
            Write-Host "package-release: replaced the zip on the existing release $tag" -ForegroundColor Green
        } else {
            $a = @('release', 'create', $tag, $zip, '--target', $head, '--title', "vise-skate $Version")
            $a += if ($NotesFile) { @('--notes-file', $NotesFile) } else { '--generate-notes' }
            $a += if ($Version -like '*-*') { '--prerelease' } else { '--latest' }
            & $gh @a
            if ($LASTEXITCODE) { Stop-Package "gh release create $tag failed" }
        }
        & $gh release view $tag --json url --jq .url
    } finally { Pop-Location }
}
