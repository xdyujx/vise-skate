# Dependency checks and path auto-detection shared by setup.ps1 (step 1 / -CheckOnly) and the setup wizard
# (setup-gui.ps1, Paths page: live ticks). Dot-source it. Every Test-Vs* function throws a short reason when the
# setting is unusable, and otherwise returns [pscustomobject]@{ Value = <resolved value>; Text = <what was found>;
# Warn = <'' or a warning> }. ASCII only (Windows PowerShell 5.1 reads BOM-less scripts as ANSI).

function Resolve-VsTool([string]$t) {
    if (-not $t) { return $null }
    if (Test-Path -LiteralPath $t -PathType Leaf) { return (Resolve-Path -LiteralPath $t).Path }
    $c = Get-Command $t -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($c) { return $c.Source }
    $null
}
function New-VsResult($Value, [string]$Text, [string]$Warn = '') { [pscustomobject]@{ Value = $Value; Text = $Text; Warn = $Warn } }
# Runs a native tool and returns its stdout lines; stderr and a failed start are ignored (PowerShell 5.1 would stop on
# stderr output with ErrorActionPreference Stop).
function Invoke-VsQuiet([string]$exe, [string[]]$argv) {
    $old = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try { & $exe @argv 2>$null } catch { $null } finally { $ErrorActionPreference = $old }
}

# GTA VI dump: game_scarlett_master.exe of build 1.0.2.1 (PE image size 0x0B06D000 + timestamp 1794606036, the only
# build these offsets fit) and its .rpf archives.
function Test-VsGameDir([string]$Dir) {
    if (-not $Dir) { throw 'GameDir not set (your GTA VI 1.0.2.1 dump folder)' }
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { throw "folder '$Dir' not found" }
    $exe = Join-Path $Dir 'game_scarlett_master.exe'
    if (-not (Test-Path -LiteralPath $exe)) { throw "no game_scarlett_master.exe in $Dir (GameDir = the folder with the exe and the .rpf archives)" }
    $fs = [IO.File]::OpenRead($exe)
    try { $b = New-Object byte[] 4096; [void]$fs.Read($b, 0, 4096) } finally { $fs.Close() }
    $pe = [BitConverter]::ToInt32($b, 0x3C); $stamp = [BitConverter]::ToUInt32($b, $pe + 8)
    $size = [BitConverter]::ToUInt32($b, $pe + 24 + 56)
    if ($size -ne 0x0B06D000 -or $stamp -ne 1794606036) { throw ("$exe is not build 1.0.2.1 (image size 0x{0:X}, timestamp {1})" -f $size, $stamp) }
    $rpfs = @(Get-ChildItem -LiteralPath $Dir -Filter *.rpf).Count
    if ($rpfs -lt 1) { throw "no .rpf archives in $Dir" }
    New-VsResult $Dir "$Dir (1.0.2.1, $rpfs archives)"
}
function Test-VsVicerpf([string]$Path) {
    $v = Resolve-VsTool $Path
    if (-not $v) { throw "vicerpf not found ('$Path'; build it: cargo build --release in its checkout)" }
    New-VsResult $v $v
}
function Test-VsPython([string]$Path) {
    $p = Resolve-VsTool $Path
    if (-not $p) { throw "Python not found ('$Path')" }
    if ($p -match '\\WindowsApps\\') { throw "$p is the Microsoft Store stub: set Python to a real python.exe" }
    $ver = "$(Invoke-VsQuiet $p @('-I', '-c', "import sys; print('%d.%d.%d' % sys.version_info[:3])"))".Trim()
    if (-not $ver) { throw "$p does not run (the Microsoft Store stub? set Python to a real python.exe)" }
    if ([version]$ver -lt [version]'3.12.0') { throw "Python $ver at $p; 3.12 or newer needed" }
    New-VsResult $p "$ver ($p)"
}
$script:VsKnownGenerators = @('Visual Studio 18 2026', 'Visual Studio 17 2022')
function Test-VsCMake([string]$Path, [string]$Generator) {
    $t = Resolve-VsTool $Path
    if (-not $t) { throw "CMake not found ('$Path'; Visual Studio Build Tools ship one)" }
    $ver = (@(Invoke-VsQuiet $t @('--version')) | Select-Object -First 1) -replace '[^0-9.]', ''
    if (-not $ver) { throw "$t --version gave nothing" }
    if ([version]$ver -lt [version]'3.24') { throw "CMake $ver; 3.24 or newer needed" }
    $warn = if ($Generator -and $Generator -notin $script:VsKnownGenerators) { "generator '$Generator' is untested" } else { '' }
    New-VsResult $t "$ver, generator '$Generator'" $warn
}
function Test-VsGenerator([string]$Generator) {
    if (-not $Generator) { throw 'Generator not set (e.g. Visual Studio 18 2026)' }
    if ($Generator -notmatch '^Visual Studio \d+ \d{4}$') { throw "'$Generator' is not a Visual Studio generator name" }
    $warn = if ($Generator -notin $script:VsKnownGenerators) { 'untested generator' } else { '' }
    New-VsResult $Generator $Generator $warn
}
function Test-VsCargo([string]$Path) {
    $t = Resolve-VsTool $Path
    if (-not $t) { throw "cargo not found ('$Path'; install Rust from rustup.rs)" }
    $v = "$(@(Invoke-VsQuiet $t @('--version')) | Select-Object -First 1)".Trim()
    if (-not $v) { throw "$t --version gave nothing" }
    New-VsResult $t $v
}
function Test-VsViseDir([string]$Dir) {
    $inc = if ($Dir) { Join-Path $Dir 'sdk\include' } else { 'sdk\include' }
    if (-not $Dir -or -not (Test-Path -LiteralPath (Join-Path $inc 'vise.h'))) { throw "vise.h not in '$inc' (ViseDir = your VISE checkout)" }
    New-VsResult $Dir $inc
}
function Test-VsRuntime([string]$Repo) {
    $rt = Join-Path $Repo 'runtime'
    $h = Join-Path $rt 'include\skatev_runtime.h'
    foreach ($f in @((Join-Path $rt 'Cargo.toml'), (Join-Path $rt 'skatev-runtime\Cargo.toml'), $h,
                     (Join-Path $rt 'skate\crates\skate-host\Cargo.toml'))) {
        if (-not (Test-Path -LiteralPath $f)) { throw "$f missing (incomplete checkout?)" }
    }
    if (-not (Select-String -LiteralPath $h -Pattern 'sv_set_host_world' -Quiet)) { throw "$h has no sv_set_host_world" }
    $tc = (Select-String -LiteralPath (Join-Path $rt 'rust-toolchain.toml') -Pattern 'channel\s*=\s*"([^"]+)"').Matches[0].Groups[1].Value
    if (Test-Path (Join-Path $rt 'target\release\SkateVRuntime.dll')) { New-VsResult $rt "$rt (Rust $tc; SkateVRuntime.dll built)" }
    else { New-VsResult $rt "$rt (Rust $tc, installed by rustup on first build; DLL not built yet)" }
}
function Test-VsSkateDisc([string]$Disc) {
    if (-not $Disc) { throw 'SkateDisc not set (your Skate 3 Xbox 360 ISO, or its extracted folder)' }
    if (-not (Test-Path -LiteralPath $Disc)) { throw "SkateDisc '$Disc' not found" }
    if (Test-Path -LiteralPath $Disc -PathType Container) {
        if (-not (Test-Path -LiteralPath (Join-Path $Disc 'default.xex'))) { throw "$Disc has no default.xex (point SkateDisc at the ISO or the extracted disc folder)" }
        return New-VsResult $Disc "$Disc (extracted disc)"
    }
    $len = (Get-Item -LiteralPath $Disc).Length
    if ($len -lt 100MB) { throw ("$Disc is only {0:n0} MB: not a disc image" -f ($len / 1MB)) }
    New-VsResult $Disc ("$Disc (ISO, {0:n1} GB)" -f ($len / 1GB))
}
# SkateDataDir: converted Skate 3 data (assets\ + audio\). $WillConvert = -SkateData is going to write it.
function Test-VsSkateDataDir([string]$Dir, [bool]$WillConvert) {
    if (-not $Dir) {
        if ($WillConvert) { throw 'SkateDataDir not set (where -SkateData writes assets\ and audio\)' }
        return New-VsResult '' 'not set' 'empty: the plugin runs in layer mode (no Skate simulation, no sounds)'
    }
    $assets = Join-Path $Dir 'assets\private\stock\skater-collections.json'
    if (Test-Path -LiteralPath $assets) {
        $audio = if (Test-Path -LiteralPath (Join-Path $Dir 'audio\manifest.json')) { ' + audio' } else { ', no audio yet' }
        return New-VsResult $Dir "$Dir (converted data found$audio)"
    }
    if ($WillConvert) {
        $parent = Split-Path $Dir
        if ($parent -and -not (Test-Path -LiteralPath $parent)) { throw "parent folder '$parent' not found" }
        return New-VsResult $Dir "$Dir (written by the Skate 3 data step)"
    }
    New-VsResult $Dir "$Dir" 'no converted data there yet: tick "Skate 3 data" (or the plugin runs in layer mode)'
}
function Test-VsSkatePython([string]$Path) {
    $p = Resolve-VsTool $Path
    if (-not $p) { throw "Python for the Skate data not found ('$Path')" }
    $v = "$(Invoke-VsQuiet $p @('-c', "import sys, numpy, PIL; print('%d.%d' % sys.version_info[:2], numpy.__version__, PIL.__version__)"))".Trim()
    if (-not $v) { throw "$p lacks numpy / Pillow (the donor tools need them: $p -m pip install numpy==2.2.6 Pillow==11.3.0)" }
    New-VsResult $p "$p (Python, numpy, Pillow: $v)"
}
function Get-VsSkatePins([string]$Repo) {
    $lock = Get-Content -Raw (Join-Path $Repo 'tools\skate3\upstreams.lock.json') | ConvertFrom-Json
    $p = [pscustomobject]@{
        Donor = $lock.repositories | Where-Object { $_.name -eq 'skate-3-rust-engine-donor' }
        Sk8v  = $lock.repositories | Where-Object { $_.name -eq 'SK8V' }
    }
    # downloads.json stages these commits' source zips: the two pin lists must agree
    foreach ($x in @(@('donor', $p.Donor), @('sk8v', $p.Sk8v))) {
        if ((Get-VsDownload $Repo $x[0]).commit -ne $x[1].commit) { throw "downloads.json '$($x[0])' and tools\skate3\upstreams.lock.json pin different commits" }
    }
    $p
}
function Test-VsDonor([string]$Dir, $Pin) {
    if ($Dir) {
        if (-not (Test-Path -LiteralPath (Join-Path $Dir 'tools\asset_pipeline\asset_exports.py'))) { throw "$Dir is not a skate-3-rust-engine checkout" }
        return New-VsResult $Dir "$Dir (yours; must be at $($Pin.commit.Substring(0, 9)))"
    }
    New-VsResult '' "from downloads\ (the wizard's Downloads page): $($Pin.url -replace '\.git$', '') @ $($Pin.commit.Substring(0, 9))"
}
function Test-VsSkateXma([string]$Path, $Pin) {
    if ($Path) {
        if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "SkateXma '$Path' not found" }
        return New-VsResult $Path "$Path (yours)"
    }
    New-VsResult '' "built by -SkateData from downloads\: $($Pin.url -replace '\.git$', '') @ $($Pin.commit.Substring(0, 9)) (rust/skate-xma, LGPL-2.1+)"
}

# ---- downloads (downloads.json): every file setup takes from the internet, pinned, staged in <repo>\downloads\ -------
# The wizard's Downloads page fetches them (or copies a file you downloaded yourself); setup.ps1 only uses them after
# their check passes (SHA-256, or for a GitHub source zip the commit id git-archive writes as the zip comment) and never
# downloads, unless -Fetch. A release carries the redistributable ones pre-filled (licenses\<id>\ beside them).
function Get-VsDownloads([string]$Repo) { (Get-Content -Raw -LiteralPath (Join-Path $Repo 'downloads.json') | ConvertFrom-Json).downloads }
function Get-VsDownload([string]$Repo, [string]$Id) { Get-VsDownloads $Repo | Where-Object { $_.id -eq $Id } }
function Get-VsDownloadPath([string]$Repo, $Item) { Join-Path $Repo "downloads\$($Item.file)" }
# The zip comment: from the end-of-central-directory record (PK 5 6; comment length at +20, the text after it).
function Get-VsZipComment([string]$Path) {
    $fs = [IO.File]::OpenRead($Path)
    try { $n = [int][Math]::Min($fs.Length, 65557); [void]$fs.Seek(-$n, 'End'); $b = New-Object byte[] $n; [void]$fs.Read($b, 0, $n) } finally { $fs.Close() }
    for ($i = $n - 22; $i -ge 0; $i--) {
        if ($b[$i] -eq 0x50 -and $b[$i + 1] -eq 0x4B -and $b[$i + 2] -eq 5 -and $b[$i + 3] -eq 6) {
            return [Text.Encoding]::ASCII.GetString($b, $i + 22, [Math]::Min([BitConverter]::ToUInt16($b, $i + 20), $n - $i - 22))
        }
    }
    ''
}
# State ok | missing | wrong; Text for the wizard card and setup's messages.
function Test-VsDownload([string]$Repo, $Item) {
    $p = Get-VsDownloadPath $Repo $Item
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { return [pscustomobject]@{ State = 'missing'; Text = "missing: downloads\$($Item.file)"; Path = $p } }
    if ($Item.sha256) { $what = 'SHA-256'; $want = $Item.sha256; $got = (Get-FileHash -Algorithm SHA256 -LiteralPath $p).Hash.ToLowerInvariant() }
    else { $what = 'commit'; $want = $Item.commit; $got = "$(Get-VsZipComment $p)".Trim() }
    if ($got -ne $want) { return [pscustomobject]@{ State = 'wrong'; Text = "wrong file: downloads\$($Item.file) has $what '$got', expected $want"; Path = $p } }
    $note = if (Test-Path -LiteralPath (Join-Path $Repo "licenses\$($Item.id)\SOURCE.txt")) { ', bundled with this release' } else { '' }
    [pscustomobject]@{ State = 'ok'; Text = "verified: downloads\$($Item.file) ($what $($want.Substring(0, 12))$note)"; Path = $p }
}
# The commit an unpacked source tree is at: .sk8v-pin (unpacked from a zip), else git (your own checkout); '' = none.
function Get-VsPinnedHead([string]$Dir) {
    if (-not $Dir -or -not (Test-Path -LiteralPath $Dir)) { return '' }
    $pin = Join-Path $Dir '.sk8v-pin'
    if (-not (Test-Path (Join-Path $Dir '.git')) -and (Test-Path $pin)) { return "$(Get-Content -LiteralPath $pin -TotalCount 1)".Trim() }
    "$(Invoke-VsQuiet 'git' @('-c', "safe.directory=$($Dir -replace '\\', '/')", '-C', $Dir, 'rev-parse', 'HEAD'))".Trim()
}
# The wizard's card state: a source zip already unpacked at its pin in <GeneratedDir>\work\upstream needs no file.
function Get-VsDownloadState([string]$Repo, $Item, [string]$Gen) {
    if ($Item.unpack -and (Get-VsPinnedHead (Join-Path $Gen "work\upstream\$($Item.unpack)")) -eq $Item.commit) {
        return [pscustomobject]@{ State = 'ok'; Text = "already unpacked at $($Item.commit.Substring(0, 9)) in $(Join-Path $Gen "work\upstream\$($Item.unpack)")" }
    }
    Test-VsDownload $Repo $Item
}
# Downloads $Item into downloads\ (a .part file, renamed when complete), then checks it. $Progress (a synchronized
# hashtable) gets Bytes / Total for the wizard's card.
function Save-VsDownload([string]$Repo, $Item, [hashtable]$Progress = @{}) {
    $dst = Get-VsDownloadPath $Repo $Item; $part = "$dst.part"
    New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $resp = [Net.WebRequest]::Create($Item.url).GetResponse()
    try {
        $Progress.Total = $resp.ContentLength; $in = $resp.GetResponseStream(); $out = [IO.File]::Create($part)
        try {
            $buf = New-Object byte[] 262144; $n = 0L
            while (($r = $in.Read($buf, 0, $buf.Length)) -gt 0) { $out.Write($buf, 0, $r); $n += $r; $Progress.Bytes = $n }
        } finally { $out.Close(); $in.Close() }
    } finally { $resp.Close() }
    Move-Item -LiteralPath $part -Destination $dst -Force
    Test-VsDownload $Repo $Item
}
# The verified file of download $Id (setup.ps1, get-python.ps1); -Fetch first downloads it when missing or wrong.
function Get-VsStaged([string]$Repo, [string]$Id, [bool]$Fetch = $false) {
    $it = Get-VsDownload $Repo $Id
    if ($Fetch -and (Test-VsDownload $Repo $it).State -ne 'ok') { Write-Host "    download $($it.url)"; [void](Save-VsDownload $Repo $it) }
    $t = Test-VsDownload $Repo $it
    if ($t.State -eq 'ok') { return $t.Path }
    if ($t.State -eq 'missing') { throw "$($it.name) is missing: open the wizard's Downloads page or put $($it.file) in downloads\ ($($it.url))" }
    throw "$($it.name): $($t.Text); download it again (the wizard's Downloads page, or $($it.url))"
}
# A pinned GitHub source zip from downloads\, unpacked once into $Upstream\<unpack> with its commit in .sk8v-pin
# (tools\skate3\_common.py reads it too); a tree already at the pin is kept. Returns the folder.
function Expand-VsPinned([string]$Repo, [string]$Upstream, [string]$Id, [bool]$Fetch = $false) {
    $it = Get-VsDownload $Repo $Id
    $dir = Join-Path $Upstream $it.unpack
    if ((Get-VsPinnedHead $dir) -eq $it.commit) { return $dir }
    $zip = Get-VsStaged $Repo $Id $Fetch
    $tmp = "$dir.unpack"
    foreach ($d in $tmp, $dir) { if (Test-Path -LiteralPath $d) { Remove-Item -LiteralPath $d -Recurse -Force } }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($zip, $tmp)
    Move-Item -LiteralPath (Get-ChildItem -LiteralPath $tmp -Directory | Select-Object -First 1).FullName -Destination $dir
    Remove-Item -LiteralPath $tmp -Recurse -Force
    Set-Content -LiteralPath (Join-Path $dir '.sk8v-pin') -Value $it.commit -Encoding ASCII
    $dir
}
# The runtimes we know a fixed folder for: the only install-specific paths in this repo, used for auto-detection only.
# Any other runtime (vodka, CIDI, Band Aid, ...): found while it runs (Get-VsViseFolders), else the user browses.
function Get-VsKnownRuntimes {
    @(@{ Name = 'larp (LarpCity / CNF)'; Vise = "$env:LOCALAPPDATA\CNF-Larp-Community\bin"; GameDirFile = "$env:LOCALAPPDATA\CNF-Larp-Community\game-dir.txt" })
}
# Every VISE folder (a folder holding vise_core.dll and plugins\) on this PC that we can find: those of running programs
# (vise_core.dll beside their exe, whatever the runtime) first, then the known runtimes'.
function Get-VsViseFolders {
    $found = [ordered]@{}
    foreach ($p in @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path })) {
        $d = Split-Path $p.Path
        if (-not $found.Contains($d) -and (Test-Path -LiteralPath (Join-Path $d 'vise_core.dll'))) { $found[$d] = "$($p.ProcessName) (running)" }
    }
    foreach ($r in Get-VsKnownRuntimes) { if (-not $found.Contains($r.Vise) -and (Test-Path -LiteralPath (Join-Path $r.Vise 'vise_core.dll'))) { $found[$r.Vise] = $r.Name } }
    @($found.Keys | Where-Object { Test-Path -LiteralPath (Join-Path $_ 'plugins') -PathType Container } | ForEach-Object { [pscustomobject]@{ Path = $_; Name = $found[$_] } })
}
function Test-VsVisePath([string]$Dir) {
    if (-not $Dir) { throw 'VISE folder not set (the folder holding vise_core.dll, where your runtime loads VISE: the install target)' }
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { throw "VISE folder '$Dir' not found" }
    if (-not (Test-Path -LiteralPath (Join-Path $Dir 'vise_core.dll'))) { throw "no vise_core.dll in '$Dir': choose the folder holding it (install VISE first)" }
    if (-not (Test-Path -LiteralPath (Join-Path $Dir 'plugins') -PathType Container)) { throw "'$Dir' has no plugins\ folder (install VISE there first)" }
    $others = @(Get-VsViseFolders | Where-Object { $_.Path -ne $Dir.TrimEnd('\') } | ForEach-Object { "$($_.Name): $($_.Path)" })
    $txt = if ($others) { "$Dir (VISE installed; also found $($others -join '; '): Browse to pick another)" } else { "$Dir (VISE installed)" }
    New-VsResult $Dir $txt
}
# BackupDir / GeneratedDir / SkateDonorDir-like optional folders: empty = the default; otherwise the folder or its
# parent must exist (it is created).
function Test-VsOptionalDir([string]$Dir, [string]$Default) {
    if (-not $Dir) { return New-VsResult '' "default: $Default" }
    if (Test-Path -LiteralPath $Dir -PathType Container) { return New-VsResult $Dir $Dir }
    $parent = Split-Path $Dir
    if ($parent -and (Test-Path -LiteralPath $parent -PathType Container)) { return New-VsResult $Dir "$Dir (will be created)" }
    throw "neither '$Dir' nor its parent exists"
}

# ---- player mode (a release zip: prebuilt binaries in bin\, no compilers) ------------------------------------------
# The prebuilt files a release carries in bin\ (tools\package-release.ps1 puts them there).
$script:VsPrebuilt = @('vise-skate.asi', 'SkateVRuntime.dll', 'xex_image.exe', 'skate-xma.exe')
# 'Player' when the plugin binaries sit in bin\ (a release), else 'Dev' (a source checkout).
function Get-VsMode([string]$Repo) {
    if ((Test-Path (Join-Path $Repo 'bin\vise-skate.asi')) -and (Test-Path (Join-Path $Repo 'bin\SkateVRuntime.dll'))) { 'Player' } else { 'Dev' }
}
function Test-VsPrebuilt([string]$Repo) {
    $missing = @($script:VsPrebuilt | Where-Object { -not (Test-Path (Join-Path $Repo "bin\$_")) })
    if ($missing) { throw "bin\ lacks $($missing -join ', '): not a release folder (build them with the developer setup, or use the release zip)" }
    New-VsResult (Join-Path $Repo 'bin') "$(Join-Path $Repo 'bin') (prebuilt plugin, runtime, decoders)"
}
# The portable Python tools\get-python.ps1 unpacks from downloads\ (official embeddable Python + numpy + Pillow).
function Get-VsPortablePython([string]$Repo) { Join-Path $Repo 'python\python.exe' }
# Player mode: one Python for the generators and the Skate 3 conversion (3.12+, numpy, Pillow). Value = the python.exe
# to use, or '' = none suitable yet: setup downloads the portable one (Warn says so).
function Test-VsPlayerPython([string]$Path, [string]$Repo) {
    $cands = @()
    if ($Path) { $cands += $Path }
    $cands += Get-VsPortablePython $Repo
    $why = ''
    foreach ($c in $cands) {
        if (-not (Resolve-VsTool $c)) { continue }
        try { $r = Test-VsPython $c; [void](Test-VsSkatePython $r.Value); return New-VsResult $r.Value $r.Text }
        catch { if (-not $why) { $why = $_.Exception.Message } }
    }
    $pre = ''
    if ($why) { $pre = ($why -replace ' \(the donor tools need them.*', '') + ': ' }
    New-VsResult '' 'not found' "${pre}setup unpacks the official embeddable Python + numpy + Pillow (~31 MB, the Downloads page) into python\"
}

# One setting of setup.config.ps1 -> a result for the wizard: State ok | warn | fail | empty, Text, Value.
# $All = every current setting (some checks look at others); $Opt = @{ SkateData = bool; Mode = 'Player' | 'Dev' }.
function Test-VsSetting([string]$Name, [string]$Value, [hashtable]$All, [string]$Repo, [hashtable]$Opt = @{}) {
    $optional = @{ SkatePython = 'the Python above'; SkateDonorDir = 'from downloads\'; SkateXma = 'built from source';
                   BackupDir = '<repo>\backups'; GeneratedDir = '<repo>\generated' }
    try {
        $r = switch ($Name) {
            'GameDir'      { Test-VsGameDir $Value }
            'Vicerpf'      { if (-not $Value -and (Test-Path (Join-Path $Repo 'bin\vicerpf.exe'))) { Test-VsVicerpf (Join-Path $Repo 'bin\vicerpf.exe') } else { Test-VsVicerpf $Value } }
            'Python'       { if ($Opt.Mode -eq 'Player') { Test-VsPlayerPython $Value $Repo } else { Test-VsPython $Value } }
            'CMake'        { Test-VsCMake $Value $All.Generator }
            'Generator'    { Test-VsGenerator $Value }
            'Cargo'        { Test-VsCargo $Value }
            'ViseDir'      { Test-VsViseDir $Value }
            'SkateDataDir' { Test-VsSkateDataDir $Value ([bool]$Opt.SkateData) }
            'SkateDisc'    { if (-not $Value -and -not $Opt.SkateData) { New-VsResult '' 'only needed for "Skate 3 data"' } else { Test-VsSkateDisc $Value } }
            'SkatePython'  { if (-not $Value) { $py = if ($All.Python) { $All.Python } else { 'python' }; $x = Test-VsSkatePython $py; $x.Text = "empty = Python above: $($x.Text)"; $x } else { Test-VsSkatePython $Value } }
            'SkateDonorDir' { Test-VsDonor $Value (Get-VsSkatePins $Repo).Donor }
            'SkateXma'     { if (-not $Value -and (Test-Path (Join-Path $Repo 'bin\skate-xma.exe'))) { New-VsResult '' "prebuilt: $(Join-Path $Repo 'bin\skate-xma.exe')" } else { Test-VsSkateXma $Value (Get-VsSkatePins $Repo).Sk8v } }
            'VisePath'     { Test-VsVisePath $Value }
            'BackupDir'    { Test-VsOptionalDir $Value (Join-Path $Repo 'backups') }
            'GeneratedDir' { Test-VsOptionalDir $Value (Join-Path $Repo 'generated') }
            default        { New-VsResult $Value $Value }
        }
        $state = if ($r.Warn) { 'warn' } elseif (-not $Value -and $optional.ContainsKey($Name)) { 'empty' } else { 'ok' }
        $text = if ($r.Warn) { "$($r.Text): $($r.Warn)" } else { $r.Text }
        if ($r.Warn -and $r.Text -eq 'not set') { $text = $r.Warn }
        [pscustomobject]@{ Name = $Name; Input = $Value; State = $state; Text = $text; Value = $r.Value }
    } catch {
        $state = if ($Name -eq 'SkatePython' -and -not $Opt.SkateData) { 'warn' } else { 'fail' }
        [pscustomobject]@{ Name = $Name; Input = $Value; State = $state; Text = $_.Exception.Message; Value = $null }
    }
}

# ---- auto-detection (wizard "Auto" buttons): a likely value for a setting, or $null --------------------------------
function Find-VsSetting([string]$Name, [hashtable]$All, [string]$Repo) {
    $parent = Split-Path $Repo                    # e.g. ...\code
    $root = Split-Path $parent                    # e.g. ...\GTA6
    $drives = @([IO.DriveInfo]::GetDrives() | Where-Object { $_.DriveType -eq 'Fixed' -and $_.IsReady } | ForEach-Object { $_.RootDirectory.FullName })
    $firstFile = { param([string[]]$c) foreach ($x in $c) { if ($x -and (Test-Path -LiteralPath $x -PathType Leaf)) { return (Resolve-Path -LiteralPath $x).Path } } $null }
    switch ($Name) {
        'GameDir' {
            foreach ($gd in @(Get-VsKnownRuntimes | ForEach-Object { $_.GameDirFile })) { if (Test-Path -LiteralPath $gd) { $x = "$(Get-Content -LiteralPath $gd -TotalCount 1)".Trim(); if ($x -and (Test-Path -LiteralPath (Join-Path $x 'game_scarlett_master.exe'))) { return $x } } }  # a runtime that remembers its game folder
            $c = @((Join-Path $root 'game'), (Join-Path $parent 'game'), (Join-Path $Repo '..\game'))
            foreach ($d in $drives) { $c += @("${d}GTA6\game", "${d}GTA6", "${d}Games\GTA6\game", "${d}Games\GTA6", "${d}GTA VI", "${d}Games\GTA VI") }
            foreach ($x in $c) { if (Test-Path -LiteralPath (Join-Path $x 'game_scarlett_master.exe')) { return (Resolve-Path -LiteralPath $x).Path } }
        }
        'Vicerpf' {
            $f = & $firstFile @((Join-Path $Repo 'bin\vicerpf.exe'), (Join-Path $parent 'vicerpf\target\release\vicerpf.exe'), (Join-Path $root 'vicerpf\target\release\vicerpf.exe'))
            if ($f) { return $f }
            return Resolve-VsTool 'vicerpf.exe'
        }
        { $_ -in 'Python', 'SkatePython' } {
            $c = @(Get-ChildItem "$env:LOCALAPPDATA\Programs\Python\Python3*\python.exe", "$env:ProgramFiles\Python3*\python.exe", 'C:\Python3*\python.exe' -ErrorAction SilentlyContinue |
                   Sort-Object { [int](($_.Directory.Name -replace '\D', '') + '0') } -Descending | ForEach-Object FullName)
            $c += @(Get-VsPortablePython $Repo)
            $c += @(Get-Command python.exe -All -ErrorAction SilentlyContinue | Where-Object { $_.Source -notmatch '\\WindowsApps\\' } | ForEach-Object Source)
            foreach ($x in $c) {
                if ($Name -eq 'Python') { try { [void](Test-VsPython $x); return $x } catch { } }
                else { try { [void](Test-VsSkatePython $x); return $x } catch { } }
            }
        }
        'CMake' {
            $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
            if (Test-Path $vswhere) {
                $f = @(Invoke-VsQuiet $vswhere @('-latest', '-products', '*', '-prerelease', '-find', 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe')) | Select-Object -First 1
                if ($f -and (Test-Path $f)) { return $f }
            }
            $f = Get-ChildItem "${env:ProgramFiles(x86)}\Microsoft Visual Studio\*\*\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe",
                               "$env:ProgramFiles\Microsoft Visual Studio\*\*\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" -ErrorAction SilentlyContinue |
                 Sort-Object FullName -Descending | Select-Object -First 1
            if ($f) { return $f.FullName }
            return Resolve-VsTool 'cmake.exe'
        }
        'Generator' {
            $cm = "$($All.CMake)"
            if ($cm -match '\\Microsoft Visual Studio\\(18|2026)\\') { return 'Visual Studio 18 2026' }
            if ($cm -match '\\Microsoft Visual Studio\\(17|2022)\\') { return 'Visual Studio 17 2022' }
            if (Get-ChildItem "${env:ProgramFiles(x86)}\Microsoft Visual Studio\18", "$env:ProgramFiles\Microsoft Visual Studio\18" -ErrorAction SilentlyContinue) { return 'Visual Studio 18 2026' }
            if (Get-ChildItem "${env:ProgramFiles(x86)}\Microsoft Visual Studio\2022", "$env:ProgramFiles\Microsoft Visual Studio\2022" -ErrorAction SilentlyContinue) { return 'Visual Studio 17 2022' }
        }
        'Cargo' { $f = & $firstFile @("$env:USERPROFILE\.cargo\bin\cargo.exe"); if ($f) { return $f }; return Resolve-VsTool 'cargo.exe' }
        'ViseDir' {
            foreach ($x in @((Join-Path $parent 'VISE'), (Join-Path $root 'VISE'), (Join-Path $parent 'vise'))) {
                if (Test-Path -LiteralPath (Join-Path $x 'sdk\include\vise.h')) { return (Resolve-Path -LiteralPath $x).Path }
            }
        }
        'SkateDisc' {
            $dirs = @((Join-Path $parent 'Skate 3'), (Join-Path $root 'Skate 3'), "$env:USERPROFILE\Downloads", "$env:USERPROFILE\Documents") + @($drives | ForEach-Object { "${_}Skate 3"; "${_}Games\Skate 3" })
            foreach ($d in $dirs) {
                if (-not (Test-Path -LiteralPath $d)) { continue }
                if (Test-Path -LiteralPath (Join-Path $d 'default.xex')) { return $d }
                $iso = Get-ChildItem -LiteralPath $d -Filter *.iso -ErrorAction SilentlyContinue | Where-Object { $_.Name -match 'skate' } | Select-Object -First 1
                if ($iso) { return $iso.FullName }
            }
        }
        'SkateDataDir' {
            $disc = "$($All.SkateDisc)"
            if ($disc) { $base = if (Test-Path -LiteralPath $disc -PathType Container) { Split-Path $disc } else { Split-Path $disc }; if ($base) { return (Join-Path $base 'skate-data') } }
            foreach ($x in @((Join-Path $parent 'Skate 3\skate-data'), (Join-Path $root 'Skate 3\skate-data'))) { if (Test-Path -LiteralPath $x) { return $x } }
        }
        'VisePath' { return @(Get-VsViseFolders | Select-Object -First 1).Path }
    }
    $null
}
