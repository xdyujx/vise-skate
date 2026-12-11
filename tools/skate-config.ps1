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
function Test-ViseRunning([string]$Dir) {
    try { ([IO.File]::Open((Join-Path $Dir 'vise_core.dll'), 'Open', 'ReadWrite', 'None')).Dispose(); return $false }
    catch {
        $e = $_.Exception; while ($e.InnerException) { $e = $e.InnerException }
        return ($e -is [IO.IOException]) -and (($e.HResult -band 0xFFFF) -in 32, 33)
    }
}
