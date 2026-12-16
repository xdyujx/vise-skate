# Shared by setup.ps1 and install.ps1: reads setup.config.ps1 (or -Config <file>) and VISE_SKATE_<Name> environment
# variables (they win), fills the defaults. Dot-source it, then call Get-SkateConfig <repo> [<config file>].
function Get-SkateConfig([string]$Repo, [string]$Path = '') {
    $explicit = [bool]$Path
    if (-not $Path) { $Path = Join-Path $Repo 'setup.config.ps1' }
    $cfg = @{}
    if (Test-Path $Path) { $cfg = & $Path }
    elseif ($explicit) { throw "Config file not found: $Path" }
    if (-not $cfg.VisePath -and $cfg.LarpBin) { $cfg.VisePath = $cfg.LarpBin }  # configurations written before 2026-12-11
    $defaults = @{ CMake = 'cmake'; Generator = 'Visual Studio 18 2026'; Cargo = 'cargo'; Python = 'python';
                   Vicerpf = 'vicerpf.exe'; VisePath = ''; BackupDir = ''; GeneratedDir = '';
                   GameDir = ''; ViseDir = ''; SkateDataDir = '';
                   SkateDisc = ''; SkatePython = ''; SkateDonorDir = ''; SkateXma = ''; Stance = 'Regular' }
    foreach ($k in @($defaults.Keys)) {
        $envv = [Environment]::GetEnvironmentVariable("VISE_SKATE_$k")
        if ($envv) { $cfg[$k] = $envv }
        elseif (-not $cfg.ContainsKey($k) -or $null -eq $cfg[$k]) { $cfg[$k] = $defaults[$k] }
    }
    if (-not $cfg.GeneratedDir) { $cfg.GeneratedDir = Join-Path $Repo 'generated' }
    if (-not $cfg.BackupDir) { $cfg.BackupDir = Join-Path $Repo 'backups' }
    if (-not $cfg.SkatePython) { $cfg.SkatePython = $cfg.Python }
    $cfg
}

# The game is running when the VISE folder's vise_core.dll is loaded: opening it for exclusive write then fails with a
# sharing violation (IOException 32/33; seen with vodka 2026-12-11). Works for any runtime. Access denied (read-only
# file, missing rights) does not mean running.
function Test-ViseRunning([string]$Dir) { Test-FileInUse (Join-Path $Dir 'vise_core.dll') }
# Whether a file is open elsewhere (a loaded DLL, a running exe): it does not open for exclusive write (sharing or
# lock violation).
function Test-FileInUse([string]$Path) {
    try { ([IO.File]::Open($Path, 'Open', 'ReadWrite', 'None')).Dispose(); return $false }
    catch {
        $e = $_.Exception; while ($e.InnerException) { $e = $e.InnerException }
        return ($e -is [IO.IOException]) -and (($e.HResult -band 0xFFFF) -in 32, 33)
    }
}

# The versions of a prop bake file as vise-skate-gen --version-number prints them, "<format_version>
# <generator_version>" (SVPM header: magic, u32 format, u32 generator_version); $null when it is missing or not one.
function Get-PropBakeVersion([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return $null }
    $fs = [IO.File]::OpenRead($path)
    try {
        $b = New-Object byte[] 12
        if ($fs.Read($b, 0, 12) -lt 12 -or [Text.Encoding]::ASCII.GetString($b, 0, 4) -ne 'SVPM') { return $null }
        "$([BitConverter]::ToUInt32($b, 4)) $([BitConverter]::ToUInt32($b, 8))"
    } finally { $fs.Close() }
}
