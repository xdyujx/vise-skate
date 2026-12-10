# Modified by xdyujx for GTA VI (vise-skate), 2026-12-09: from SK8V tools/get-python.ps1 (Apache-2.0, runtime/LICENSE);
# target <repo>\python, '##VS progress' lines for setup.ps1 (tools\setup-ui.ps1), ASCII only.
#
# 2026-12-09: no download here any more: the files come from <repo>\downloads\ (downloads.json; the wizard's Downloads
# page), each checked against its pinned SHA-256 before use.
#
# Builds the Python setup runs on (player mode, when no suitable Python is found) in <repo>\python: the official
# embeddable Python from python.org plus the numpy and Pillow wheels from PyPI (the donor tools' pins). About 31 MB;
# nothing is installed system-wide and your own Python is never touched. setup.ps1 runs it in its 'python' step.
#   powershell -ExecutionPolicy Bypass -File tools\get-python.ps1
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$Target = Join-Path $Root 'python'
. (Join-Path $PSScriptRoot 'setup-checks.ps1')

Add-Type -AssemblyName System.IO.Compression.FileSystem
$stage = "$Target.download"
if (Test-Path $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory $stage | Out-Null
$ids = @('python', 'numpy', 'pillow')
$i = 0
foreach ($id in $ids) {
  $file = Get-VsStaged $Root $id   # throws "<name> is missing: ..." / wrong file
  $name = Split-Path $file -Leaf
  Write-Host ('##VS progress pct={0} msg="unpacking {1}"' -f [int](90 * $i / $ids.Count), $name)
  Write-Host "== python: unpacking $name (SHA-256 verified)"
  # The interpreter goes to the root, the wheels (plain zips) into site-packages.
  $dest = if ($name.EndsWith('.zip')) { "$stage\py" } else { "$stage\py\Lib\site-packages" }
  [IO.Compression.ZipFile]::ExtractToDirectory($file, $dest)
  $i++
}
Write-Host '##VS progress pct=92 msg="checking the downloaded Python"'
# Without its ._pth the embeddable interpreter starts like a normal one: the script's folder and PYTHONPATH on
# sys.path (the tools rely on both) and Lib\site-packages from site. setup.ps1 sets PYTHONNOUSERSITE so packages from
# your own Python cannot shadow these.
Remove-Item "$stage\py\python*._pth"
# setup.ps1 runs it pinned to its folder too: without PYTHONHOME it adds a registered Python 3.13's Lib and DLLs from
# the registry ahead of its own.
$env:PYTHONHOME = "$stage\py"; $env:PYTHONPATH = $null
$ErrorActionPreference = 'Continue'  # under Stop, 5.1 turns the redirected stderr into an exception
$check = & "$stage\py\python.exe" -s -c "import ctypes, numpy, PIL, sqlite3, sys; print(sys.version.split()[0], numpy.__version__, PIL.__version__)" 2>&1
$failed = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
if ($failed) {
  $why = [string]($check | Select-Object -Last 1)
  # A file gone right after extraction is antivirus software quarantining it.
  $gone = @('libffi-8.dll', '_ctypes.pyd', 'vcruntime140.dll', 'python313.dll') | Where-Object { -not (Test-Path "$stage\py\$_") }
  if ($gone) { throw "antivirus software removed $($gone -join ', ') from the downloaded Python; allow it (or exclude the vise-skate folder) and retry. ($why)" }
  throw "the downloaded Python cannot load its modules: $why"
}
if (Test-Path $Target) { Remove-Item -LiteralPath $Target -Recurse -Force }
Move-Item -LiteralPath "$stage\py" $Target
Remove-Item -LiteralPath $stage -Recurse -Force
Write-Host "Python ready in $Target (Python, numpy, Pillow: $check)"
