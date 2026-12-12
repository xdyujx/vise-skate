# Self-check of tools\log-slice.ps1 on a temp VISE folder (never touches a real game): .\tools\test\log-slice-selftest.ps1
$ErrorActionPreference = 'Stop'
$slice = Join-Path (Split-Path $PSScriptRoot -Parent) 'log-slice.ps1'
$t = Join-Path ([IO.Path]::GetTempPath()) "logslice-$([guid]::NewGuid().ToString('N'))"
$v = "$t\vise"; $out = "$t\out\a"; $log = "$v\vise.log"
New-Item -ItemType Directory -Force "$v\plugins\skate" | Out-Null
function Check($c, $m) { if (-not $c) { throw "FAIL: $m" }; Write-Host "ok   $m" }
function Slice([switch]$All) { if ($All) { & $slice -Out $out -VisePath $v -All *>$null } else { & $slice -Out $out -VisePath $v *>$null } }
function Got { if (Test-Path "$out\vise.log") { [IO.File]::ReadAllText("$out\vise.log") } else { '' } }
try {
    [IO.File]::WriteAllText($log, ("line1`nline2`n" + ('x' * 300) + "`nhalf"))
    Slice; Check ((Got) -eq ("line1`nline2`n" + ('x' * 300) + "`n")) 'first slice copies whole lines, holds back the half line'
    Slice; Check ((Got).Length -eq 313) 'second slice with no change copies nothing'
    Add-Content $log "-done`nline4`n" -NoNewline
    Slice; Check ((Got).EndsWith("half-done`nline4`n")) 'next slice completes the held-back line and adds the new ones'
    $before = (Got).Length
    & $slice -Peek -Out $out -VisePath $v *>$null; Check ((Got).Length -eq $before) '-Peek copies nothing'
    [IO.File]::WriteAllText($log, "new game`n")   # shrank
    Slice; Check ((Got).EndsWith("new game`n")) 'shrunk file restarts from 0'
    [IO.File]::WriteAllText($log, ("Y" * 400) + "`n")   # same creation time, longer, different start
    Slice; Check ((Got).EndsWith(("Y" * 400) + "`n")) 'rewritten (not shrunk) file restarts from 0'
    # same name, same creation time, same size and same first 4 KiB, longer than the bookmark: only the tail differs
    $hdr = ('H' * 5000) + "`n"; [IO.File]::WriteAllText($log, $hdr + ('a' * 300) + "`n"); Slice
    [IO.File]::WriteAllText($log, $hdr + ('b' * 300) + "`nmore`n"); Slice
    Check ((Got).EndsWith(($hdr + ('b' * 300) + "`nmore`n"))) 'rewritten same-name file with an identical header restarts from 0'
    $n = (Got).Length; Add-Content $log "appended`n" -NoNewline; Slice
    Check ((Got).Length -eq $n + 9) 'append-only file keeps its offset (copies only the appended line)'
    Slice -All; Check ((Got).EndsWith([IO.File]::ReadAllText($log))) '-All copies the whole file again'
    Check (Test-Path "$t\out\bookmarks.json") 'bookmark file sits next to the output root'
}
finally { Remove-Item $t -Recurse -Force -ErrorAction SilentlyContinue }
Write-Host 'log-slice self-check passed'
