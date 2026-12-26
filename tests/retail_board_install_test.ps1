# Run with powershell -NoProfile -File tests\retail_board_install_test.ps1.
# Only synthetic files in a unique ignored build directory are used.
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot
$root = Join-Path $repo "build\board-test-$([guid]::NewGuid())"
$bin = "$root\vise"
$gen = "$root\generated"
$backup = "$root\backups"
$bundle = "$gen\retail-board"
$model = 'mint_skateboards_dsp_01a.zdr'
$relative = "mods\stream\vise_skate\$model"
$maps = "$bin\mods\textures\skate3_retail"

function Write-Fixture($path, $value = 'mock') {
    New-Item -ItemType Directory -Force (Split-Path $path) | Out-Null
    [IO.File]::WriteAllText($path, $value)
}
function Assert-Test($ok, $description) { if (-not $ok) { throw "Failed: $description" } }
function Assert-Rejected($message, [scriptblock]$action) {
    try { & $action }
    catch { if ($_.Exception.Message -like "*$message*") { return }; throw }
    throw "Expected error containing '$message'"
}

Write-Fixture "$bin\vise_core.dll"
Write-Fixture "$bin\plugins\skate\placeholder"
Write-Fixture "$gen\$relative" 'stock'
Write-Fixture "$bundle\$model" 'retail'
Write-Fixture "$maps\unrelated.dgtex" 'keep'
$manifest = @{ model = (Get-FileHash "$bundle\$model").Hash; textures = @{} }
foreach ($kind in 'color', 'normal', 'spec') {
    $file = "s3_fleet_retail_$kind.dgtex"
    Write-Fixture "$bundle\$file" $kind
    $manifest.textures[$kind] = @{ file = $file; sha = (Get-FileHash "$bundle\$file").Hash }
}
Write-Fixture "$bundle\manifest.json" ($manifest | ConvertTo-Json -Depth 4)
# Use an isolated repo so no locally built plugin, user config or generated data is read.
New-Item -ItemType Directory "$root\tools" | Out-Null
Copy-Item "$repo\tools\skate-config.ps1" "$root\tools"
Copy-Item "$repo\install.ps1", "$repo\vise-skate.ini" $root
$install = "$root\install.ps1"
$overrides = @{ GeneratedDir = $gen; BackupDir = $backup; SkateDataDir = "$root\skate"; Stance = 'Regular' }
$saved = @{}
try {
    foreach ($key in $overrides.Keys) {
        $var = "VISE_SKATE_$key"
        $saved[$var] = [Environment]::GetEnvironmentVariable($var)
        [Environment]::SetEnvironmentVariable($var, $overrides[$key])
    }
    $retail = { & $install -VisePath $bin -RetailBoard }
    Assert-Rejected 'either' { & $install -VisePath $bin -RetailBoard -StockBoard }
    $warnings = & $install -VisePath $bin 3>&1
    Assert-Test ($warnings -match 'vise-vfs') 'missing VFS warning'
    Assert-Test ((Get-Content "$bin\$relative") -eq 'stock') 'default stock'
    Assert-Rejected 'vise-vfs.asi' $retail
    Write-Fixture "$bin\plugins\vise-vfs.asi"
    Assert-Rejected 'vise-textures.asi' $retail
    Write-Fixture "$bin\plugins\vise-textures.asi"
    Write-Fixture "$bin\plugins\texswap.asi"
    Assert-Rejected 'texswap.asi' $retail
    Remove-Item -LiteralPath "$bin\plugins\texswap.asi"
    Assert-Rejected 'ttdb_props' $retail
    foreach ($i in 1..3) { Write-Fixture "$root\game\data\ttdb\props\ttdb_props_$($i)_3.ttpf" }
    & $install -VisePath $bin -RetailBoard -WhatIf
    Assert-Test (-not (Test-Path $backup)) 'dry run made no backup'
    Write-Fixture "$bin\data\ttdb\props\ttdb_props_1_3.ttpf"
    Assert-Rejected 'ttdb_props_2' $retail
    foreach ($i in 2..3) { Write-Fixture "$bin\data\ttdb\props\ttdb_props_$($i)_3.ttpf" }
    foreach ($file in @($model) + @($manifest.textures.Values.file)) {
        $value = [IO.File]::ReadAllText("$bundle\$file")
        Write-Fixture "$bundle\$file" 'corrupt'
        Assert-Rejected 'SHA-256' $retail
        Write-Fixture "$bundle\$file" $value
    }
    Assert-Test ((Get-Content "$bin\$relative") -eq 'stock' -and @(Get-ChildItem $maps).Count -eq 1) 'no partial install'
    & $retail
    Assert-Test ((Get-Content "$bin\$relative") -eq 'retail') 'retail model'
    foreach ($kind in $manifest.textures.Keys) {
        Assert-Test ((Get-Content "$maps\s3_fleet_retail_$kind.dgtex") -eq $kind) "installed $kind"
    }
    Remove-Item -LiteralPath "$maps\s3_fleet_retail_normal.dgtex", "$maps\s3_fleet_retail_spec.dgtex"
    & $install -VisePath $bin -All
    Assert-Test ((Get-Content "$bin\$relative") -eq 'retail') 'preserved partial retail install'
    & $retail
    & $install -VisePath $bin -StockBoard -WhatIf
    Assert-Test (@(Get-ChildItem $maps).Count -eq 4) 'dry run kept maps'
    Remove-Item -LiteralPath "$gen\$relative"
    Assert-Rejected 'Missing stock' { & $install -VisePath $bin -StockBoard }
    Write-Fixture "$gen\$relative" 'stock'
    & $install -VisePath $bin -StockBoard
    Assert-Test ((Get-Content "$bin\$relative") -eq 'stock') 'restored stock'
    Assert-Test (@(Get-ChildItem $maps).Count -eq 1 -and (Get-Content "$maps\unrelated.dgtex") -eq 'keep') 'unrelated texture preserved'
    Assert-Test (@(Get-ChildItem $backup -Recurse -Filter '*.dgtex').Count -eq 3) 'three backed-up maps'
    $copies = @(Get-ChildItem $backup -Recurse -Filter $model | Get-Content)
    Assert-Test ('stock' -in $copies -and 'retail' -in $copies) 'both model backups'
    Write-Host "Retail board installer tests passed in $root"
}
finally {
    foreach ($var in $saved.Keys) { [Environment]::SetEnvironmentVariable($var, $saved[$var]) }
}
