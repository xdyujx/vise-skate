# Progress events of setup.ps1: one function set, two renderings. Dot-source it.
#
# Protocol mode ($env:VISE_SKATE_PROTOCOL = '1'; the setup wizard setup-gui.ps1 sets it): machine-readable lines on
# stdout, one event per line, key=value pairs, values with spaces in double quotes (a " inside a value becomes '):
#   ##VS plan step=<id> n=<1..N> of=<N> title="..." est=<seconds>     the steps this run will go through (sent first)
#   ##VS step=<id> state=start title="..."
#   ##VS progress step=<id> pct=<0-100, or -1 = unknown> msg="..."
#   ##VS step=<id> state=done|skip|fail secs=<seconds> msg="..."
#   ##VS check name="<dependency>" state=ok|warn|fail msg="..."        step 1's per-dependency results
#   ##VS run state=start|done|fail secs=<seconds> msg="..."             the whole run (last line)
# Every other line is ordinary log output. Child tools (the generators, prepare-skate.py) may print
# '##VS progress pct=.. msg=".."' without step=: setup.ps1 passes their lines through Receive-VsChildLine, which adds
# the current step (they print it only when VISE_SKATE_PROGRESS is set, as setup.ps1 does).
#
# Console mode (no protocol): the same events as a text UI: a coloured header per step, Write-Progress bars (overall +
# current step), a tick / cross per step with its time, and a summary table at the end.
# ASCII only in this file (Windows PowerShell 5.1 reads BOM-less scripts as ANSI); glyphs come from [char] codes.

$script:VsUi = @{
    Protocol = ($env:VISE_SKATE_PROTOCOL -eq '1'); Plan = @(); Index = @{}; Current = $null; T0 = $null; RunT0 = $null
    Results = [ordered]@{}; Times = @{}; TimesFile = ''; LastPct = -1.0; LastProgressAt = [datetime]::MinValue
    Counter = $null; CounterSeen = 0; Range = @(0.0, 100.0)
}
# Unicode ticks only on a real console (redirected output and the protocol go through the OEM code page).
$script:VsGlyph = if (-not $script:VsUi.Protocol -and -not [Console]::IsOutputRedirected) {
    @{ Ok = [string][char]0x2713; Fail = [string][char]0x2717; Skip = [string][char]0x2013; Dot = [string][char]0x00B7 }
} else { @{ Ok = '+'; Fail = 'X'; Skip = '-'; Dot = '.' } }

function ConvertTo-VsValue([string]$s) {
    if ($null -eq $s) { return '""' }
    $s = ($s -replace '[\r\n]+', ' ') -replace '"', "'"
    if ($s -match '^[\w.:\\/+-]+$') { $s } else { '"' + $s + '"' }
}
function Write-VsEvent([string]$kind, [System.Collections.Specialized.OrderedDictionary]$kv) {
    $parts = @('##VS')
    if ($kind) { $parts += $kind }
    foreach ($k in $kv.Keys) { $parts += "$k=$(ConvertTo-VsValue "$($kv[$k])")" }
    [Console]::Out.WriteLine(($parts -join ' '))
    [Console]::Out.Flush()
}
function Format-VsDuration([double]$s) {
    if ($s -lt 0) { return '?' }
    if ($s -lt 60) { return ('{0:n0} s' -f $s) }
    if ($s -lt 3600) { return ('{0}:{1:00} min' -f [int][Math]::Floor($s / 60), [int]($s % 60)) }
    return ('{0}:{1:00} h' -f [int][Math]::Floor($s / 3600), [int](($s % 3600) / 60))
}

# $Plan: @( @{ Id = 'deps'; Title = '...'; Est = 5 }, ... ). $TimesFile: per-step durations of earlier runs (JSON),
# used as the estimates when present.
function Initialize-VsUi([object[]]$Plan, [string]$TimesFile = '') {
    $script:VsUi.TimesFile = $TimesFile
    if ($TimesFile -and (Test-Path -LiteralPath $TimesFile)) {
        try { $j = Get-Content -Raw -LiteralPath $TimesFile | ConvertFrom-Json; foreach ($p in $j.PSObject.Properties) { $script:VsUi.Times[$p.Name] = [double]$p.Value } } catch { }
    }
    $script:VsUi.Plan = @($Plan | ForEach-Object {
        $est = if ($script:VsUi.Times.ContainsKey($_.Id)) { [Math]::Max(1, $script:VsUi.Times[$_.Id]) } else { $_.Est }
        [pscustomobject]@{ Id = $_.Id; Title = $_.Title; Est = [double]$est }
    })
    $i = 0
    foreach ($p in $script:VsUi.Plan) { $script:VsUi.Index[$p.Id] = $i++ }
    $script:VsUi.RunT0 = Get-Date
    $n = $script:VsUi.Plan.Count
    if ($script:VsUi.Protocol) {
        $i = 0
        foreach ($p in $script:VsUi.Plan) { $i++; Write-VsEvent 'plan' ([ordered]@{ step = $p.Id; n = $i; of = $n; title = $p.Title; est = [int]$p.Est }) }
        Write-VsEvent 'run' ([ordered]@{ state = 'start' })
    } else {
        $total = ($script:VsUi.Plan | Measure-Object Est -Sum).Sum
        Write-Host ''
        Write-Host '  vise-skate setup ' -ForegroundColor Black -BackgroundColor DarkCyan -NoNewline
        Write-Host ("  {0} steps, about {1} (estimate)" -f $n, (Format-VsDuration $total)) -ForegroundColor DarkGray
    }
}
function Get-VsOverallPct([double]$curPct = 0) {
    $all = ($script:VsUi.Plan | Measure-Object Est -Sum).Sum
    if (-not $all) { return 0 }
    $done = 0.0
    foreach ($p in $script:VsUi.Plan) {
        if ($script:VsUi.Results.Contains($p.Id)) { $done += $p.Est }
        elseif ($script:VsUi.Current -and $p.Id -eq $script:VsUi.Current.Id) { $done += $p.Est * [Math]::Max(0, $curPct) / 100 }
    }
    [Math]::Min(100, 100 * $done / $all)
}
function Start-VsStep([string]$Id) {
    $p = $script:VsUi.Plan | Where-Object { $_.Id -eq $Id } | Select-Object -First 1
    if (-not $p) { $p = [pscustomobject]@{ Id = $Id; Title = $Id; Est = 10 } }
    $script:VsUi.Current = $p; $script:VsUi.T0 = Get-Date; $script:VsUi.LastPct = -1.0; $script:VsUi.Counter = $null
    $script:VsUi.Range = @(0.0, 100.0)
    if ($script:VsUi.Protocol) { Write-VsEvent '' ([ordered]@{ step = $Id; state = 'start'; title = $p.Title }); return }
    $n = $script:VsUi.Index[$Id] + 1; $of = $script:VsUi.Plan.Count
    Write-Host ''
    Write-Host (' {0,2}/{1} ' -f $n, $of) -ForegroundColor Black -BackgroundColor Cyan -NoNewline
    Write-Host " $($p.Title)" -ForegroundColor Cyan -NoNewline
    Write-Host ("   ~{0}" -f (Format-VsDuration $p.Est)) -ForegroundColor DarkGray
    Write-Progress -Id 1 -Activity 'vise-skate setup' -Status ("step $n/${of}: $($p.Title)") -PercentComplete (Get-VsOverallPct 0)
    Write-Progress -Id 2 -ParentId 1 -Activity $p.Title -Status 'starting' -PercentComplete 0
}
# Progress of the current step: $Pct 0-100, or -1 when unknown (only the message changes).
function Write-VsProgress([double]$Pct, [string]$Msg = '') {
    $cur = $script:VsUi.Current
    if (-not $cur) { return }
    $now = Get-Date
    # throttle: at most ~5 updates a second unless the percentage moved by a whole point
    if (($now - $script:VsUi.LastProgressAt).TotalMilliseconds -lt 200 -and [Math]::Abs($Pct - $script:VsUi.LastPct) -lt 1) { return }
    $script:VsUi.LastProgressAt = $now
    if ($Pct -ge 0) { $script:VsUi.LastPct = [Math]::Min(100, $Pct) }
    if ($script:VsUi.Protocol) { Write-VsEvent 'progress' ([ordered]@{ step = $cur.Id; pct = ('{0:0.0}' -f $Pct); msg = $Msg }); return }
    $p = [Math]::Max(0, $script:VsUi.LastPct)
    $status = if ($Msg) { $Msg } else { 'working' }
    if ($status.Length -gt 90) { $status = $status.Substring(0, 87) + '...' }
    Write-Progress -Id 2 -ParentId 1 -Activity $cur.Title -Status $status -PercentComplete ([int]$p)
    Write-Progress -Id 1 -Activity 'vise-skate setup' -Status ("step $($script:VsUi.Index[$cur.Id] + 1)/$($script:VsUi.Plan.Count): $($cur.Title)") -PercentComplete (Get-VsOverallPct $p)
}
# Count child output lines matching $Pattern as progress against $Total (cargo 'Compiling' lines, MSBuild sources).
function Set-VsLineCounter([string]$Pattern, [int]$Total, [string]$Label = '') {
    $script:VsUi.Counter = @{ Pattern = $Pattern; Total = [Math]::Max(1, $Total); Label = $Label }; $script:VsUi.CounterSeen = 0
}
# Child progress (0-100) and the line counter map into [$Lo, $Hi] of the current step (a step made of phases).
function Set-VsProgressRange([double]$Lo, [double]$Hi) { $script:VsUi.Range = @($Lo, $Hi) }
function End-VsStep([ValidateSet('done', 'skip', 'fail')][string]$State, [string]$Msg = '', [string]$Id = '') {
    $cur = if ($Id) { $script:VsUi.Plan | Where-Object { $_.Id -eq $Id } | Select-Object -First 1 } else { $script:VsUi.Current }
    if (-not $cur) { return }
    $secs = if ($script:VsUi.Current -and $cur.Id -eq $script:VsUi.Current.Id -and $script:VsUi.T0) { ((Get-Date) - $script:VsUi.T0).TotalSeconds } else { 0 }
    $script:VsUi.Results[$cur.Id] = [pscustomobject]@{ Id = $cur.Id; Title = $cur.Title; State = $State; Secs = $secs; Msg = $Msg }
    if ($script:VsUi.Current -and $cur.Id -eq $script:VsUi.Current.Id) { $script:VsUi.Current = $null; $script:VsUi.Counter = $null }
    if ($State -eq 'done' -and $script:VsUi.TimesFile -and $secs -ge 1) {
        $script:VsUi.Times[$cur.Id] = [Math]::Round($secs, 1)
        try {
            New-Item -ItemType Directory -Force (Split-Path $script:VsUi.TimesFile) | Out-Null
            ([pscustomobject]$script:VsUi.Times | ConvertTo-Json) | Set-Content -LiteralPath $script:VsUi.TimesFile -Encoding ASCII
        } catch { }
    }
    if ($script:VsUi.Protocol) { Write-VsEvent '' ([ordered]@{ step = $cur.Id; state = $State; secs = ('{0:0.0}' -f $secs); msg = $Msg }); return }
    Write-Progress -Id 2 -ParentId 1 -Activity $cur.Title -Completed
    switch ($State) {
        'done' { Write-Host ("  {0} {1}" -f $script:VsGlyph.Ok, $cur.Title) -ForegroundColor Green -NoNewline; Write-Host ("  {0}{1}" -f (Format-VsDuration $secs), $(if ($Msg) { "  $Msg" })) -ForegroundColor DarkGray }
        'skip' { Write-Host ("  {0} {1}: skipped" -f $script:VsGlyph.Skip, $cur.Title) -ForegroundColor DarkGray -NoNewline; Write-Host $(if ($Msg) { " ($Msg)" } else { '' }) -ForegroundColor DarkGray }
        'fail' { Write-Host ("  {0} {1} failed after {2}: {3}" -f $script:VsGlyph.Fail, $cur.Title, (Format-VsDuration $secs), $Msg) -ForegroundColor Red }
    }
}
# A dependency result of step 1.
function Write-VsCheck([string]$Name, [ValidateSet('ok', 'warn', 'fail')][string]$State, [string]$Msg) {
    if ($script:VsUi.Protocol) { Write-VsEvent 'check' ([ordered]@{ name = $Name; state = $State; msg = $Msg }) }
    switch ($State) {
        'ok'   { Write-Host ("    {0} {1,-11}" -f $script:VsGlyph.Ok, $Name) -ForegroundColor Green -NoNewline; Write-Host " $Msg" }
        'warn' { Write-Host ("    ! {0,-11}" -f $Name) -ForegroundColor Yellow -NoNewline; Write-Host " $Msg" -ForegroundColor Yellow }
        'fail' { Write-Host ("    {0} {1,-11}" -f $script:VsGlyph.Fail, $Name) -ForegroundColor Red -NoNewline; Write-Host " $Msg" -ForegroundColor Red }
    }
}
# One line of a child tool's output: '##VS progress' lines become progress of the current step, other lines are
# logged (indented) and fed to the line counter.
function Receive-VsChildLine([string]$Line) {
    if ($Line.StartsWith('##VS ')) {
        if ($Line -match '^##VS progress\b') {
            $pct = if ($Line -match '\bpct=(-?[\d.]+)') { [double]$Matches[1] } else { -1 }
            $msg = if ($Line -match '\bmsg="([^"]*)"') { $Matches[1] } elseif ($Line -match '\bmsg=(\S+)') { $Matches[1] } else { '' }
            if ($pct -ge 0) { $r = $script:VsUi.Range; $pct = $r[0] + ($r[1] - $r[0]) * [Math]::Min(100, $pct) / 100 }
            Write-VsProgress $pct $msg
        } elseif ($script:VsUi.Protocol) { [Console]::Out.WriteLine($Line) }
        return
    }
    Write-Host "    $Line"
    $c = $script:VsUi.Counter
    if ($c -and $Line -match $c.Pattern) {
        $script:VsUi.CounterSeen++
        $r = $script:VsUi.Range
        $pct = $r[0] + ($r[1] - $r[0]) * [Math]::Min(0.99, $script:VsUi.CounterSeen / $c.Total)
        Write-VsProgress $pct ("{0} {1}/{2}: {3}" -f $c.Label, $script:VsUi.CounterSeen, $c.Total, $Line.Trim())
    }
}
function Complete-VsRun([bool]$Ok, [string]$Msg = '') {
    $secs = ((Get-Date) - $script:VsUi.RunT0).TotalSeconds
    if ($script:VsUi.Protocol) { Write-VsEvent 'run' ([ordered]@{ state = $(if ($Ok) { 'done' } else { 'fail' }); secs = ('{0:0.0}' -f $secs); msg = $Msg }); return }
    Write-Progress -Id 2 -ParentId 1 -Activity ' ' -Completed
    Write-Progress -Id 1 -Activity 'vise-skate setup' -Completed
    Write-Host ''
    Write-Host '  Summary' -ForegroundColor Cyan
    foreach ($p in $script:VsUi.Plan) {
        $r = $script:VsUi.Results[$p.Id]
        if (-not $r) { Write-Host ("    {0} {1,-38} not run" -f $script:VsGlyph.Dot, $p.Title) -ForegroundColor DarkGray; continue }
        switch ($r.State) {
            'done' { Write-Host ("    {0} {1,-38} {2,9}" -f $script:VsGlyph.Ok, $p.Title, (Format-VsDuration $r.Secs)) -ForegroundColor Green }
            'skip' { Write-Host ("    {0} {1,-38} {2,9}  {3}" -f $script:VsGlyph.Skip, $p.Title, 'skipped', $r.Msg) -ForegroundColor DarkGray }
            'fail' { Write-Host ("    {0} {1,-38} {2,9}  {3}" -f $script:VsGlyph.Fail, $p.Title, 'FAILED', $r.Msg) -ForegroundColor Red }
        }
    }
    $line = if ($Ok) { "  $($script:VsGlyph.Ok) Done in $(Format-VsDuration $secs)" } else { "  $($script:VsGlyph.Fail) Stopped after $(Format-VsDuration $secs)" }
    Write-Host $line -ForegroundColor $(if ($Ok) { 'Green' } else { 'Red' }) -NoNewline
    Write-Host $(if ($Msg) { ": $Msg" } else { '' })
}
