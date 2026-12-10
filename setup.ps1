# vise-skate setup: rebuild the game-derived files from YOUR OWN GTA VI files, then build the plugin.
#
#   .\setup.ps1                     check dependencies, generate what is missing into generated\, build (Release)
#   .\setup.ps1 -Force              regenerate every generated file even if it exists
#   .\setup.ps1 -WorldData          also build the whole-map data: the world collision cache (exact map collision tiles:
#                                   the world collision source), map rails, vehicle / prop collision templates; tens of
#                                   minutes, ~2 GB; installed by install.ps1. Without it: live sampling only.
#   .\setup.ps1 -SkateData          also convert your Skate 3 disc (SkateDisc: ISO or extracted folder) into SkateDataDir
#                                   (assets\ + audio\; the Skate simulation, sounds, HUD). Minutes; needs git (fetches the
#                                   pinned donor engine tools), a Python with numpy + Pillow (SkatePython), ~2 GB.
#   .\setup.ps1 -Install [-ForceClose] [-Restart]   then install into larp's bin folder (install.ps1)
#   .\setup.ps1 -CheckOnly          only check the dependencies (with -SkateData: also the Skate data ones)
#   .\setup.ps1 -SkipGenerate / -SkipBuild   (-SkipBuild skips the runtime and the plugin build)
#
# Configuration: setup.config.ps1 (copy setup.config.example.ps1), or environment variables VISE_SKATE_<Name>.
# Steps (each one logs what it does; see README.md "Setup"):
#   1. dependency checks: game dump (1.0.2.1 exe), vicerpf, Python 3.12+, CMake 3.24+, cargo, VISE SDK, runtime\ sources
#   2. runtime: cargo build --release in runtime\ (SkateVRuntime.dll + xex_image.exe; Apache-2.0, vendored SK8V runtime +
#      patched Skate engine, toolchain pinned by runtime\rust-toolchain.toml)
#   2b. -SkateData: tools\skate3\prepare-skate.py (disc, convert, audio, audio-tuning) -> SkateDataDir
#   2c. rail census tool: tools\gen\skate_rail_census built against runtime\skatev-runtime (target in generated\work)
#   3. generators (tools\gen, Python, stdlib only), in this order:
#        a. gen_skateboard_zdr.py       -> generated\mods\stream\vise_skate\mint_skateboards_dsp_01a.zdr (board model)
#        b. gen_skate_board_models.py   -> generated\data\board_models.json (board picker catalogue)
#        c. gen_skate_ramp_models.py    -> generated\include\ramp_models_data.hpp (+ data\ramp_models.json)
#        d. gen_skate_previews.py       -> generated\include\skate_previews_data.hpp (card thumbnails; needs b + c)
#        e. gen_skate_park_rails.py     -> generated\include\park_rails_data.hpp (+ data\park_assets.json; census)
#      (The old ss_24 park prebake cells, gen_skate_park_prebake.py, are retired 2026-12-09: they overrode the exact
#      world cache. The module stays as a library of gen_skate_world_cache.py; the ini has bake_prebake=0.)
#      -WorldData adds (the world cache is the world collision source; recommended):
#        g. gen_skate_object_rails.py index   (prop placement index, used by h)
#        h. gen_skate_world_cache.py         -> generated\world\worldcache\tiles\*.skwc
#        i. gen_skate_map_rails.py           -> generated\world\rails_prebake\*.bin
#        j. gen_skate_entity_bounds.py --vehicles -> generated\world\bounds\*.svwc / *.rails
#   4. cmake configure + build: build\Release\vise-skate.asi (VISE_SDK_DIR from the configuration, runtime\include)
#   5. -Install: install.ps1 (copies the .asi, ini, runtime\target\release\SkateVRuntime.dll and generated data)
param(
    [switch]$Force, [switch]$WorldData, [switch]$SkateData, [switch]$Install, [switch]$ForceClose, [switch]$Restart,
    [switch]$CheckOnly, [switch]$SkipGenerate, [switch]$SkipBuild, [string]$Config = ''
)
$ErrorActionPreference = 'Stop'
$Repo = $PSScriptRoot

# ---- configuration ------------------------------------------------------------------------------------------------
. (Join-Path $Repo 'tools\skate-config.ps1')
$C = Get-SkateConfig $Repo $Config
$Gen = $C.GeneratedDir

function Write-Step([string]$s) { Write-Host "`n== $s" -ForegroundColor Cyan }
# Native tools write progress to stderr: run them with 'Continue' so PowerShell 5.1 does not stop on it; returns the
# exit code.
function Invoke-Native([string]$exe, [string[]]$argv) {
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { & $exe @argv 2>&1 | ForEach-Object { Write-Host "    $_" } } finally { $ErrorActionPreference = $old }
    $LASTEXITCODE
}
function Resolve-Tool([string]$t) {
    if (Test-Path $t -PathType Leaf) { return (Resolve-Path $t).Path }
    $c = Get-Command $t -ErrorAction SilentlyContinue
    if ($c) { return $c.Source }
    $null
}

# ---- 1. dependency checks -----------------------------------------------------------------------------------------
Write-Step '1. dependencies'
$problems = @()
function Test-Dep([string]$name, [scriptblock]$check) {
    try { $r = & $check; Write-Host ("  ok    {0,-10} {1}" -f $name, $r) }
    catch { $script:problems += "$name : $($_.Exception.Message)"; Write-Host ("  MISSING {0,-8} {1}" -f $name, $_.Exception.Message) -ForegroundColor Red }
}
Test-Dep 'game' {
    if (-not $C.GameDir) { throw 'GameDir not set (setup.config.ps1: your GTA VI 1.0.2.1 dump folder)' }
    $exe = Join-Path $C.GameDir 'game_scarlett_master.exe'
    if (-not (Test-Path $exe)) { throw "$exe not found (GameDir = the folder with game_scarlett_master.exe and the .rpf archives)" }
    # PE image size 0x0B06D000 + timestamp 1794606036 = Xbox Series build 1.0.2.1 (the only build these offsets fit)
    $fs = [IO.File]::OpenRead($exe)
    try { $b = New-Object byte[] 4096; [void]$fs.Read($b, 0, 4096) } finally { $fs.Close() }
    $pe = [BitConverter]::ToInt32($b, 0x3C); $stamp = [BitConverter]::ToUInt32($b, $pe + 8)
    $size = [BitConverter]::ToUInt32($b, $pe + 24 + 56)
    if ($size -ne 0x0B06D000 -or $stamp -ne 1794606036) { throw ("$exe is not build 1.0.2.1 (image size 0x{0:X}, timestamp {1})" -f $size, $stamp) }
    $rpfs = @(Get-ChildItem $C.GameDir -Filter *.rpf).Count
    if ($rpfs -lt 1) { throw "no .rpf archives in $($C.GameDir)" }
    "$($C.GameDir) (1.0.2.1, $rpfs archives)"
}
Test-Dep 'vicerpf' {
    $v = Resolve-Tool $C.Vicerpf; if (-not $v) { throw "vicerpf not found ('$($C.Vicerpf)'; build it: cargo build --release in its checkout)" }
    $C.Vicerpf = $v; $v
}
Test-Dep 'python' {
    $p = Resolve-Tool $C.Python; if (-not $p) { throw "Python not found ('$($C.Python)')" }
    $ver = & $p -I -c "import sys; print('%d.%d.%d' % sys.version_info[:3])"
    if (-not $ver) { throw "$p does not run (the Microsoft Store stub? set Python to a real python.exe)" }
    if ([version]$ver -lt [version]'3.12.0') { throw "Python $ver at $p; 3.12 or newer needed" }
    $C.Python = $p; "$ver ($p)"
}
Test-Dep 'cmake' {
    $t = Resolve-Tool $C.CMake; if (-not $t) { throw "CMake not found ('$($C.CMake)'; Visual Studio Build Tools ship one)" }
    $ver = ((& $t --version) | Select-Object -First 1) -replace '[^0-9.]', ''
    if ([version]$ver -lt [version]'3.24') { throw "CMake $ver; 3.24 or newer needed" }
    $C.CMake = $t; "$ver, generator '$($C.Generator)'"
}
Test-Dep 'cargo' {
    $t = Resolve-Tool $C.Cargo; if (-not $t) { throw "cargo not found ('$($C.Cargo)'; install Rust from rustup.rs)" }
    $C.Cargo = $t; ((& $t --version) | Select-Object -First 1)
}
Test-Dep 'VISE SDK' {
    $inc = Join-Path $C.ViseDir 'sdk\include'
    if (-not $C.ViseDir -or -not (Test-Path (Join-Path $inc 'vise.h'))) { throw "vise.h not in '$inc' (ViseDir = your VISE checkout)" }
    $inc
}
$Runtime = Join-Path $Repo 'runtime'
$RuntimeDll = Join-Path $Runtime 'target\release\SkateVRuntime.dll'
Test-Dep 'runtime' {
    $h = Join-Path $Runtime 'include\skatev_runtime.h'
    foreach ($f in @((Join-Path $Runtime 'Cargo.toml'), (Join-Path $Runtime 'skatev-runtime\Cargo.toml'), $h,
                     (Join-Path $Runtime 'skate\crates\skate-host\Cargo.toml'))) {
        if (-not (Test-Path $f)) { throw "$f missing (incomplete checkout?)" }
    }
    if (-not (Select-String -Path $h -Pattern 'sv_set_host_world' -Quiet)) { throw "$h has no sv_set_host_world" }
    $tc = (Select-String -Path (Join-Path $Runtime 'rust-toolchain.toml') -Pattern 'channel\s*=\s*"([^"]+)"').Matches[0].Groups[1].Value
    if (Test-Path $RuntimeDll) { "$Runtime (Rust $tc; SkateVRuntime.dll built)" } else { "$Runtime (Rust $tc, installed by rustup on first build; DLL not built yet)" }
}
if ($SkateData) {
    $SkateLock = Get-Content -Raw (Join-Path $Repo 'tools\skate3\upstreams.lock.json') | ConvertFrom-Json
    $DonorPin = $SkateLock.repositories | Where-Object { $_.name -eq 'skate-3-rust-engine-donor' }
    $Sk8vPin = $SkateLock.repositories | Where-Object { $_.name -eq 'SK8V' }
    Test-Dep 'Skate 3' {
        if (-not $C.SkateDisc) { throw 'SkateDisc not set (setup.config.ps1: your Skate 3 Xbox 360 ISO, or its extracted folder)' }
        if (-not (Test-Path $C.SkateDisc)) { throw "SkateDisc '$($C.SkateDisc)' not found" }
        if ((Test-Path $C.SkateDisc -PathType Container) -and -not (Test-Path (Join-Path $C.SkateDisc 'default.xex'))) {
            throw "$($C.SkateDisc) has no default.xex (point SkateDisc at the ISO or the extracted disc folder)"
        }
        if (-not $C.SkateDataDir) { throw 'SkateDataDir not set (where -SkateData writes assets\ and audio\)' }
        "$($C.SkateDisc) -> $($C.SkateDataDir)"
    }
    Test-Dep 'SkatePython' {
        $p = Resolve-Tool $C.SkatePython; if (-not $p) { throw "Python for the Skate data not found ('$($C.SkatePython)')" }
        $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
        try { $v = & $p -c "import sys, numpy, PIL; print('%d.%d' % sys.version_info[:2], numpy.__version__, PIL.__version__)" 2>$null }
        finally { $ErrorActionPreference = $old }
        if (-not $v) { throw "$p lacks numpy / Pillow (the donor tools need them: $p -m pip install numpy==2.2.6 Pillow==11.3.0)" }
        $C.SkatePython = $p; "$p (Python, numpy, Pillow: $v)"
    }
    Test-Dep 'donor' {
        if ($C.SkateDonorDir) {
            if (-not (Test-Path (Join-Path $C.SkateDonorDir 'tools\asset_pipeline\asset_exports.py'))) { throw "$($C.SkateDonorDir) is not a skate-3-rust-engine checkout" }
            "$($C.SkateDonorDir) (yours; must be at $($DonorPin.commit.Substring(0, 9)))"
        } else {
            if (-not (Get-Command git -ErrorAction SilentlyContinue)) { throw 'git not found (needed to fetch the donor engine tools; or set SkateDonorDir)' }
            "fetched by -SkateData: $($DonorPin.url) @ $($DonorPin.commit.Substring(0, 9))"
        }
    }
    Test-Dep 'skate-xma' {
        if ($C.SkateXma) {
            if (-not (Test-Path $C.SkateXma -PathType Leaf)) { throw "SkateXma '$($C.SkateXma)' not found" }
            "$($C.SkateXma) (yours)"
        } else {
            if (-not (Get-Command git -ErrorAction SilentlyContinue)) { throw 'git not found (needed to fetch the skate-xma decoder source; or set SkateXma)' }
            "built by -SkateData from $($Sk8vPin.url) @ $($Sk8vPin.commit.Substring(0, 9)) (rust/skate-xma, LGPL-2.1+)"
        }
    }
}
if ($problems) {
    Write-Host "`n$($problems.Count) dependency problem(s):" -ForegroundColor Red
    $problems | ForEach-Object { Write-Host "  - $_" -ForegroundColor Red }
    Write-Host 'Fix them in setup.config.ps1 (see setup.config.example.ps1) and run setup.ps1 again.'
    exit 1
}
if ($CheckOnly) { Write-Host "`nAll dependencies found."; return }

# The generators read these (tools\gen\skate_paths.py).
$env:VISE_SKATE_GAME = $C.GameDir
$env:VISE_SKATE_VICERPF = $C.Vicerpf
$env:VISE_SKATE_GENERATED = $Gen
$env:VISE_SKATE_BIN = $C.LarpBin
$GenDir = Join-Path $Repo 'tools\gen'

function Invoke-Gen([string]$label, [string[]]$outputs, [string]$script, [string[]]$genArgs) {
    $have = $outputs -and -not ($outputs | Where-Object { -not (Test-Path $_) })
    if ($have -and -not $Force) { Write-Host "  skip  $label (exists; -Force regenerates)"; return }
    Write-Host "  run   $label : $script $($genArgs -join ' ')"
    $t0 = Get-Date
    $rc = Invoke-Native $C.Python (@('-I', (Join-Path $GenDir $script)) + $genArgs)
    if ($rc -ne 0) { throw "$script failed (exit $rc)" }
    foreach ($o in $outputs) { if (-not (Test-Path $o)) { throw "$script finished but $o is missing" } }
    Write-Host ("  done  {0} ({1:n0} s)" -f $label, ((Get-Date) - $t0).TotalSeconds)
}

# ---- 2. runtime (SkateVRuntime.dll, Rust; runtime\ is Apache-2.0, see runtime\NOTICE) -----------------------------
if (-not $SkipBuild) {
    Write-Step '2. runtime (cargo build --release in runtime\)'
    $t0 = Get-Date
    # From runtime\: rustup picks the toolchain from the current folder's rust-toolchain.toml (1.98.1, as SK8V pins),
    # not from --manifest-path.
    Push-Location $Runtime
    try { $rc = Invoke-Native $C.Cargo @('build', '--release') } finally { Pop-Location }
    if ($rc -ne 0) { throw 'runtime build failed' }
    Get-Item $RuntimeDll | Format-Table Name, Length, LastWriteTime -AutoSize
    Write-Host ("  done  runtime ({0:n0} s)" -f ((Get-Date) - $t0).TotalSeconds)
}

# ---- 2b. Skate 3 data (-SkateData) ------------------------------------------------------------------------------------
if ($SkateData) {
    Write-Step '2b. Skate 3 data (-SkateData; reads your Skate 3 disc, writes SkateDataDir)'
    $upstream = Join-Path $Gen 'work\upstream'
    New-Item -ItemType Directory -Force $upstream | Out-Null
    function Get-GitHead([string]$dir) {
        $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
        try { "$(& git -c "safe.directory=$($dir -replace '\\', '/')" -C $dir rev-parse HEAD 2>$null)".Trim() }
        finally { $ErrorActionPreference = $old }
    }
    # git: an exact commit, without history blobs (--filter=blob:none); progress on stderr is not an error.
    function Get-Pinned([string]$dir, $pin, [string[]]$sparse) {
        if (-not (Test-Path (Join-Path $dir '.git'))) {
            if ((Invoke-Native 'git' @('clone', '--filter=blob:none', '--no-checkout', $pin.url, $dir)) -ne 0) { throw "git clone $($pin.url) failed" }
            if ($sparse -and (Invoke-Native 'git' (@('-C', $dir, 'sparse-checkout', 'set', '--no-cone') + $sparse)) -ne 0) { throw 'git sparse-checkout failed' }
        }
        if ((Get-GitHead $dir) -ne $pin.commit) {
            if ((Invoke-Native 'git' @('-C', $dir, 'checkout', '--detach', $pin.commit)) -ne 0) {
                if ((Invoke-Native 'git' @('-C', $dir, 'fetch', 'origin', $pin.commit)) -ne 0) { throw "git fetch $($pin.commit) failed" }
                if ((Invoke-Native 'git' @('-C', $dir, 'checkout', '--detach', $pin.commit)) -ne 0) { throw "git checkout $($pin.commit) failed" }
            }
        }
    }
    # The donor engine's tools (tools/asset_pipeline, Apache-2.0 by grant; the rest of the tree is only run in place).
    $donor = $C.SkateDonorDir
    if (-not $donor) { $donor = Join-Path $upstream $DonorPin.directory; Get-Pinned $donor $DonorPin @() }
    $donorHead = Get-GitHead $donor
    if ($donorHead -ne $DonorPin.commit) { throw "donor checkout $donor is at $donorHead, expected $($DonorPin.commit)" }
    Write-Host "  donor $donor @ $($DonorPin.commit.Substring(0, 9))"
    # skate-xma.exe (SK8V's LGPL-2.1+ EA-XMA decoder; not vendored): built from SK8V's upstream unless SkateXma is set.
    $xma = $C.SkateXma
    if (-not $xma) {
        $xmaBuild = Join-Path $Gen 'work\skate-xma'
        $xma = Join-Path $xmaBuild 'target\release\skate-xma.exe'
        if (-not (Test-Path $xma) -or $Force) {
            $sk8v = Join-Path $upstream $Sk8vPin.directory
            Get-Pinned $sk8v $Sk8vPin @('/rust/skate-xma/')
            # Built outside SK8V's workspace (its other members are not checked out).
            $crate = Join-Path $xmaBuild 'crate'
            if (Test-Path $crate) { Remove-Item -Recurse -Force $crate }
            Copy-Item -Recurse (Join-Path $sk8v 'rust\skate-xma') $crate
            $rc = Invoke-Native $C.Cargo @('build', '--release', '--manifest-path', (Join-Path $crate 'Cargo.toml'), '--target-dir', (Join-Path $xmaBuild 'target'))
            if ($rc -ne 0) { throw 'skate-xma build failed' }
        }
    }
    $xex = Join-Path $Runtime 'target\release\xex_image.exe'
    if (-not (Test-Path $xex)) { throw "$xex missing (the runtime build makes it; run without -SkipBuild)" }
    $env:VISE_SKATE_DONOR = $donor
    $old = $env:PYTHONDONTWRITEBYTECODE; $env:PYTHONDONTWRITEBYTECODE = '1'
    try {
        # Not -I: the donor's exports start child scripts that find the donor through PYTHONPATH.
        $prep = @('-B', (Join-Path $Repo 'tools\skate3\prepare-skate.py'), '--skate', $C.SkateDisc, '--out', $C.SkateDataDir,
                  '--work', (Join-Path $Gen 'work\skate3'), '--decoder', $xma, '--xex-tool', $xex)
        if ($Force) { $prep += @('--redo', 'disc') }
        $t0 = Get-Date
        if ((Invoke-Native $C.SkatePython $prep) -ne 0) { throw 'Skate 3 data preparation failed (log above)' }
        Write-Host ("  done  Skate 3 data -> {0} ({1:n0} s)" -f $C.SkateDataDir, ((Get-Date) - $t0).TotalSeconds)
    } finally { $env:PYTHONDONTWRITEBYTECODE = $old }
}

if (-not $SkipGenerate) {
    New-Item -ItemType Directory -Force $Gen | Out-Null

    # ---- 2c. rail census tool (our Rust code, depends on runtime\skatev-runtime) ----------------------------------
    Write-Step '2c. rail census tool'
    $census = Join-Path $Gen 'work\skate_rail_census'
    $censusExe = Join-Path $census 'target\release\skate_rail_census.exe'
    if ((Test-Path $censusExe) -and -not $Force) { Write-Host "  skip  $censusExe (exists)" }
    else {
        New-Item -ItemType Directory -Force $census | Out-Null
        $manifest = Join-Path $GenDir 'skate_rail_census\Cargo.toml'
        Push-Location $Runtime  # the runtime's pinned toolchain (rust-toolchain.toml) for the runtime crate it links
        try { $rc = Invoke-Native $C.Cargo @('build', '--release', '--manifest-path', $manifest, '--target-dir', (Join-Path $census 'target')) }
        finally { Pop-Location }
        if ($rc -ne 0) { throw 'cargo build of the census tool failed' }
    }
    $env:VISE_SKATE_CENSUS = $censusExe

    # ---- 3. generators ----------------------------------------------------------------------------------------------
    Write-Step '3. generators (reading your game files; output in generated\)'
    $inc = Join-Path $Gen 'include'; $data = Join-Path $Gen 'data'
    Invoke-Gen 'board model (.zdr)' @(Join-Path $Gen 'mods\stream\vise_skate\mint_skateboards_dsp_01a.zdr') 'gen_skateboard_zdr.py' @()
    Invoke-Gen 'board catalogue' @(Join-Path $data 'board_models.json') 'gen_skate_board_models.py' @()
    Invoke-Gen 'ramp models' @((Join-Path $inc 'ramp_models_data.hpp'), (Join-Path $data 'ramp_models.json')) 'gen_skate_ramp_models.py' @('--check')
    Invoke-Gen 'card previews' @(Join-Path $inc 'skate_previews_data.hpp') 'gen_skate_previews.py' @()
    Invoke-Gen 'park rails' @((Join-Path $inc 'park_rails_data.hpp'), (Join-Path $data 'park_assets.json')) 'gen_skate_park_rails.py' @()

    if ($WorldData) {
        Write-Step '3b. whole-map data (-WorldData; long)'
        $world = Join-Path $Gen 'world'
        $jobs = [Math]::Max(1, [Environment]::ProcessorCount - 4)
        Invoke-Gen 'prop placement index' @(Join-Path $Gen 'work\extracted\_analysis\objrails\placements.sqlite') 'gen_skate_object_rails.py' @('index', '--jobs', "$jobs")
        Invoke-Gen 'world collision cache' @(Join-Path $world 'worldcache\index.tsv') 'gen_skate_world_cache.py' @('--jobs', "$jobs", '--out', (Join-Path $world 'worldcache'))
        Invoke-Gen 'map rails' @(Join-Path $world 'rails_prebake') 'gen_skate_map_rails.py' @('--jobs', "$jobs", '--out', (Join-Path $world 'rails_prebake'))
        Invoke-Gen 'vehicle / prop templates' @(Join-Path $world 'bounds\index.tsv') 'gen_skate_entity_bounds.py' @('--vehicles', '--out', (Join-Path $world 'bounds'))
    }
}

# ---- 4. build ---------------------------------------------------------------------------------------------------------
if (-not $SkipBuild) {
    Write-Step '4. cmake configure + build (Release)'
    $build = Join-Path $Repo 'build'
    $cfgArgs = @('-S', $Repo, '-B', $build, '-G', $C.Generator, '-A', 'x64', "-DVISE_SDK_DIR=$(Join-Path $C.ViseDir 'sdk\include')",
                 "-DSK8V_INCLUDE_DIR=$(Join-Path $Runtime 'include')", "-DVISE_SKATE_GENERATED_DIR=$Gen")
    if ((Invoke-Native $C.CMake $cfgArgs) -ne 0) { throw 'cmake configure failed' }
    if ((Invoke-Native $C.CMake @('--build', $build, '--config', 'Release')) -ne 0) { throw 'build failed' }
    Get-Item (Join-Path $build 'Release\vise-skate.asi') | Format-Table Name, Length, LastWriteTime -AutoSize
}

# ---- 5. install ---------------------------------------------------------------------------------------------------------
if ($Install) {
    Write-Step '5. install'
    $a = @{ Config = $Config }
    if ($ForceClose) { $a.ForceClose = $true }
    if ($Restart) { $a.Restart = $true }
    & (Join-Path $Repo 'install.ps1') @a
}
