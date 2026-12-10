<#
.SYNOPSIS
  Drives the running game through vise-skate's test bridge (\\.\pipe\vise-skate-test; ini test_bridge=1).

.DESCRIPTION
  -Send '<json>'          one command, prints the reply (exit 1 when ok is false)
  -Run <scenario.json>    runs a scenario: prints a pass/fail table, exit 1 on any failure
  -Screenshot <file.png>  captures the game window from the screen (no bridge needed)
  Commands and the scenario format: docs/test-bridge.md. PowerShell 5.1, nothing to install.

.EXAMPLE
  .\vise-test-bridge.ps1 -Send '{"cmd":"state"}'
  .\vise-test-bridge.ps1 -Run ..\..\tests\scenarios\gun_aim.json
#>
param(
    [string]$Send,
    [string]$Run,
    [string]$Screenshot,
    [string]$Pipe = 'vise-skate-test',
    [int]$ConnectMs = 3000,
    [string]$Log = (Join-Path $env:LOCALAPPDATA 'CNF-Larp-Community\bin\vise.log')
)
$ErrorActionPreference = 'Stop'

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
    $proc = Get-Process -Name 'larp', 'game_scarlett_master' -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
    if (-not $proc) { throw 'no game window (larp / game_scarlett_master) found' }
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

# One expectation: a literal (equal) or {"eq"|"ne"|"gt"|"ge"|"lt"|"le"|"match": value}.
function Test-Value($actual, $want) {
    if ($want -is [System.Management.Automation.PSCustomObject]) {
        foreach ($p in $want.PSObject.Properties) {
            $v = $p.Value
            $ok = switch ($p.Name) {
                'eq' { $actual -eq $v } 'ne' { $actual -ne $v }
                'gt' { [double]$actual -gt $v } 'ge' { [double]$actual -ge $v }
                'lt' { [double]$actual -lt $v } 'le' { [double]$actual -le $v }
                'match' { "$actual" -match $v }
                default { throw "unknown operator '$($p.Name)'" }
            }
            if (-not $ok) { return $false }
        }
        return $true
    }
    return $actual -eq $want
}

function Get-LogAfter([string]$marker) {
    if (-not (Test-Path -LiteralPath $Log)) { return @() }
    # the game keeps vise.log open: read it shared
    $fs = [System.IO.File]::Open($Log, 'Open', 'Read', 'ReadWrite, Delete')
    try { $lines = (New-Object System.IO.StreamReader($fs)).ReadToEnd() -split "`r?`n" } finally { $fs.Dispose() }
    $at = -1
    for ($i = $lines.Count - 1; $i -ge 0; --$i) { if ($lines[$i].Contains($marker)) { $at = $i; break } }
    if ($at -lt 0) { return $null }
    if ($at -ge $lines.Count - 1) { return , @() }
    , $lines[($at + 1)..($lines.Count - 1)]
}

if ($Screenshot) { Save-GameScreenshot $Screenshot; exit 0 }

if ($Send) {
    $b = Open-Bridge
    try { $reply = Invoke-Bridge $b $Send } finally { $b.Pipe.Dispose() }
    $reply
    if (-not ($reply | ConvertFrom-Json).ok) { exit 1 }
    exit 0
}

if (-not $Run) { Get-Help $PSCommandPath -Detailed; exit 2 }

$sc = Get-Content -LiteralPath $Run -Raw | ConvertFrom-Json
$name = if ($sc.name) { $sc.name } else { [IO.Path]::GetFileNameWithoutExtension($Run) }
$marker = "scenario $name $(Get-Date -Format 'yyyyMMdd-HHmmss')-$([guid]::NewGuid().ToString('N').Substring(0, 6))"
$results = New-Object System.Collections.ArrayList
function Add-Result($step, $what, [bool]$pass, $detail) {
    [void]$results.Add([pscustomobject]@{ Step = $step; Check = $what; Result = $(if ($pass) { 'PASS' } else { 'FAIL' }); Detail = $detail })
}

$b = Open-Bridge
try {
    $r = Invoke-Bridge $b (@{ cmd = 'mark'; text = $marker } | ConvertTo-Json -Compress)
    Add-Result 0 'mark' (($r | ConvertFrom-Json).ok) $marker
    $n = 0
    foreach ($s in $sc.steps) {
        ++$n
        $label = if ($s.label) { $s.label } else { '' }
        if ($null -ne $s.wait_ms) { Start-Sleep -Milliseconds ([int]$s.wait_ms); continue }
        if ($s.screenshot) {
            try { Add-Result $n "screenshot $label" $true (Save-GameScreenshot $s.screenshot) } catch { Add-Result $n "screenshot $label" $false $_.Exception.Message }
            continue
        }
        if ($s.send) {
            $reply = Invoke-Bridge $b ($s.send | ConvertTo-Json -Compress -Depth 10)
            $ok = ($reply | ConvertFrom-Json).ok
            # commands only fail the run when they fail (ok false); their replies are printed for failures only
            if (-not $ok) { Add-Result $n "send $($s.send.cmd) $label" $false $reply }
            continue
        }
        if ($s.expect) {
            $until = (Get-Date).AddMilliseconds([int]$(if ($s.within_ms) { $s.within_ms } else { 0 }))
            do {
                $st = Invoke-Bridge $b '{"cmd":"state"}' | ConvertFrom-Json
                $bad = @(foreach ($p in $s.expect.PSObject.Properties) {
                        if (-not (Test-Value $st.($p.Name) $p.Value)) { "$($p.Name)=$($st.($p.Name)) (want $($p.Value | ConvertTo-Json -Compress))" }
                    })
                if (-not $bad.Count -or (Get-Date) -ge $until) { break }
                Start-Sleep -Milliseconds 100
            } while ($true)
            $want = ($s.expect | ConvertTo-Json -Compress)
            Add-Result $n "expect $label $want" (-not $bad.Count) $(if ($bad.Count) { $bad -join '; ' } else { 'ok' })
            continue
        }
        if ($s.record) {  # no check: shows state fields in the table
            $st = Invoke-Bridge $b '{"cmd":"state"}' | ConvertFrom-Json
            Add-Result $n "record $label" ([bool]$st.ok) (($s.record | ForEach-Object { "$_=$($st.$_)" }) -join ', ')
            continue
        }
        Add-Result $n 'step' $false "unknown step: $($s | ConvertTo-Json -Compress)"
    }
    [void](Invoke-Bridge $b '{"cmd":"pad_clear"}')
} catch {
    Add-Result 'x' 'bridge' $false $_.Exception.Message
} finally { $b.Pipe.Dispose() }

# log checks on the vise.log lines after this run's mark: {"pattern": regex, "min": n, "max": n}
Start-Sleep -Milliseconds 300  # VISE flushes its log asynchronously
$after = Get-LogAfter $marker
foreach ($c in $sc.log) {
    if ($null -eq $after) { Add-Result 'log' $c.pattern $false "mark not found in $Log"; continue }
    $hits = @($after | Where-Object { $_ -match $c.pattern })
    $pass = ($null -eq $c.min -or $hits.Count -ge $c.min) -and ($null -eq $c.max -or $hits.Count -le $c.max)
    $range = "$(if ($null -ne $c.min) { "min $($c.min)" }) $(if ($null -ne $c.max) { "max $($c.max)" })".Trim()
    $first = if ($hits.Count) { $hits[0].Substring(0, [Math]::Min(120, $hits[0].Length)) } else { '' }
    Add-Result 'log' "/$($c.pattern)/ $range" $pass "$($hits.Count) lines $first"
}

$results | Format-Table -AutoSize -Wrap | Out-String -Width 220
$failed = @($results | Where-Object Result -eq 'FAIL').Count
"$name : $($results.Count - $failed) passed, $failed failed"
if ($failed) { exit 1 }
exit 0
