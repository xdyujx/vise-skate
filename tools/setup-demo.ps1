# A fake setup run for previews and tests: goes through steps like setup.ps1's and reports them with the same events
# (tools\setup-ui.ps1), without touching anything. setup-gui.ps1 -Demo runs it through the wizard's normal streaming
# path; run it in a console to see the text UI.
#   .\tools\setup-demo.ps1 [-Protocol] [-FailAt <step id>] [-Speed <factor>] [-From <step id>] [-Mode Player|Dev]
param([switch]$Protocol, [string]$FailAt = '', [double]$Speed = 1.0, [string]$From = '', [ValidateSet('Player', 'Dev')][string]$Mode = 'Dev')
$ErrorActionPreference = 'Stop'
if ($Protocol) { $env:VISE_SKATE_PROTOCOL = '1' }
. (Join-Path $PSScriptRoot 'setup-ui.ps1')

$plan = @(
    @{ Id = 'deps'; Title = 'Check dependencies'; Est = 2 },
    @{ Id = 'runtime'; Title = 'Build the Skate runtime (cargo)'; Est = 8 },
    @{ Id = 'census'; Title = 'Build the rail census tool'; Est = 2 },
    @{ Id = 'gen-zdr'; Title = 'Board model (.zdr)'; Est = 3 },
    @{ Id = 'gen-boards'; Title = 'Board catalogue'; Est = 3 },
    @{ Id = 'gen-ramps'; Title = 'Ramp models'; Est = 3 },
    @{ Id = 'gen-previews'; Title = 'Card previews'; Est = 4 },
    @{ Id = 'gen-parkrails'; Title = 'Skate park rails'; Est = 4 },
    @{ Id = 'plugin'; Title = 'Build the plugin (CMake)'; Est = 6 },
    @{ Id = 'install'; Title = 'Install into the VISE folder'; Est = 1 })
if ($Mode -eq 'Player') {
    $plan = @(
        @{ Id = 'deps'; Title = 'Check dependencies'; Est = 2 },
        @{ Id = 'python'; Title = 'Python (portable download if needed)'; Est = 1 },
        @{ Id = 'skatedata'; Title = 'Convert your Skate 3 data'; Est = 8 },
        @{ Id = 'gen-zdr'; Title = 'Board model (.zdr)'; Est = 3 },
        @{ Id = 'world-index'; Title = 'Prop placement index'; Est = 3 },
        @{ Id = 'prop-bake'; Title = 'Prop / vehicle collision models'; Est = 3 },
        @{ Id = 'world-cache'; Title = 'World collision cache'; Est = 8 },
        @{ Id = 'world-rails'; Title = 'Map grind rails'; Est = 5 },
        @{ Id = 'world-bounds'; Title = 'Vehicle / prop templates'; Est = 4 },
        @{ Id = 'install'; Title = 'Install into the VISE folder'; Est = 1 })
}
Initialize-VsUi $plan
function Wait-Demo([double]$s) { Start-Sleep -Milliseconds ([int](1000 * $s / [Math]::Max(0.05, $Speed))) }
$reached = -not $From
try {
    foreach ($p in $plan) {
        $id = $p.Id
        if (-not $reached -and $id -ne 'deps') {
            if ($id -eq $From) { $reached = $true } else { Start-VsStep $id; End-VsStep skip 'before -From'; continue }
        }
        Start-VsStep $id
        switch ($id) {
            'deps' {
                $deps = if ($Mode -eq 'Player') { 'game', 'vicerpf', 'python', 'prebuilt', 'Skate 3', 'donor', 'VISE folder' } else { 'game', 'vicerpf', 'python', 'cmake', 'cargo', 'VISE SDK', 'runtime' }
                foreach ($d in $deps) { Wait-Demo 0.15; Write-VsCheck $d ok "(demo) $d found" }
                End-VsStep done 'all found'
            }
            'census' { Wait-Demo 0.4; End-VsStep skip 'exists' }
            'python' { Wait-Demo 0.4; End-VsStep skip 'found: (demo) python.exe' }
            'install' { Wait-Demo 0.3; End-VsStep skip 'demo: nothing installed' }
            default {
                $n = [int]($p.Est * 6)
                if ($id -in 'runtime', 'plugin') { Set-VsLineCounter '^\s*Compiling ' $n 'unit' }
                for ($i = 1; $i -le $n; $i++) {
                    Wait-Demo ($p.Est / $n)
                    if ($id -eq $FailAt -and $i -gt $n / 2) {
                        Receive-VsChildLine "error: demo failure in $id (requested with -FailAt)"
                        throw "$id failed (demo, -FailAt $FailAt)"
                    }
                    if ($id -in 'runtime', 'plugin') { Receive-VsChildLine "   Compiling demo-crate-$i v0.$i.0" }
                    else {
                        Receive-VsChildLine "demo $id item $i / $n"
                        Receive-VsChildLine ('##VS progress pct={0:0.0} msg="items {1} / {2}"' -f (100.0 * $i / $n), $i, $n)
                    }
                }
                End-VsStep done
            }
        }
    }
    Complete-VsRun $true
} catch {
    if ($script:VsUi.Current) { End-VsStep fail $_.Exception.Message }
    Complete-VsRun $false $_.Exception.Message
    exit 1
}
