# Copy only what the VISE / skate logs gained since the last slice, so a log check reads the new part, not the whole file.
#   .\tools\log-slice.ps1 -Out <dir>          copy the bytes added since the bookmark of each log into <dir> (same file names), move the bookmark
#   .\tools\log-slice.ps1 -Out <dir> -All     copy every log whole (the bookmark moves to the end)
#   .\tools\log-slice.ps1 -Peek -Out <dir>    print each log's size and new bytes since the bookmark next to <dir>; copies nothing,
#                                             keeps the bookmark (without -Out there is no bookmark: every log shows from 0)
#   -VisePath <dir> / -Config <file>          VISE folder (default VisePath of setup.config.ps1, as install.ps1)
# Logs (under the VISE folder): vise.log, plugins\skate\skatev-runtime.log, plugins\skate\skate-stats.jsonl,
# plugins\skate\test-phases.log (one line per real install.ps1 copy: time, phase number, sha+branch, files).
# Bookmarks: <parent of -Out>\bookmarks.json, per VISE folder + file: byte offset, creation time, hash of the first and
# of the last 4 KiB before the offset. A file that shrank, was recreated or was rewritten under the same name (a game
# start rewrites vise.log and Windows keeps its creation time) restarts at 0; append-only logs keep their offset.
# Only whole lines are copied (up to the last LF); a half-written last line waits for the next slice. The logs are
# opened with FileShare ReadWrite|Delete, so a running game is never disturbed. Output files are appended to.
param([string]$Out = '', [switch]$All, [switch]$Peek, [string]$VisePath = '', [string]$Config = '')
$ErrorActionPreference = 'Stop'
if (-not $VisePath) {
    . (Join-Path $PSScriptRoot 'skate-config.ps1')
    $VisePath = (Get-SkateConfig (Split-Path $PSScriptRoot -Parent) $Config).VisePath
}
if (-not $VisePath -or -not (Test-Path $VisePath)) { throw "VISE folder not found ('$VisePath'): set VisePath in setup.config.ps1 or pass -VisePath" }
if (-not $Peek -and -not $Out) { throw 'Give -Out <folder> (or -Peek)' }
$vise = (Resolve-Path -LiteralPath $VisePath).Path.TrimEnd('\')
$logs = 'vise.log', 'plugins\skate\skatev-runtime.log', 'plugins\skate\skate-stats.jsonl', 'plugins\skate\test-phases.log'

$bmFile = if ($Out) { Join-Path (Split-Path ([IO.Path]::GetFullPath($Out)) -Parent) 'bookmarks.json' } else { $null }
$bm = @{}
if ($bmFile -and (Test-Path $bmFile)) { foreach ($p in (Get-Content $bmFile -Raw | ConvertFrom-Json).PSObject.Properties) { $bm[$p.Name] = $p.Value } }


function Get-HeadHash($fs, [long]$n) {  # SHA-256 of the first and the last min(n,4096) bytes before offset n
    # Every run starts with the same banner lines, so the head alone cannot tell a rewritten file from the old one; the tail can.
    $k = [int][Math]::Min($n, 4096); $b = New-Object byte[] (2 * $k); $t = 0
    foreach ($pos in 0, ($n - $k)) {
        $fs.Position = $pos; $r = 0
        while ($r -lt $k) { $m = $fs.Read($b, $t + $r, $k - $r); if ($m -le 0) { break }; $r += $m }
        $t += $r
    }
    [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($b, 0, $t))
}

foreach ($rel in $logs) {
    $path = Join-Path $vise $rel
    if (-not (Test-Path $path)) { Write-Host ('{0,-34} missing' -f $rel); continue }
    $key = "$vise|$rel"
    $fs = [IO.File]::Open($path, 'Open', 'Read', 'ReadWrite,Delete')
    try {
        $len = $fs.Length; $created = (Get-Item $path).CreationTimeUtc.Ticks
        $start = 0L; $b = $bm[$key]
        if ($b -and -not $All -and $b.created -eq $created -and $b.offset -le $len -and $b.head -eq (Get-HeadHash $fs $b.offset)) { $start = [long]$b.offset }
        $buf = New-Object byte[] ($len - $start); $fs.Position = $start
        $r = 0; while ($r -lt $buf.Length) { $m = $fs.Read($buf, $r, $buf.Length - $r); if ($m -le 0) { break }; $r += $m }
        $n = [Array]::LastIndexOf($buf, [byte]10, [Math]::Max($r - 1, 0)); $n = if ($r -gt 0 -and $n -ge 0) { $n + 1 } else { 0 }
        Write-Host ('{0,-34} size {1,10}  from {2,10}  new {3,9}{4}' -f $rel, $len, $start, $n, $(if ($start -eq 0 -and $b -and -not $All) { '  (restarted)' } else { '' }))
        if ($Peek) { continue }
        if ($n -gt 0) {
            New-Item -ItemType Directory -Force $Out | Out-Null
            $o = [IO.File]::Open((Join-Path $Out (Split-Path $rel -Leaf)), 'Append', 'Write', 'Read')
            try { $o.Write($buf, 0, $n) } finally { $o.Dispose() }
        }
        $end = $start + $n
        $bm[$key] = [ordered]@{ offset = $end; created = $created; head = (Get-HeadHash $fs $end) }
    }
    finally { $fs.Dispose() }
}
if (-not $Peek) {
    New-Item -ItemType Directory -Force (Split-Path $bmFile) | Out-Null
    $bm | ConvertTo-Json -Depth 4 | Set-Content $bmFile -Encoding utf8
}
