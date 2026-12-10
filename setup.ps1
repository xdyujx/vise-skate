# vise-skate setup: rebuild the game-derived files from YOUR OWN GTA VI files, then build the plugin.
#
#   .\setup.ps1                     check dependencies, generate what is missing into generated\, build (Release)
#   .\setup.ps1 -Force              regenerate every generated file even if it exists
#   .\setup.ps1 -WorldData          also build the whole-map data: the world collision cache (exact map collision tiles:
#                                   the world collision source), map rails, vehicle / prop collision templates; tens of
#                                   minutes, ~2 GB; installed by install.ps1. Without it: live sampling only.
#   .\setup.ps1 -Install [-ForceClose] [-Restart]   then install into larp's bin folder (install.ps1)
#   .\setup.ps1 -CheckOnly          only check the dependencies
#   .\setup.ps1 -SkipGenerate / -SkipBuild
#
# Configuration: setup.config.ps1 (copy setup.config.example.ps1), or environment variables VISE_SKATE_<Name>.
# Steps (each one logs what it does; see README.md "Setup"):
#   1. dependency checks: game dump (1.0.2.1 exe), vicerpf, Python 3.12+, CMake 3.24+, cargo, VISE SDK, SK8V
#   2. rail census tool: tools\gen\skate_rail_census copied to generated\work and built against SK8V's runtime crate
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
#   4. cmake configure + build: build\Release\vise-skate.asi (VISE_SDK_DIR, SK8V_DIR from the configuration)
#   5. -Install: install.ps1 (copies the .asi, ini, SK8V runtime and generated data into larp's bin folder)
param(
    [switch]$Force, [switch]$WorldData, [switch]$Install, [switch]$ForceClose, [switch]$Restart,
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
Test-Dep 'SK8V' {
    if (-not $C.Sk8vDir) { throw 'Sk8vDir not set (your SK8V checkout on the GTA VI port branch)' }
    $h = Join-Path $C.Sk8vDir 'host\include\skatev_runtime.h'
    if (-not (Test-Path $h)) { throw "$h not found" }
    if (-not (Test-Path (Join-Path $C.Sk8vDir 'rust\skatev-runtime\Cargo.toml'))) { throw "rust\skatev-runtime missing in $($C.Sk8vDir)" }
    if (-not (Select-String -Path $h -Pattern 'sv_set_host_world' -Quiet)) { throw "$h has no sv_set_host_world: not the GTA VI port branch (README)" }
    $dll = Join-Path $C.Sk8vDir 'build\runtime\SkateVRuntime.dll'
    if (Test-Path $dll) { "$($C.Sk8vDir) (runtime DLL built)" } else { "$($C.Sk8vDir) (runtime DLL not built yet: tools\build-rust.ps1 there, needed for -Install)" }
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

if (-not $SkipGenerate) {
    New-Item -ItemType Directory -Force $Gen | Out-Null

    # ---- 2. rail census tool (our Rust code, depends on SK8V's runtime crate) -------------------------------------
    Write-Step '2. rail census tool'
    $census = Join-Path $Gen 'work\skate_rail_census'
    $censusExe = Join-Path $census 'target\release\skate_rail_census.exe'
    if ((Test-Path $censusExe) -and -not $Force) { Write-Host "  skip  $censusExe (exists)" }
    else {
        New-Item -ItemType Directory -Force $census | Out-Null
        Copy-Item -Recurse -Force (Join-Path $GenDir 'skate_rail_census\src') $census
        Copy-Item -Force (Join-Path $GenDir 'skate_rail_census\Cargo.lock') $census
        $rt = (Join-Path $C.Sk8vDir 'rust\skatev-runtime') -replace '\\', '/'
        $toml = (Get-Content -Raw (Join-Path $GenDir 'skate_rail_census\Cargo.toml')) -replace
            'skatev-runtime = \{ path = "[^"]*" \}', "skatev-runtime = { path = `"$rt`" }"
        [IO.File]::WriteAllText((Join-Path $census 'Cargo.toml'), $toml)
        Push-Location $census
        try { if ((Invoke-Native $C.Cargo @('build', '--release')) -ne 0) { throw 'cargo build of the census tool failed' } }
        finally { Pop-Location }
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
                 "-DSK8V_DIR=$($C.Sk8vDir)", "-DVISE_SKATE_GENERATED_DIR=$Gen")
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
