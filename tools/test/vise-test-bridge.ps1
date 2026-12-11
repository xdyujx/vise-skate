<#
.SYNOPSIS
  Drives the running game through vise-skate's test bridge (\\.\pipe\vise-skate-test; ini test_bridge=1).

.DESCRIPTION
  run <scenario.json>              runs a scenario: per-step pass/fail table, exit 1 on any failure
  state [field ...]                prints the state (all fields, or the named ones)
  native <hash> ['<args json>']    calls a native, e.g. native 0x030EFF3E882056A7  (args: docs/testing.md)
  pad <A,LB,...|-> [ms] [lx] [ly]  virtual pad for ms (default 100); or pad '<json>' with the full pad command
  teleport <name> | teleport <x> <y> <z> [heading_deg]
  skate on|off
  send '<json>'                    any command, prints the reply
  screenshot <file.png>            captures the game window (no bridge needed)
  Exit code 1 when a reply has ok=false or a scenario step fails. Docs: docs/testing.md. PowerShell 5.1.

.EXAMPLE
  .\vise-test-bridge.ps1 state skate speed frozen
  .\vise-test-bridge.ps1 pad A 250 0 1
  .\vise-test-bridge.ps1 run ..\..\tests\scenarios\airport_ride.json
#>
param(
    [Parameter(Position = 0)][string]$Verb,
    [Parameter(Position = 1, ValueFromRemainingArguments = $true)][string[]]$Rest,
    [string]$Pipe = 'vise-skate-test',
    [int]$ConnectMs = 3000,
    [string]$Log = ''
)
$ErrorActionPreference = 'Stop'
if (-not $Log) {  # default: vise.log in the VISE folder of setup.config.ps1 (VisePath)
    . (Join-Path $PSScriptRoot '..\skate-config.ps1')
    $Log = Join-Path (Get-SkateConfig (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path).VisePath 'vise.log'
}
$Rest = @($Rest | Where-Object { $null -ne $_ })

function Open-Bridge {
    $p = New-Object System.IO.Pipes.NamedPipeClientStream('.', $Pipe, [System.IO.Pipes.PipeDirection]::InOut)
    try { $p.Connect($ConnectMs) } catch { throw "test bridge not reachable (\\.\pipe\$Pipe): game not running, or vise-skate.ini test_bridge is not 1" }
    $enc = New-Object System.Text.UTF8Encoding($false)
    $w = New-Object System.IO.StreamWriter($p, $enc)
    $w.AutoFlush = $true
    @{ Pipe = $p; W = $w; R = (New-Object System.IO.StreamReader($p, $enc)) }
}

function Invoke-Bridge($b, [string]$json) {
    $b.W.WriteLine(($json -replace "[`r`n]", ' '))
    $line = $b.R.ReadLine()
    if ($null -eq $line) { throw 'the bridge closed the connection' }
    $line
}

function ConvertTo-Cmd($o) { $o | ConvertTo-Json -Compress -Depth 10 }

function Save-GameScreenshot([string]$path) {
    # shortcut: copies the window's screen area (borderless / windowed, visible, not covered); exclusive fullscreen or a
    # minimised window gives black or wrong pixels. Upgrade to DXGI duplication if that matters.
    Add-Type -AssemblyName System.Drawing
    if (-not ('VtbWin' -as [type])) {
        Add-Type @'
using System; using System.Runtime.InteropServices;
public static class VtbWin {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
}
'@
    }
    [void][VtbWin]::SetProcessDPIAware()
    # the game window: a windowed process with vise_core.dll beside its exe (any runtime)
    $proc = Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 -and $_.Path -and (Test-Path -LiteralPath (Join-Path (Split-Path $_.Path) 'vise_core.dll')) } | Select-Object -First 1
    if (-not $proc) { throw 'no game window found (a windowed program with vise_core.dll beside it)' }
    $h = $proc.MainWindowHandle
    $r = New-Object VtbWin+RECT
    [void][VtbWin]::GetClientRect($h, [ref]$r)
    $o = New-Object VtbWin+POINT
    [void][VtbWin]::ClientToScreen($h, [ref]$o)
    if ($r.R -le 0 -or $r.B -le 0) { throw 'the game window has no client area (minimised?)' }
    $bmp = New-Object System.Drawing.Bitmap($r.R, $r.B)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($o.X, $o.Y, 0, 0, $bmp.Size)
    $full = [System.IO.Path]::GetFullPath($path)
    $bmp.Save($full, [System.Drawing.Imaging.ImageFormat]::Png)
    $g.Dispose(); $bmp.Dispose()
    $full
}

# ---- ad-hoc subcommands -------------------------------------------------------------------------------------------

function Send-One([string]$json) {
    $b = Open-Bridge
    try { $reply = Invoke-Bridge $b $json } finally { $b.Pipe.Dispose() }
    $reply
    if (-not ($reply | ConvertFrom-Json).ok) { exit 1 }
    exit 0
}

switch ($Verb) {
    'send' { Send-One $Rest[0] }
    'screenshot' { Save-GameScreenshot $Rest[0]; exit 0 }
    'skate' { Send-One (ConvertTo-Cmd @{ cmd = 'skate'; to = $Rest[0] }) }
    'teleport' {
        if ($Rest.Count -ge 3) {
            $c = @{ cmd = 'teleport'; x = [double]$Rest[0]; y = [double]$Rest[1]; z = [double]$Rest[2] }
            if ($Rest.Count -ge 4) { $c.heading_deg = [double]$Rest[3] }
            Send-One (ConvertTo-Cmd $c)
        }
        Send-One (ConvertTo-Cmd @{ cmd = 'teleport'; name = ($Rest -join ' ') })
    }
    'native' {
        $c = @{ cmd = 'native'; hash = $Rest[0] }
        if ($Rest.Count -ge 2) { $c.args = @($Rest[1] | ConvertFrom-Json) }
        Send-One (ConvertTo-Cmd $c)
    }
    'pad' {
        if ($Rest.Count -and $Rest[0].TrimStart().StartsWith('{')) {
            $c = $Rest[0] | ConvertFrom-Json
            $c | Add-Member -Force cmd 'pad'
            Send-One (ConvertTo-Cmd $c)
        }
        $c = @{ cmd = 'pad'; buttons = @(if ($Rest.Count -and $Rest[0] -ne '-') { $Rest[0] -split ',' }) }
        if ($Rest.Count -ge 2) { $c.ms = [int]$Rest[1] }
        if ($Rest.Count -ge 3) { $c.lx = [double]$Rest[2] }
        if ($Rest.Count -ge 4) { $c.ly = [double]$Rest[3] }
        Send-One (ConvertTo-Cmd $c)
    }
    'state' {
        $b = Open-Bridge
        try { $st = Invoke-Bridge $b '{"cmd":"state"}' | ConvertFrom-Json } finally { $b.Pipe.Dispose() }
        if ($Rest.Count) { $st | Select-Object $Rest | Format-List | Out-String -Width 200 } else { $st | Format-List | Out-String -Width 200 }
        if (-not $st.ok) { exit 1 }
        exit 0
    }
    'run' { $Run = $Rest[0] }
    default { Get-Help $PSCommandPath -Detailed; exit 2 }
}

# ---- scenarios ----------------------------------------------------------------------------------------------------

$saved = @{}

# A state field, or a pseudo-field: "dist:<save>" = flat metres from the saved state's x, y.
function Get-Field($st, [string]$name) {
    if ($name.StartsWith('dist:')) {
        $s = $saved[$name.Substring(5)]
        if (-not $s) { throw "no saved state '$($name.Substring(5))'" }
        return [Math]::Sqrt([Math]::Pow($st.x - $s.x, 2) + [Math]::Pow($st.y - $s.y, 2))
    }
    $st.$name
}

# "$<save>.<field>" in an expected value = that field of a saved state.
function Resolve-Want($v) {
    if ($v -is [string] -and $v -match '^\$(\w+)\.(\w+)$') {
        if (-not $saved[$Matches[1]]) { throw "no saved state '$($Matches[1])'" }
        return $saved[$Matches[1]].($Matches[2])
    }
    $v
}

# One expectation: a literal (equal) or {"eq"|"ne"|"gt"|"ge"|"lt"|"le"|"match": v, "near": [v, tolerance]}.
function Test-Value($actual, $want) {
    if ($want -is [System.Management.Automation.PSCustomObject]) {
        foreach ($p in $want.PSObject.Properties) {
            if ($p.Name -eq 'near') {
                $ok = [Math]::Abs([double]$actual - [double](Resolve-Want $p.Value[0])) -le [double]$p.Value[1]
            } else {
                $v = Resolve-Want $p.Value
                $ok = switch ($p.Name) {
                    'eq' { $actual -eq $v } 'ne' { $actual -ne $v }
                    'gt' { [double]$actual -gt $v } 'ge' { [double]$actual -ge $v }
                    'lt' { [double]$actual -lt $v } 'le' { [double]$actual -le $v }
                    'match' { "$actual" -match $v }
                    default { throw "unknown operator '$($p.Name)'" }
                }
            }
            if (-not $ok) { return $false }
        }
        return $true
    }
    return $actual -eq (Resolve-Want $want)
}

function Get-LogAfter([string]$marker) {
    if (-not (Test-Path -LiteralPath $Log)) { return $null }
    # the game keeps vise.log open: read it shared
    $fs = [System.IO.File]::Open($Log, 'Open', 'Read', 'ReadWrite, Delete')
    try { $lines = (New-Object System.IO.StreamReader($fs)).ReadToEnd() -split "`r?`n" } finally { $fs.Dispose() }
    $at = -1
    for ($i = $lines.Count - 1; $i -ge 0; --$i) { if ($lines[$i].Contains($marker)) { $at = $i; break } }
    if ($at -lt 0) { return $null }
    if ($at -ge $lines.Count - 1) { return , @() }
    , $lines[($at + 1)..($lines.Count - 1)]
}

$sc = Get-Content -LiteralPath $Run -Raw | ConvertFrom-Json
$name = if ($sc.name) { $sc.name } else { [IO.Path]::GetFileNameWithoutExtension($Run) }
$marker = "scenario $name $(Get-Date -Format 'yyyyMMdd-HHmmss')-$([guid]::NewGuid().ToString('N').Substring(0, 6))"
$results = New-Object System.Collections.ArrayList
function Add-Result($step, $what, [bool]$pass, $detail) {
    [void]$results.Add([pscustomobject]@{ Step = $step; Check = $what; Result = $(if ($pass) { 'PASS' } else { 'FAIL' }); Detail = $detail })
    $pass
}

# Runs one step; returns $false when it failed.
function Invoke-Step($b, $s, $n) {
    $label = if ($s.label) { " $($s.label)" } else { '' }
    if ($s.if) {  # runs the step only when the state matches (same checks as expect, no waiting)
        $st = Invoke-Bridge $b '{"cmd":"state"}' | ConvertFrom-Json
        foreach ($p in $s.if.PSObject.Properties) { if (-not (Test-Value (Get-Field $st $p.Name) $p.Value)) { return $true } }
    }
    if ($null -ne $s.wait_ms) { Start-Sleep -Milliseconds ([int]$s.wait_ms); return $true }
    if ($s.screenshot) {
        try { return Add-Result $n "screenshot$label" $true (Save-GameScreenshot $s.screenshot) } catch { return Add-Result $n "screenshot$label" $false $_.Exception.Message }
    }
    if ($s.log_mark) { $s = [pscustomobject]@{ send = @{ cmd = 'mark'; text = $s.log_mark } } }
    if ($s.pad) {  # holds the virtual pad for its ms, then goes on
        $c = $s.pad.PSObject.Copy()
        $c | Add-Member -Force cmd 'pad'
        $reply = Invoke-Bridge $b (ConvertTo-Cmd $c)
        if (-not ($reply | ConvertFrom-Json).ok) { return Add-Result $n "pad$label" $false $reply }
        Start-Sleep -Milliseconds ([int]$(if ($s.pad.ms) { $s.pad.ms } else { 100 }))
        return $true
    }
    if ($s.send) {
        $reply = Invoke-Bridge $b (ConvertTo-Cmd $s.send)
        $ok = ($reply | ConvertFrom-Json).ok
        # commands only show in the table when they fail (ok false)
        if (-not $ok) { return Add-Result $n "send $($s.send.cmd)$label" $false $reply }
        return $true
    }
    if ($s.save) {
        $saved[$s.save] = Invoke-Bridge $b '{"cmd":"state"}' | ConvertFrom-Json
        return $true
    }
    if ($s.expect) {
        $until = (Get-Date).AddMilliseconds([int]$(if ($s.within_ms) { $s.within_ms } else { 0 }))
        do {
            $st = Invoke-Bridge $b '{"cmd":"state"}' | ConvertFrom-Json
            $bad = @(foreach ($p in $s.expect.PSObject.Properties) {
                    $a = Get-Field $st $p.Name
                    if (-not (Test-Value $a $p.Value)) { "$($p.Name)=$a (want $(ConvertTo-Cmd $p.Value))" }
                })
            if (-not $bad.Count -or (Get-Date) -ge $until) { break }
            Start-Sleep -Milliseconds 100
        } while ($true)
        $ok = Add-Result $n "expect$label $(ConvertTo-Cmd $s.expect)" (-not $bad.Count) $(if ($bad.Count) { $bad -join '; ' } else { 'ok' })
        if ($s.record) { [void]$results.Add([pscustomobject]@{ Step = $n; Check = '  state'; Result = ''; Detail = (($s.record | ForEach-Object { "$_=$(Get-Field $st $_)" }) -join ', ') }) }
        return $ok
    }
    if ($s.record) {  # no check: shows state fields in the table
        $st = Invoke-Bridge $b '{"cmd":"state"}' | ConvertFrom-Json
        return Add-Result $n "record$label" ([bool]$st.ok) (($s.record | ForEach-Object { "$_=$(Get-Field $st $_)" }) -join ', ')
    }
    Add-Result $n 'step' $false "unknown step: $(ConvertTo-Cmd $s)"
}

$b = Open-Bridge
try {
    $r = Invoke-Bridge $b (ConvertTo-Cmd @{ cmd = 'mark'; text = $marker })
    [void](Add-Result 0 'mark' (($r | ConvertFrom-Json).ok) $marker)
    $n = 0
    foreach ($s in $sc.steps) {
        ++$n
        if (-not (Invoke-Step $b $s $n) -and $s.required) {
            [void](Add-Result $n 'required step failed' $false 'remaining steps skipped; cleanup runs')
            break
        }
    }
    $n = 0
    foreach ($s in $sc.cleanup) { ++$n; [void](Invoke-Step $b $s "c$n") }
    [void](Invoke-Bridge $b '{"cmd":"pad_clear"}')
} catch {
    [void](Add-Result 'x' 'bridge' $false $_.Exception.Message)
} finally { $b.Pipe.Dispose() }

# log checks on the vise.log lines after this run's mark: {"pattern": regex, "min": n, "max": n, "show": n}
Start-Sleep -Milliseconds 300  # VISE flushes its log asynchronously
$after = Get-LogAfter $marker
foreach ($c in $sc.log) {
    if ($null -eq $after) { [void](Add-Result 'log' $c.pattern $false "mark not found in $Log"); continue }
    $hits = @($after | Where-Object { $_ -match $c.pattern })
    $pass = ($null -eq $c.min -or $hits.Count -ge $c.min) -and ($null -eq $c.max -or $hits.Count -le $c.max)
    $range = "$(if ($null -ne $c.min) { "min $($c.min)" }) $(if ($null -ne $c.max) { "max $($c.max)" })".Trim()
    $show = [Math]::Max(1, [int]$(if ($c.show) { $c.show } else { 1 }))
    $first = ($hits | Select-Object -First $show | ForEach-Object { $_.Substring(0, [Math]::Min(160, $_.Length)) }) -join ' | '
    [void](Add-Result 'log' "/$($c.pattern)/ $range" $pass "$($hits.Count) lines $first")
}

$results | Format-Table -AutoSize -Wrap | Out-String -Width 220
$failed = @($results | Where-Object Result -eq 'FAIL').Count
"$name : $(@($results | Where-Object Result -eq 'PASS').Count) passed, $failed failed"
if ($failed) { exit 1 }
exit 0
