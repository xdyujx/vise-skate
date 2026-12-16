// Written by worthlessnorms for GTA VI (vise-skate): the prop bake run in the background at game start (Apache-2.0, see NOTICE).
//! The prop bake run by the runtime (spec 2026-12-13 prop physics revamp, decision 16): when `cache\props.svpm` is
//! missing, or of another format or translation than this runtime reads, the runtime starts Setup's generator,
//! installed in `plugins\skate\bake\` (`vise-skate-gen.exe` and the vicerpf names list `names.txt`), as
//! `prop-bake --game <game folder> --names bake\names.txt --out cache\props.svpm --background --jobs <cores / 2>`: a
//! separate process with no window, at below-normal priority, every thread in Windows thread background mode (low CPU
//! and IO priority; its pages keep normal priority), on half the logical cores. It writes `props.svpm.tmp` and renames
//! it over `props.svpm` when it is done (the one writer of that file). The prop cache's IO thread sees the new file
//! (`prop_store`) and swaps it in.
//!
//! The game folder is the one the host gives (`SvCreateInfo::game_dir_utf8`: vise-skate.ini `game_dir`, which
//! install.ps1 writes from Setup's game folder). It is never derived from the running exe: in the game that is the
//! runner, and the title image VISE matches is a cached copy (VISE exposes no game folder). Without one, one line
//! says so and nothing is baked.
//!
//! Nothing waits on the bake: this module's thread ("skatev-prop-bake") waits for the generator's processes and only
//! sends lines back. The generator is in a job object that kills it when the game process ends (the job's handle is
//! never closed). A lock file (`cache\props.bake.lock`, the bake process's id and creation time, written to a temp
//! file and moved to the lock's name only when no lock exists: MoveFileExW without replace, atomic on every Windows
//! filesystem) keeps a second bake from starting while one runs; a lock whose process is gone is removed, and a bake
//! releases only its own lock. A killed bake leaves `props.svpm.tmp`, deleted at the next start (`clear_leftover`),
//! and the game goes on with the files it has. A failed bake leaves `cache\props.bake.err` (its inputs, its stderr and
//! its exit code). Only a failure the generator marks as one of its inputs or data (exit code
//! `BAKE_INPUT_ERROR_EXIT`) is remembered: it is not run again until its inputs (the generator, the names list, the
//! game folder and its exe) change, or an install deletes the file. A crash, a kill or an out-of-memory end is run
//! again at the next start.
//!
//! Log lines: `prop bake: started (missing|stale) ...`, then `prop bake: N models in S s, loaded` (the IO thread, when
//! it has the new file) or `prop bake: failed: exit code C; <stderr's last line>`.

use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

use svwc::prop_cache::{temp_path, CacheError, OpenError, PropFile, BAKE_INPUT_ERROR_EXIT, FORMAT_VERSION};

use crate::prop_store::{BAKE_FILE, RUNTIME_GENERATOR};

/// The generator and the names list, in `plugins\skate\bake\` (Setup's install step).
pub const EXE: &str = "vise-skate-gen.exe";
pub const NAMES: &str = "names.txt";
pub const LOCK_FILE: &str = "props.bake.lock";
/// A failed bake's inputs, stderr and exit code (install.ps1 deletes it).
pub const ERR_FILE: &str = "props.bake.err";
/// What the game folder holds (the generator reads its keys and archives).
pub const GAME_EXE: &str = "game_scarlett_master.exe";

const BELOW_NORMAL_PRIORITY_CLASS: u32 = 0x0000_4000;
const CREATE_NO_WINDOW: u32 = 0x0800_0000;

/// A bake file's versions, as `vise-skate-gen --version-number` prints them ("<format> <translation>") and the file's
/// header holds them.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct BakeVersion {
    pub format: u32,
    pub translation: u32,
}

impl BakeVersion {
    /// What this runtime reads (`prop_store::load_bake`).
    pub const RUNTIME: BakeVersion = BakeVersion { format: FORMAT_VERSION, translation: RUNTIME_GENERATOR };

    /// `--version-number`'s line: two numbers.
    pub fn parse(line: &str) -> Option<BakeVersion> {
        let mut parts = line.split_whitespace().map(|p| p.parse::<u32>().ok());
        match (parts.next(), parts.next(), parts.next()) {
            (Some(Some(format)), Some(Some(translation)), None) => Some(BakeVersion { format, translation }),
            _ => None,
        }
    }
}

impl std::fmt::Display for BakeVersion {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "format {} / translation {}", self.format, self.translation)
    }
}

/// Why a bake is needed.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Why {
    Missing,
    /// Another format or translation, or a file that is not a readable bake.
    Stale,
}

impl std::fmt::Display for Why {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(match self {
            Why::Missing => "missing",
            Why::Stale => "stale",
        })
    }
}

/// Whether the bake at `cache` (`props.svpm`) must be made again for a generator that writes `exe_version`: missing,
/// or its header and index do not read as that version. Err: the file did not open for another reason (in use,
/// access): not known, so not baked over this launch.
pub fn needs_bake(cache: &Path, exe_version: BakeVersion) -> Result<Option<Why>, String> {
    let have = match PropFile::open(cache) {
        Ok(f) => BakeVersion { format: FORMAT_VERSION, translation: f.index().generator_version() },
        Err(OpenError::Io(e)) if e.kind() == std::io::ErrorKind::NotFound => return Ok(Some(Why::Missing)),
        Err(OpenError::Io(e)) => return Err(format!("the bake {} did not open ({e})", cache.display())),
        Err(OpenError::Cache(CacheError::Version { format, generator })) => BakeVersion { format, translation: generator },
        Err(OpenError::Cache(_)) => return Ok(Some(Why::Stale)),
    };
    Ok((have != exe_version).then_some(Why::Stale))
}

/// Where the bake's inputs and output are.
#[derive(Clone, Debug)]
pub struct BakePaths {
    /// `plugins\skate\bake\vise-skate-gen.exe`
    pub exe: PathBuf,
    /// `plugins\skate\bake\names.txt`
    pub names: PathBuf,
    /// The game folder (game_scarlett_master.exe and its archives), as the host gave it; None: not known (no bake).
    pub game: Option<PathBuf>,
    /// `plugins\skate\cache`
    pub cache_dir: PathBuf,
}

impl BakePaths {
    /// The installed bake beside the prop cache directory (`<cache>\..\bake\`), for the game folder the host gave
    /// (never the running exe's folder: in the game that is the runner's).
    pub fn for_cache(cache_dir: &Path, game: Option<&Path>) -> Option<BakePaths> {
        let bake = cache_dir.parent()?.join("bake");
        Some(BakePaths { exe: bake.join(EXE), names: bake.join(NAMES), game: game.map(Path::to_path_buf), cache_dir: cache_dir.to_path_buf() })
    }

    pub fn bake(&self) -> PathBuf {
        self.cache_dir.join(BAKE_FILE)
    }

    /// The generator's temp file (`props.svpm.tmp`: `svwc::prop_cache::write_cache` renames it over the bake).
    pub fn temp(&self) -> PathBuf {
        temp_path(&self.bake())
    }

    pub fn lock(&self) -> PathBuf {
        self.cache_dir.join(LOCK_FILE)
    }

    fn err(&self) -> PathBuf {
        self.cache_dir.join(ERR_FILE)
    }
}

/// A lock file's content: the bake process's id and creation time (a process id alone can be reused).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Lock {
    pid: u32,
    created: u64,
}

impl Lock {
    pub fn of(pid: u32) -> Option<Lock> {
        process_created(pid).map(|created| Lock { pid, created })
    }

    pub fn of_this_process() -> Option<Lock> {
        Lock::of(std::process::id())
    }

    pub fn line(&self) -> String {
        format!("{} {}", self.pid, self.created)
    }

    fn parse(text: &str) -> Option<Lock> {
        let mut parts = text.split_whitespace().map(|p| p.parse::<u64>().ok());
        match (parts.next(), parts.next()) {
            (Some(Some(pid)), Some(Some(created))) => Some(Lock { pid: u32::try_from(pid).ok()?, created }),
            _ => None,
        }
    }

    /// Whether its process still runs (the same process: its creation time matches).
    fn alive(&self) -> bool {
        process_created(self.pid) == Some(self.created)
    }
}

/// `lock` created holding `line`, whole or not at all: the line is written to a temp file of its own first, which is
/// then moved to the lock's name unless a lock exists (`move_new`). Ok(false): another lock exists.
fn take_lock(lock: &Path, line: &str) -> std::io::Result<bool> {
    static TAKES: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let mut name = lock.as_os_str().to_owned();
    name.push(format!(".{}-{}.tmp", std::process::id(), TAKES.fetch_add(1, std::sync::atomic::Ordering::Relaxed)));
    let temp = PathBuf::from(name);
    std::fs::write(&temp, line)?;
    let moved = move_new(&temp, lock);
    if !matches!(moved, Ok(true)) {
        let _ = std::fs::remove_file(&temp);
    }
    moved
}

/// `from` renamed to `to` only when `to` does not exist (MoveFileExW without MOVEFILE_REPLACE_EXISTING): one atomic
/// step on every Windows filesystem (FAT and exFAT have no hard links). Ok(false): `to` exists (`from` is left).
#[cfg(windows)]
fn move_new(from: &Path, to: &Path) -> std::io::Result<bool> {
    use std::os::windows::ffi::OsStrExt;
    const ERROR_FILE_EXISTS: i32 = 80;
    const ERROR_ALREADY_EXISTS: i32 = 183;
    let wide = |p: &Path| p.as_os_str().encode_wide().chain(Some(0)).collect::<Vec<u16>>();
    let (from, to) = (wide(from), wide(to));
    if unsafe { MoveFileExW(from.as_ptr(), to.as_ptr(), 0) } != 0 {
        return Ok(true);
    }
    let e = std::io::Error::last_os_error();
    match e.raw_os_error() {
        Some(ERROR_FILE_EXISTS | ERROR_ALREADY_EXISTS) => Ok(false),
        _ => Err(e),
    }
}

#[cfg(not(windows))]
fn move_new(from: &Path, to: &Path) -> std::io::Result<bool> {
    match std::fs::hard_link(from, to) {
        Ok(()) => {
            let _ = std::fs::remove_file(from);
            Ok(true)
        }
        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => Ok(false),
        Err(e) => Err(e),
    }
}

/// The lock's content replaced whole (a temp file renamed over it): a reader sees the old line or the new.
fn replace_lock(lock: &Path, line: &str) {
    let temp = temp_path(lock);
    if std::fs::write(&temp, line).and_then(|()| std::fs::rename(&temp, lock)).is_err() {
        let _ = std::fs::remove_file(&temp);
    }
}

/// Removes the lock if it still holds `ours`.
fn release(lock: &Path, ours: &str) {
    if std::fs::read_to_string(lock).is_ok_and(|l| l == ours) {
        let _ = std::fs::remove_file(lock);
    }
}

/// The lock at `path`: Some(lock) while its process runs; a lock that is unreadable or whose process is gone is
/// removed (logged).
fn live_lock(path: &Path, log: &dyn Fn(&str)) -> Option<Lock> {
    let text = std::fs::read_to_string(path).ok()?;
    match Lock::parse(&text) {
        Some(lock) if lock.alive() => Some(lock),
        _ => {
            match std::fs::remove_file(path) {
                Ok(()) => log(&format!("prop bake: removed the stale lock {} ({}: its process is gone)", path.display(), text.trim())),
                Err(e) => log(&format!("prop bake: stale lock {} not removed ({e})", path.display())),
            }
            None
        }
    }
}

/// At start (the prop cache's IO thread): a stale lock and a leftover `props.svpm.tmp` (a bake killed while writing)
/// are deleted; both stay while a bake still runs (another session's).
pub fn clear_leftover(cache_dir: &Path, log: &dyn Fn(&str)) {
    let lock = cache_dir.join(LOCK_FILE);
    if live_lock(&lock, log).is_some() {
        return;
    }
    let temp = temp_path(&cache_dir.join(BAKE_FILE));
    if temp.exists() {
        match std::fs::remove_file(&temp) {
            Ok(()) => log(&format!("prop bake: deleted the leftover {} (a bake that did not finish)", temp.display())),
            Err(e) => log(&format!("prop bake: leftover {} not deleted ({e})", temp.display())),
        }
    }
}

/// The versions the generator at `exe` writes (`--version-number`, no window).
pub fn exe_version(exe: &Path) -> Result<BakeVersion, String> {
    let mut cmd = Command::new(exe);
    cmd.arg("--version-number").stdin(Stdio::null()).stderr(Stdio::null());
    no_window(&mut cmd, false);
    let out = cmd.output().map_err(|e| format!("{} did not run ({e})", exe.display()))?;
    let line = String::from_utf8_lossy(&out.stdout);
    BakeVersion::parse(&line).ok_or_else(|| format!("{} --version-number printed '{}', not '<format> <translation>'", exe.display(), line.trim()))
}

/// What a bake is made from, as one line (the first of `props.bake.err`): the generator's version, size and time, the
/// names list's size and time, the game folder and its exe's size and time. A bake that failed on its inputs is not run
/// again while these stay the same.
pub fn inputs(paths: &BakePaths, exe_version: BakeVersion) -> String {
    let stamp = |p: &Path| match std::fs::metadata(p) {
        Ok(m) => {
            let modified = m.modified().ok().and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok()).map_or(0, |d| d.as_secs());
            format!("{} bytes, modified {modified}", m.len())
        }
        Err(_) => "missing".to_string(),
    };
    let game = paths.game.as_deref().map_or_else(|| "(none)".to_string(), |g| format!("{} ({GAME_EXE} {})", g.display(), stamp(&g.join(GAME_EXE))));
    format!(
        "inputs: generator {} {} ({}); names {}; game {game}",
        exe_version.format,
        exe_version.translation,
        stamp(&paths.exe),
        stamp(&paths.names)
    )
}

/// The error file's last line when the generator failed on its inputs (`BAKE_INPUT_ERROR_EXIT`): the memo that keeps
/// the same inputs from running again.
fn input_error_line() -> String {
    format!("failed: exit code {BAKE_INPUT_ERROR_EXIT} (an input or data error: not run again until the inputs change)")
}

/// An exit code as Windows shows it: a status (0xC0000005) in hex, a small code in decimal.
fn exit_text(code: i32) -> String {
    if (0..0x1_0000).contains(&code) { code.to_string() } else { format!("0x{:08X}", code as u32) }
}

/// The generator's threads: half the logical cores (at least one), the other half left to the game.
pub fn background_jobs() -> usize {
    std::thread::available_parallelism().map_or(1, |n| (n.get() / 2).max(1))
}

/// The bake's command line: `prop-bake --game G --names N --out <cache>\props.svpm --background --jobs <cores / 2>`,
/// no window, below-normal priority, no progress lines, stdin and stdout to nowhere.
pub fn bake_command(paths: &BakePaths, game: &Path) -> Command {
    let mut cmd = Command::new(&paths.exe);
    cmd.arg("prop-bake")
        .arg("--game")
        .arg(game)
        .arg("--names")
        .arg(&paths.names)
        .arg("--out")
        .arg(paths.bake())
        .arg("--background")
        .arg("--jobs")
        .arg(background_jobs().to_string())
        .env_remove("VISE_SKATE_PROGRESS")
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    no_window(&mut cmd, true);
    cmd
}

/// A running bake: its process, the lock line it holds, its inputs and its start.
pub struct Started {
    pub child: Child,
    lock: String,
    at: Instant,
}

/// Starts the bake unless one already runs: takes the lock (a stale one is removed), looks at the bake again (another
/// bake may have finished meanwhile), deletes a leftover temp file, starts the generator (`bake_command`) in the
/// kill-on-close job and writes its process into the lock. None: another bake runs, the bake is current now, or the
/// generator did not start (logged).
pub fn start_bake(paths: &BakePaths, why: Why, log: &dyn Fn(&str)) -> Option<Started> {
    let game = paths.game.as_deref()?;
    let lock = paths.lock();
    let me = Lock::of_this_process()?.line();
    let mut taken = false;
    for _ in 0..2 {
        match take_lock(&lock, &me) {
            Ok(true) => {
                taken = true;
                break;
            }
            Ok(false) => {
                if let Some(held) = live_lock(&lock, log) {
                    log(&format!("prop bake: a bake is already running (process {}, {}); its file is loaded when it lands", held.pid, lock.display()));
                    return None;
                }
            }
            Err(e) => {
                log(&format!("prop bake: cannot create the lock {} ({e}); not run", lock.display()));
                return None;
            }
        }
    }
    if !taken {
        return None;
    }
    match needs_bake(&paths.bake(), BakeVersion::RUNTIME) {
        Ok(Some(_)) => {}
        Ok(None) => {
            release(&lock, &me);
            return None;
        }
        Err(e) => {
            release(&lock, &me);
            log(&format!("prop bake: {e}; not baked this launch"));
            return None;
        }
    }
    let _ = std::fs::remove_file(paths.temp());
    let mut cmd = bake_command(paths, game);
    let err = std::fs::write(paths.err(), format!("{}\n", inputs(paths, BakeVersion::RUNTIME)))
        .and_then(|()| std::fs::OpenOptions::new().append(true).open(paths.err()));
    if let Ok(f) = err {
        cmd.stderr(Stdio::from(f));
    }
    match cmd.spawn() {
        Ok(child) => {
            match bake_job() {
                Ok(job) => {
                    if !assign(job, &child) {
                        log(&format!(
                            "prop bake: the generator is not in the kill-on-close job (AssignProcessToJobObject: {}); it can outlive the game",
                            std::io::Error::last_os_error()
                        ));
                    }
                }
                Err(e) => log(&format!("prop bake: no kill-on-close job for the generator ({e}); it can outlive the game")),
            }
            // a generator that has already ended keeps this process's line until its end is seen
            let ours = match Lock::of(child.id()) {
                Some(l) => {
                    let line = l.line();
                    replace_lock(&lock, &line);
                    line
                }
                None => me,
            };
            log(&format!(
                "prop bake: started ({why}): {} prop-bake --game {} (process {}, background, {} threads)",
                paths.exe.display(),
                game.display(),
                child.id(),
                background_jobs()
            ));
            Some(Started { child, lock: ours, at: Instant::now() })
        }
        Err(e) => {
            release(&lock, &me);
            log(&format!("prop bake: {} did not start ({e})", paths.exe.display()));
            None
        }
    }
}

/// After the generator ended: its lock is released (only if it still is its own). Success removes the error file.
/// A failure is logged with its exit code and stderr's last line, and its temp file deleted. The error file keeps
/// the generator's stderr; only a failure the generator marks as one of its inputs (`BAKE_INPUT_ERROR_EXIT`) ends
/// it with the memo line (`input_error_line`, on a line of its own). A crash, a kill or an out-of-memory end exits
/// otherwise and runs again at the next start. Some(the bake's time) when it succeeded.
pub fn finish(paths: &BakePaths, started: &Started, status: std::io::Result<std::process::ExitStatus>, log: &dyn Fn(&str)) -> Option<Duration> {
    release(&paths.lock(), &started.lock);
    let (code, end) = match status {
        Ok(s) if s.success() => {
            let _ = std::fs::remove_file(paths.err());
            return Some(started.at.elapsed());
        }
        Ok(s) => match s.code() {
            Some(BAKE_INPUT_ERROR_EXIT) => (exit_text(BAKE_INPUT_ERROR_EXIT), input_error_line()),
            Some(c) => (exit_text(c), format!("ended: exit code {} (run again at the next start)", exit_text(c))),
            None => ("none".to_string(), "ended: no exit code (run again at the next start)".to_string()),
        },
        Err(e) => (format!("not known ({e})"), format!("ended: exit code not known ({e}; run again at the next start)")),
    };
    let mut err = std::fs::read_to_string(paths.err()).unwrap_or_default();
    let last = err.lines().skip(1).map(str::trim).filter(|l| !l.is_empty()).last().unwrap_or("no error output").to_string();
    if !err.is_empty() && !err.ends_with('\n') {
        err.push('\n');
    }
    let _ = std::fs::write(paths.err(), format!("{err}{end}\n"));
    log(&format!("prop bake: failed: exit code {code}; {last} (after {:.1} s; {})", started.at.elapsed().as_secs_f64(), paths.err().display()));
    let _ = std::fs::remove_file(paths.temp());
    None
}

/// The whole job, blocking (its own thread): nothing when the bake is current; else, with a game folder and the
/// installed generator writing what this runtime reads, the generator is run to its end, unless the same inputs
/// failed last time. Some(the bake's time) when a new bake was written.
pub fn run(paths: &BakePaths, log: &dyn Fn(&str)) -> Option<Duration> {
    let want = BakeVersion::RUNTIME;
    let why = match needs_bake(&paths.bake(), want) {
        Ok(why) => why?,
        Err(e) => {
            log(&format!("prop bake: {e}; not baked this launch"));
            return None;
        }
    };
    let bake = paths.bake();
    let Some(game) = paths.game.as_deref() else {
        log(&format!(
            "prop bake: the bake {} is {why}, but no game folder is known (vise-skate.ini game_dir: install.ps1 writes Setup's game folder there); not run",
            bake.display()
        ));
        return None;
    };
    if !game.join(GAME_EXE).is_file() {
        log(&format!("prop bake: the bake {} is {why}, but the game folder {} holds no {GAME_EXE} (vise-skate.ini game_dir); not run", bake.display(), game.display()));
        return None;
    }
    if !paths.exe.is_file() || !paths.names.is_file() {
        let what = if paths.exe.is_file() { &paths.names } else { &paths.exe };
        log(&format!(
            "prop bake: the bake {} is {why}, but {} is not installed (Setup installs it); baked models are read live instead",
            bake.display(),
            what.display()
        ));
        return None;
    }
    let exe = match exe_version(&paths.exe) {
        Ok(v) => v,
        Err(e) => {
            log(&format!("prop bake: {e}; not run"));
            return None;
        }
    };
    if exe != want {
        log(&format!("prop bake: {} writes {exe}, this runtime reads {want}: not run (install them together)", paths.exe.display()));
        return None;
    }
    let now = inputs(paths, exe);
    if let Ok(err) = std::fs::read_to_string(paths.err())
        && err.lines().next() == Some(now.as_str())
        && err.lines().any(|l| l == input_error_line())
    {
        log(&format!(
            "prop bake: the last bake with these inputs failed on them (exit code {BAKE_INPUT_ERROR_EXIT}); not run again until the generator, the names list or the game change, or an install ({})",
            paths.err().display()
        ));
        return None;
    }
    let mut started = start_bake(paths, why, log)?;
    let status = started.child.wait();
    finish(paths, &started, status, log)
}

/// What the bake thread tells the prop cache's IO thread.
pub enum JobMsg {
    Log(String),
    /// The bake finished and renamed its file into place, in this time.
    Done(Duration),
}

/// Runs the job on its own thread ("skatev-prop-bake"); nothing waits for it. Its lines and its end go to `out` (the
/// IO thread's command channel: they wake it).
pub fn spawn(paths: BakePaths, out: std::sync::Arc<dyn Fn(JobMsg) + Send + Sync>) {
    let job_out = std::sync::Arc::clone(&out);
    let spawned = std::thread::Builder::new().name("skatev-prop-bake".into()).spawn(move || {
        let log = |l: &str| job_out(JobMsg::Log(l.to_string()));
        if let Some(took) = run(&paths, &log) {
            job_out(JobMsg::Done(took));
        }
    });
    if let Err(e) = spawned {
        out(JobMsg::Log(format!("prop bake: its thread did not start ({e}); not run")));
    }
}

#[cfg(windows)]
fn no_window(cmd: &mut Command, below_normal: bool) {
    use std::os::windows::process::CommandExt;
    cmd.creation_flags(CREATE_NO_WINDOW | if below_normal { BELOW_NORMAL_PRIORITY_CLASS } else { 0 });
}

#[cfg(not(windows))]
fn no_window(_: &mut Command, _: bool) {}

#[cfg(windows)]
#[link(name = "kernel32")]
unsafe extern "system" {
    fn OpenProcess(access: u32, inherit: i32, pid: u32) -> isize;
    fn GetExitCodeProcess(process: isize, code: *mut u32) -> i32;
    fn GetProcessTimes(process: isize, created: *mut u64, exited: *mut u64, kernel: *mut u64, user: *mut u64) -> i32;
    fn CloseHandle(handle: isize) -> i32;
    fn CreateJobObjectW(attributes: *const std::ffi::c_void, name: *const u16) -> isize;
    fn SetInformationJobObject(job: isize, class: i32, info: *const std::ffi::c_void, len: u32) -> i32;
    fn AssignProcessToJobObject(job: isize, process: isize) -> i32;
    fn MoveFileExW(from: *const u16, to: *const u16, flags: u32) -> i32;
    #[cfg(test)]
    fn IsProcessInJob(process: isize, job: isize, result: *mut i32) -> i32;
}

/// A running process's creation time (FILETIME ticks); None when it is gone (or has exited).
#[cfg(windows)]
fn process_created(pid: u32) -> Option<u64> {
    const PROCESS_QUERY_LIMITED_INFORMATION: u32 = 0x1000;
    const STILL_ACTIVE: u32 = 259;
    let h = unsafe { OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid) };
    if h == 0 {
        return None;
    }
    let (mut code, mut created, mut x) = (0u32, 0u64, [0u64; 3]);
    let running = unsafe { GetExitCodeProcess(h, &mut code) } != 0 && code == STILL_ACTIVE;
    let timed = unsafe { GetProcessTimes(h, &mut created, &mut x[0], &mut x[1], &mut x[2]) } != 0;
    unsafe { CloseHandle(h) };
    (running && timed).then_some(created)
}

#[cfg(not(windows))]
fn process_created(_: u32) -> Option<u64> {
    None
}

/// JOBOBJECT_EXTENDED_LIMIT_INFORMATION (x64).
#[cfg(windows)]
#[repr(C)]
#[derive(Default)]
struct ExtendedLimits {
    per_process_user_time: i64,
    per_job_user_time: i64,
    limit_flags: u32,
    minimum_working_set: usize,
    maximum_working_set: usize,
    active_process_limit: u32,
    affinity: usize,
    priority_class: u32,
    scheduling_class: u32,
    io: [u64; 6],
    process_memory_limit: usize,
    job_memory_limit: usize,
    peak_process_memory: usize,
    peak_job_memory: usize,
}

#[cfg(windows)]
const _: () = assert!(std::mem::size_of::<ExtendedLimits>() == 144);

/// A new job object whose processes end when its last handle closes (Err: what failed, with the Windows error).
#[cfg(windows)]
fn kill_on_close_job() -> Result<isize, String> {
    const JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE: u32 = 0x2000;
    const JOB_OBJECT_EXTENDED_LIMIT_INFORMATION: i32 = 9;
    let job = unsafe { CreateJobObjectW(std::ptr::null(), std::ptr::null()) };
    if job == 0 {
        return Err(format!("CreateJobObjectW: {}", std::io::Error::last_os_error()));
    }
    let info = ExtendedLimits { limit_flags: JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, ..Default::default() };
    let set = unsafe { SetInformationJobObject(job, JOB_OBJECT_EXTENDED_LIMIT_INFORMATION, (&info as *const ExtendedLimits).cast(), std::mem::size_of::<ExtendedLimits>() as u32) };
    if set == 0 {
        let e = std::io::Error::last_os_error();
        unsafe { CloseHandle(job) };
        return Err(format!("SetInformationJobObject: {e}"));
    }
    Ok(job)
}

#[cfg(not(windows))]
fn kill_on_close_job() -> Result<isize, String> {
    Err("no job objects on this system".to_string())
}

/// The bake's job object, made once and never closed: the system closes it when this process ends, which ends the
/// generator with it. Err: it could not be made (logged by each bake start: one a launch).
fn bake_job() -> Result<isize, String> {
    static JOB: std::sync::OnceLock<Result<isize, String>> = std::sync::OnceLock::new();
    JOB.get_or_init(kill_on_close_job).clone()
}

/// Puts `child` in `job`.
#[cfg(windows)]
fn assign(job: isize, child: &Child) -> bool {
    use std::os::windows::io::AsRawHandle;
    unsafe { AssignProcessToJobObject(job, child.as_raw_handle() as isize) != 0 }
}

#[cfg(not(windows))]
fn assign(_: isize, _: &Child) -> bool {
    false
}

#[cfg(all(test, windows))]
fn in_job(child: &Child, job: isize) -> bool {
    use std::os::windows::io::AsRawHandle;
    let mut result = 0;
    unsafe { IsProcessInJob(child.as_raw_handle() as isize, job, &mut result) != 0 && result != 0 }
}

#[cfg(all(test, windows))]
fn close_handle(h: isize) {
    unsafe { CloseHandle(h) };
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::prop_store::{KeptLines, PropStore, BAKE_FILE, RUNTIME_FILE, RUNTIME_GENERATOR};
    use std::collections::BTreeMap;
    use std::sync::{mpsc, Arc, Mutex};
    use std::time::{Duration, Instant};
    use svwc::prop_cache::{read_cache, write_cache, PropFile, FORMAT_VERSION};
    use svwc::prop_model::{build_prop_model, PropModel};

    /// A fresh, empty directory holding `cache\` (and `bake\` when a test installs a generator).
    fn temp(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!(
            "skatev-bakejob-{name}-{}-{}",
            std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()
        ));
        std::fs::create_dir_all(dir.join("cache")).unwrap();
        dir
    }

    fn paths(dir: &Path) -> BakePaths {
        BakePaths { exe: dir.join("bake").join(EXE), names: dir.join("bake").join(NAMES), game: Some(game(dir)), cache_dir: dir.join("cache") }
    }

    /// A stand-in game folder in `dir` (the file the bake job looks for).
    fn game(dir: &Path) -> PathBuf {
        let g = dir.join("game");
        std::fs::create_dir_all(&g).unwrap();
        std::fs::write(g.join(GAME_EXE), b"MZ").unwrap();
        g
    }

    /// A one-triangle model (the face at x = `x`).
    fn face(x: f32) -> PropModel {
        build_prop_model(vec![], vec![([[x, 0., 0.], [x, 1., 0.], [x, 0., 1.]], 1)])
    }

    fn models(keys: impl IntoIterator<Item = u32>, x: f32) -> BTreeMap<u32, PropModel> {
        keys.into_iter().map(|k| (k, face(x))).collect()
    }

    /// A log that keeps its lines.
    #[derive(Default, Clone)]
    struct Lines(Arc<Mutex<Vec<String>>>);
    impl Lines {
        fn log(&self) -> impl Fn(&str) + '_ {
            |l: &str| self.0.lock().unwrap().push(l.to_string())
        }
        fn all(&self) -> Vec<String> {
            self.0.lock().unwrap().clone()
        }
        fn has(&self, part: &str) -> bool {
            self.all().iter().any(|l| l.contains(part))
        }
    }

    /// A stand-in generator in `dir\bake\` (a batch file run as the exe): `--version-number` prints `version`; a bake
    /// runs `script` with the bake's arguments (%7 is --out's file).
    fn fake_generator(dir: &Path, version: &str, script: &str) -> BakePaths {
        let bake = dir.join("bake");
        std::fs::create_dir_all(&bake).unwrap();
        std::fs::write(bake.join(NAMES), "names").unwrap();
        let exe = bake.join("vise-skate-gen.cmd");
        std::fs::write(&exe, format!("@echo off\r\nif \"%~1\"==\"--version-number\" (echo {version}& exit /b 0)\r\n{script}\r\n")).unwrap();
        BakePaths { exe, ..paths(dir) }
    }

    /// A generator that writes `ready.svpm` (beside it) as the bake: to `<out>.tmp`, then renamed over `<out>`.
    fn good_generator(dir: &Path, ready: &BTreeMap<u32, PropModel>) -> BakePaths {
        let p = fake_generator(dir, &runtime_version(), "copy /y \"%~dp0ready.svpm\" \"%~7.tmp\" >nul\r\nmove /y \"%~7.tmp\" \"%~7\" >nul\r\nexit /b 0");
        write_cache(&dir.join("bake").join("ready.svpm"), ready, RUNTIME_GENERATOR).unwrap();
        p
    }

    /// A body of `model` with its 12-triangle box allowed (`dynamic`'s test body).
    fn body(model: u32) -> crate::dynamic::HostBody {
        use bevy_math::{Quat, Vec3};
        let fallback = crate::dynamic::HostBox { tag: 19, center: Vec3::ZERO, rotation: Quat::IDENTITY, half_extents: Vec3::ONE };
        crate::dynamic::HostBody { model, position: Vec3::ZERO, axes: [Vec3::X, Vec3::Y, Vec3::Z], fallback, allow_box: true, velocity: None, grab_point: None, mass_kg: 0.0, held: false, no_reply: false, driven: false }
    }

    /// A running child's priority class (it may have ended: then 0).
    fn priority_class(child: &std::process::Child) -> u32 {
        use std::os::windows::io::AsRawHandle;
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn GetPriorityClass(process: isize) -> u32;
        }
        unsafe { GetPriorityClass(child.as_raw_handle() as isize) }
    }

    /// The calling thread at time-critical priority.
    fn time_critical() {
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn GetCurrentThread() -> isize;
            fn SetThreadPriority(thread: isize, priority: i32) -> i32;
        }
        const THREAD_PRIORITY_TIME_CRITICAL: i32 = 15;
        assert_ne!(unsafe { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL) }, 0);
    }

    fn runtime_version() -> String {
        format!("{FORMAT_VERSION} {RUNTIME_GENERATOR}")
    }

    /// A process that has exited: (its id, the creation time it had).
    fn dead_process() -> (u32, u64) {
        let mut child = std::process::Command::new("cmd").args(["/c", "exit"]).spawn().unwrap();
        let pid = child.id();
        child.wait().unwrap();
        (pid, 1)
    }

    #[test]
    fn needs_bake_when_missing() {
        let dir = temp("missing");

        assert_eq!(needs_bake(&dir.join("cache").join(BAKE_FILE), BakeVersion::RUNTIME), Ok(Some(Why::Missing)));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn needs_bake_on_version_change() {
        // Arrange: a current bake, one of another translation, one of format 1 (header only), one not a bake
        let dir = temp("stale");
        let at = |n: &str| dir.join("cache").join(n);
        write_cache(&at("current.svpm"), &models([1], 2.), RUNTIME_GENERATOR).unwrap();
        write_cache(&at("translation.svpm"), &models([1], 2.), RUNTIME_GENERATOR + 1).unwrap();
        let mut v1 = b"SVPM".to_vec();
        [1u32, RUNTIME_GENERATOR, 0].iter().for_each(|v| v1.extend(v.to_le_bytes()));
        std::fs::write(at("format.svpm"), v1).unwrap();
        std::fs::write(at("garbage.svpm"), b"not a bake").unwrap();
        let newer = BakeVersion { format: FORMAT_VERSION, translation: RUNTIME_GENERATOR + 1 };

        // Act / Assert: each is stale for this runtime's generator; the current one is stale for a newer generator
        for n in ["translation.svpm", "format.svpm", "garbage.svpm"] {
            assert_eq!(needs_bake(&at(n), BakeVersion::RUNTIME), Ok(Some(Why::Stale)), "{n}");
        }
        assert_eq!(needs_bake(&at("current.svpm"), newer), Ok(Some(Why::Stale)));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn no_bake_when_current() {
        let dir = temp("current");
        let bake = dir.join("cache").join(BAKE_FILE);
        write_cache(&bake, &models([1, 2], 2.), RUNTIME_GENERATOR).unwrap();

        assert_eq!(needs_bake(&bake, BakeVersion::RUNTIME), Ok(None));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_bake_that_does_not_open_is_not_stale_and_skips_this_launch() {
        // the bake path is a folder (opening it fails with an IO error that is not "not found")
        let dir = temp("unopenable");
        let p = good_generator(&dir, &models([1], 2.));
        std::fs::create_dir_all(p.bake()).unwrap();
        let lines = Lines::default();

        let needs = needs_bake(&p.bake(), BakeVersion::RUNTIME);
        let done = run(&p, &lines.log());

        // one line, no bake
        assert!(needs.is_err(), "{needs:?}");
        assert!(done.is_none());
        assert_eq!(lines.all().len(), 1, "{:?}", lines.all());
        assert!(lines.has("not baked this launch"), "{:?}", lines.all());
        assert!(!p.lock().exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn the_game_folder_never_comes_from_the_running_exe() {
        // this process's exe folder (in the game: the runner's, not the game's)
        let exe_dir = std::env::current_exe().unwrap().parent().unwrap().to_path_buf();
        let dir = temp("game-folder");
        let cache = dir.join("cache");

        let unknown = BakePaths::for_cache(&cache, None).unwrap();
        let given = BakePaths::for_cache(&cache, Some(&dir.join("game"))).unwrap();

        // only the folder the host gave (vise-skate.ini game_dir), never the exe's
        assert_eq!(unknown.game, None);
        assert_eq!(given.game.as_deref(), Some(dir.join("game").as_path()));
        assert_ne!(unknown.game.as_deref(), Some(exe_dir.as_path()));
        assert_eq!(given.exe, dir.join("bake").join(EXE));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn no_game_folder_is_one_line_and_no_bake() {
        // a missing bake and an installed generator, but no game folder (none given, and one without the game)
        let dir = temp("no-game");
        let p = good_generator(&dir, &models([1], 2.));
        let none = BakePaths { game: None, ..p.clone() };
        let empty = BakePaths { game: Some(dir.join("cache")), ..p.clone() };

        for q in [none, empty] {
            let lines = Lines::default();

            let done = run(&q, &lines.log());

            assert!(done.is_none());
            assert_eq!(lines.all().len(), 1, "{:?}", lines.all());
            assert!(lines.has("game folder"), "{:?}", lines.all());
            assert!(!q.lock().exists() && !q.bake().exists());
        }
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn the_bake_runs_in_background_mode_on_half_the_cores() {
        let dir = temp("command");
        let p = paths(&dir);

        let cmd = bake_command(&p, p.game.as_deref().unwrap());

        let args: Vec<String> = cmd.get_args().map(|a| a.to_string_lossy().into_owned()).collect();
        let cores = std::thread::available_parallelism().unwrap().get();
        let jobs = args.iter().position(|a| a == "--jobs").map(|i| args[i + 1].clone());
        assert!(args.iter().any(|a| a == "--background"), "{args:?}");
        assert_eq!(jobs, Some((cores / 2).max(1).to_string()), "{args:?}");
        assert_eq!(args[6], p.bake().to_string_lossy(), "--out stays the 7th argument: {args:?}");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn the_bake_process_is_in_the_kill_on_close_job() {
        // a generator that runs for a moment
        let dir = temp("job");
        let p = fake_generator(&dir, &runtime_version(), "ping -n 2 127.0.0.1 >nul\r\nexit /b 0");

        let mut started = start_bake(&p, Why::Missing, &Lines::default().log()).unwrap();

        assert!(in_job(&started.child, bake_job().expect("the bake job object")));
        started.child.wait().unwrap();
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn closing_the_job_ends_its_processes() {
        // a long-running process in a kill-on-close job
        let job = kill_on_close_job().unwrap();
        let mut child = std::process::Command::new("ping").args(["-n", "60", "127.0.0.1"]).stdout(Stdio::null()).spawn().unwrap();
        assert!(assign(job, &child));

        close_handle(job);

        // it ends at once
        let deadline = Instant::now() + Duration::from_secs(10);
        while child.try_wait().unwrap().is_none() && Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(10));
        }
        assert!(child.try_wait().unwrap().is_some(), "the process outlived its job");
    }

    #[test]
    fn the_lock_is_released_only_if_it_is_ours() {
        // a bake started, then its lock replaced by another bake's
        let dir = temp("lock-ours");
        let p = good_generator(&dir, &models([1], 2.));
        let mut started = start_bake(&p, Why::Missing, &Lines::default().log()).unwrap();
        let status = started.child.wait();
        std::fs::write(p.lock(), "4 5").unwrap();

        finish(&p, &started, status, &Lines::default().log());

        assert_eq!(std::fs::read_to_string(p.lock()).unwrap(), "4 5");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_bake_made_meanwhile_is_not_made_again() {
        // the bake was missing when looked at, and is current by the time the lock is taken
        let dir = temp("meanwhile");
        let p = good_generator(&dir, &models([1], 2.));
        write_cache(&p.bake(), &models([1], 2.), RUNTIME_GENERATOR).unwrap();

        let started = start_bake(&p, Why::Missing, &Lines::default().log());

        // nothing runs, the lock is released
        assert!(started.is_none());
        assert!(!p.lock().exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    /// Stderr `boom` with a line end, and without one.
    const BOOM_LINE: &str = "echo boom 1>&2";
    const BOOM_NO_END: &str = "<nul set /p \"=boom\" 1>&2";

    /// A generator that counts its runs (`bake\runs.txt`), writes to stderr (`stderr`, a cmd line), and exits `code`.
    fn failing_generator(dir: &Path, stderr: &str, code: &str) -> (BakePaths, impl Fn() -> usize + use<>) {
        let p = fake_generator(dir, &runtime_version(), &format!("echo run>> \"%~dp0runs.txt\"\r\n{stderr}\r\nexit /b {code}"));
        let file = dir.join("bake").join("runs.txt");
        (p, move || std::fs::read_to_string(&file).unwrap_or_default().lines().count())
    }

    #[test]
    fn an_input_error_is_not_run_again_with_the_same_inputs() {
        // Arrange: a generator that fails on its inputs (its dedicated exit code), stderr with no line end
        let dir = temp("same-inputs");
        let (p, runs) = failing_generator(&dir, BOOM_NO_END, &svwc::prop_cache::BAKE_INPUT_ERROR_EXIT.to_string());
        let lines = Lines::default();

        // Act: twice with the same inputs, then once with a new names list
        run(&p, &lines.log());
        let err = std::fs::read_to_string(p.cache_dir.join(ERR_FILE)).unwrap();
        run(&p, &lines.log());
        let after_same = runs();
        std::fs::write(&p.names, "names, rebuilt").unwrap();
        run(&p, &lines.log());

        // Assert: the error file names the inputs (the generator's version first), the generator's output and the
        // failure on a line of its own; the same inputs are not run again (one line says so); new inputs are
        assert!(err.lines().next().unwrap().contains(&runtime_version()), "{err}");
        assert!(err.contains("boom"), "{err}");
        assert!(err.lines().any(|l| l.starts_with("failed:") && l.contains(&format!("exit code {}", svwc::prop_cache::BAKE_INPUT_ERROR_EXIT))), "{err}");
        assert_eq!(after_same, 1);
        assert!(lines.has("not run again"), "{:?}", lines.all());
        assert_eq!(runs(), 2);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_crash_kill_or_out_of_memory_exit_is_not_remembered() {
        // 0xC0000005 access violation, 0xC0000409 fail-fast (Rust's abort, its out-of-memory end), 0xC00000FD stack
        // overflow, 1 (an ordinary error, and Task Manager's kill), 3 (a C abort)
        for code in ["-1073741819", "-1073740791", "-1073741571", "1", "3"] {
            let dir = temp("crash");
            let (p, runs) = failing_generator(&dir, BOOM_LINE, code);
            let lines = Lines::default();

            run(&p, &lines.log());
            run(&p, &lines.log());

            // run again at the next start, the failure still logged
            assert_eq!(runs(), 2, "exit {code}: {:?}", lines.all());
            assert!(!lines.has("not run again"), "exit {code}: {:?}", lines.all());
            assert_eq!(lines.all().iter().filter(|l| l.starts_with("prop bake: failed")).count(), 2, "exit {code}");
            std::fs::remove_dir_all(&dir).unwrap();
        }
    }

    #[test]
    fn a_changed_game_exe_clears_the_memo() {
        // an input error remembered
        let dir = temp("game-changed");
        let (p, runs) = failing_generator(&dir, BOOM_LINE, &svwc::prop_cache::BAKE_INPUT_ERROR_EXIT.to_string());
        run(&p, &Lines::default().log());

        // the game is updated (a new exe in the same folder), then the next start
        std::fs::write(p.game.as_ref().unwrap().join(GAME_EXE), b"MZ, a newer build").unwrap();
        run(&p, &Lines::default().log());

        assert_eq!(runs(), 2);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_lock_is_created_only_when_none_exists() {
        let dir = temp("move-new");
        let (temp_a, temp_b, lock) = (dir.join("a.tmp"), dir.join("b.tmp"), dir.join("cache").join(LOCK_FILE));
        std::fs::write(&temp_a, "1 2").unwrap();
        std::fs::write(&temp_b, "3 4").unwrap();

        // moved into place by name (no hard link: FAT and exFAT have none), never over another lock
        let first = move_new(&temp_a, &lock);
        let second = move_new(&temp_b, &lock);

        assert!(matches!(first, Ok(true)), "{first:?}");
        assert!(matches!(second, Ok(false)), "{second:?}");
        assert_eq!(std::fs::read_to_string(&lock).unwrap(), "1 2");
        assert!(!temp_a.exists(), "the winner's temp file became the lock");
        assert!(temp_b.exists(), "the loser's temp file is left to its caller");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn racing_lock_takers_have_one_winner() {
        let dir = temp("lock-race");
        let lock = dir.join("cache").join(LOCK_FILE);

        // 8 threads take the lock at once, each with its own line
        let won: Vec<(usize, bool)> = std::thread::scope(|s| {
            let handles: Vec<_> = (0..8).map(|i| {
                let lock = lock.clone();
                s.spawn(move || (i, take_lock(&lock, &format!("{i} {i}")).unwrap()))
            }).collect();
            handles.into_iter().map(|h| h.join().unwrap()).collect()
        });

        // one winner, the lock holds its line whole, no temp file is left
        let winners: Vec<usize> = won.iter().filter(|w| w.1).map(|w| w.0).collect();
        assert_eq!(winners.len(), 1, "{won:?}");
        assert_eq!(std::fs::read_to_string(&lock).unwrap(), format!("{0} {0}", winners[0]));
        let left: Vec<_> = std::fs::read_dir(dir.join("cache")).unwrap().map(|e| e.unwrap().file_name()).collect();
        assert_eq!(left.len(), 1, "{left:?}");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_killed_bake_is_run_again() {
        // the error file of a bake that never finished (its inputs, no failure)
        let dir = temp("killed-again");
        let p = good_generator(&dir, &models([1], 2.));
        let v = exe_version(&p.exe).unwrap();
        std::fs::write(p.cache_dir.join(ERR_FILE), format!("{}\n", inputs(&p, v))).unwrap();

        let done = run(&p, &Lines::default().log());

        assert!(done.is_some());
        assert!(p.bake().exists());
        assert!(!p.cache_dir.join(ERR_FILE).exists(), "a bake that worked leaves no error file");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn the_version_line_is_format_then_translation() {
        assert_eq!(BakeVersion::parse("2 4\r\n"), Some(BakeVersion { format: 2, translation: 4 }));
        assert_eq!(BakeVersion::parse(""), None);
        assert_eq!(BakeVersion::parse("2"), None);
        assert_eq!(BakeVersion::parse("2 4 5"), None);
        assert_eq!(BakeVersion::RUNTIME, BakeVersion { format: FORMAT_VERSION, translation: RUNTIME_GENERATOR });
    }

    #[test]
    fn stale_lock_is_cleared() {
        // a lock left by a bake whose process is gone
        let dir = temp("stale-lock");
        let p = good_generator(&dir, &models([1], 2.));
        let (pid, created) = dead_process();
        std::fs::write(p.lock(), format!("{pid} {created}")).unwrap();
        let lines = Lines::default();

        let started = start_bake(&p, Why::Missing, &lines.log());

        // the bake runs at below-normal priority, its lock names it
        let mut child = started.expect("a stale lock does not block the bake").child;
        assert_eq!(priority_class(&child), BELOW_NORMAL_PRIORITY_CLASS);
        assert!(std::fs::read_to_string(p.lock()).unwrap().starts_with(&format!("{} ", child.id())));
        assert!(lines.has("stale"), "{:?}", lines.all());
        assert!(lines.has("prop bake: started (missing)"), "{:?}", lines.all());
        child.wait().unwrap();
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn live_lock_blocks_second_bake() {
        // a lock held by a running process (this one), and its bake's temp file
        let dir = temp("live-lock");
        let p = good_generator(&dir, &models([1], 2.));
        let lock = Lock::of_this_process().unwrap();
        std::fs::write(p.lock(), lock.line()).unwrap();
        std::fs::write(p.temp(), b"being written").unwrap();
        let lines = Lines::default();

        let started = start_bake(&p, Why::Missing, &lines.log());

        // no second bake; the running one's lock and file are left alone
        assert!(started.is_none());
        assert!(lines.has("already running"), "{:?}", lines.all());
        assert_eq!(std::fs::read_to_string(p.lock()).unwrap(), lock.line());
        assert!(p.temp().exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn killed_bake_leaves_cache_usable() {
        // Arrange: a bake killed while writing (its temp file and lock left behind) over a good bake and runtime cache
        let dir = temp("killed");
        let p = paths(&dir);
        write_cache(&p.cache_dir.join(BAKE_FILE), &models([1], 2.), RUNTIME_GENERATOR).unwrap();
        write_cache(&p.cache_dir.join(RUNTIME_FILE), &models([2], 3.), RUNTIME_GENERATOR).unwrap();
        std::fs::write(p.temp(), b"SVPM half a bake").unwrap();
        let (pid, created) = dead_process();
        std::fs::write(p.lock(), format!("{pid} {created}")).unwrap();

        // Act: the next start
        let log = KeptLines::default();
        let mut store = PropStore::open(Some(&p.cache_dir), Arc::default(), log.log());
        store.sync();

        // Assert: the leftovers are gone, both files load
        assert!(!p.temp().exists(), "{:?}", log.all());
        assert!(!p.lock().exists(), "{:?}", log.all());
        assert!(store.in_bake(1));
        assert!(store.runtime.contains(2));
        drop(store);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_failed_bake_is_logged_with_its_exit_code_and_error() {
        // a generator that writes half its temp file, says why on stderr and exits 3
        let dir = temp("failed");
        let p = fake_generator(&dir, &runtime_version(), "echo partial> \"%~7.tmp\"\r\necho boom: the archives did not open 1>&2\r\nexit /b 3");
        let lines = Lines::default();

        let done = run(&p, &lines.log());

        assert!(done.is_none());
        let failed: Vec<String> = lines.all().into_iter().filter(|l| l.starts_with("prop bake: failed")).collect();
        assert_eq!(failed.len(), 1, "{:?}", lines.all());
        assert!(failed[0].contains("exit code 3") && failed[0].contains("boom: the archives did not open"), "{failed:?}");
        assert!(!p.temp().exists());
        assert!(!p.lock().exists());
        assert!(!p.bake().exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_generator_of_another_version_is_not_run() {
        // the installed generator writes a translation this runtime does not read
        let dir = temp("other-version");
        let p = fake_generator(&dir, &format!("{FORMAT_VERSION} {}", RUNTIME_GENERATOR + 1), "echo x> \"%~7\"\r\nexit /b 0");
        let lines = Lines::default();

        let done = run(&p, &lines.log());

        // one line says why; nothing ran
        assert!(done.is_none());
        assert!(lines.has("not run"), "{:?}", lines.all());
        assert!(!p.lock().exists() && !p.bake().exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn no_installed_generator_is_one_line() {
        let dir = temp("no-exe");
        let lines = Lines::default();

        let done = run(&paths(&dir), &lines.log());

        assert!(done.is_none());
        assert_eq!(lines.all().len(), 1, "{:?}", lines.all());
        assert!(lines.has("prop bake:") && lines.has("missing"), "{:?}", lines.all());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_finished_bake_is_logged_when_it_lands_without_a_worker_tick() {
        // Arrange: no bake yet; the installed generator writes models 1 to 3
        let dir = temp("finished");
        let p = good_generator(&dir, &models([1, 2, 3], 2.));
        let counts = Arc::new(crate::prop_store::ShapeCounts::default());
        let log = KeptLines::default();
        let mut t = crate::dynamic::Templates::open(Some(&p.cache_dir), Arc::clone(&counts), Some(p.clone()), log.log());
        let start = Instant::now();
        let deadline = start + 3 * crate::prop_store::BAKE_POLL;

        // Act: no tick (before skating the worker never polls the store) until the runtime log has the bake's end
        while Instant::now() < deadline && !log.all().iter().any(|m| m.contains("loaded")) {
            std::thread::sleep(Duration::from_millis(20));
        }
        let took = start.elapsed();
        let lines = log.all();
        let messages = t.geometry(&[]).1;

        // Assert: started, then loaded with its model count, in the runtime log as they happen, sooner than one poll
        // interval (the job's lines and its end wake the IO thread); nothing waited for the worker; the plugin's
        // counts see the new bake after its next tick
        assert!(took < crate::prop_store::BAKE_POLL, "{took:?}: {lines:?}");
        assert!(lines.iter().any(|m| m.starts_with("prop bake: started (missing)")), "{lines:?}");
        assert!(lines.iter().any(|m| m.starts_with("prop bake: 3 models in ") && m.ends_with(", loaded")), "{lines:?}");
        assert!(!messages.iter().any(|m| m.starts_with("prop bake:") || m.starts_with("prop cache:")), "{messages:?}");
        assert_eq!(counts.triangles(2), 1);
        assert!(!p.lock().exists());
        drop(t);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn bake_swap_during_runtime_writes() {
        // One thread adds live reads (the runtime cache is rewritten) and swaps in each new bake; one writes and renames
        // props.svpm over and over (the bake process); one looks models up (the plugin's counts) for 2 s. Every lookup
        // returns within 1 ms and finds its model; both files parse afterwards; nothing hangs (10 s). The worker's
        // ticks are printed, not bounded: after each swap they install the new bake's models (CPU work, a debug build).
        let (done_tx, done_rx) = mpsc::channel();
        std::thread::spawn(move || {
            let dir = temp("swap");
            let cache = dir.join("cache");
            let baked: Vec<u32> = (1..=40).collect();
            write_cache(&cache.join(BAKE_FILE), &models(baked.clone(), 2.), RUNTIME_GENERATOR).unwrap();
            let counts = Arc::new(crate::prop_store::ShapeCounts::default());
            // the worker's caches, loaded before the clock starts; its IO thread also looks for a new bake on disk every
            // millisecond (its own poll path runs under the renames too)
            let mut t = crate::dynamic::Templates::with_poll(Some(&cache), Arc::clone(&counts), Duration::from_millis(1), KeptLines::default().log());
            t.sync_store();
            let run_for = Duration::from_secs(2);
            let start = Instant::now();
            let (bakes_tx, bakes_rx) = mpsc::channel::<Arc<PropFile>>();

            // the bake process: a new props.svpm (temp file and rename), opened as the runtime opens one
            let writer_cache = cache.clone();
            let writer_baked = baked.clone();
            let writer = std::thread::spawn(move || {
                let mut rounds = 0u32;
                while start.elapsed() < run_for {
                    rounds += 1;
                    let mut m = models(writer_baked.clone(), 2. + rounds as f32);
                    m.extend(models(1000 + rounds..1000 + rounds + 5, 1.));
                    write_cache(&writer_cache.join(BAKE_FILE), &m, RUNTIME_GENERATOR).unwrap();
                    let file = crate::prop_store::load_bake(&writer_cache.join(BAKE_FILE), &|_| {});
                    assert!(file.index().len() > 0, "a renamed bake opens");
                    if bakes_tx.send(file).is_err() {
                        break;
                    }
                }
                rounds
            });

            // the plugin: triangle counts of baked models, from another thread
            let reader_counts = Arc::clone(&counts);
            let reader_baked = baked.clone();
            let reader = std::thread::spawn(move || {
                // as the game thread the plugin asks from: not preempted by the test's other threads (a lookup that
                // waits on a lock still shows)
                time_critical();
                let (mut lookups, mut slowest, mut missing) = (0u64, Duration::ZERO, 0u64);
                while start.elapsed() < run_for {
                    for &m in &reader_baked {
                        let t = Instant::now();
                        let n = reader_counts.triangles(m);
                        slowest = slowest.max(t.elapsed());
                        lookups += 1;
                        missing += u64::from(n == 0);
                    }
                }
                (lookups, slowest, missing)
            });

            // the worker: live reads (kept in the runtime cache, written at once by sync), new bakes, lookups
            let bodies: Vec<crate::dynamic::HostBody> = baked.iter().map(|&m| body(m)).collect();
            let (mut swaps, mut live, mut slowest_tick, mut ticks) = (0u32, 0u32, Duration::ZERO, Vec::new());
            while start.elapsed() < run_for {
                live += 1;
                t.live(5000 + live, face(4.), "test live read", &mut Vec::new());
                while let Ok(file) = bakes_rx.try_recv() {
                    t.reload_bake(file);
                    swaps += 1;
                }
                let tick = Instant::now();
                t.geometry(&bodies);
                slowest_tick = slowest_tick.max(tick.elapsed());
                ticks.push(tick.elapsed());
                if live % 10 == 0 {
                    t.sync_store();
                }
            }
            ticks.sort();
            println!("ticks: median {:?}, p99 {:?}, max {:?}", ticks[ticks.len() / 2], ticks[ticks.len() * 99 / 100], ticks[ticks.len() - 1]);
            let rounds = writer.join().unwrap();
            let (lookups, slowest, missing) = reader.join().unwrap();
            while let Ok(file) = bakes_rx.try_recv() {
                t.reload_bake(file);
            }
            t.sync_store();
            let (g, _) = t.geometry(&bodies);
            t.sync_store();
            let (g2, _) = t.geometry(&bodies);
            drop(t);

            let runtime = read_cache(std::fs::read(cache.join(RUNTIME_FILE)).unwrap());
            let bake = PropFile::open(&cache.join(BAKE_FILE));
            let _ = std::fs::remove_dir_all(&dir);
            let _ = done_tx.send((rounds, swaps, live, lookups, slowest, missing, slowest_tick, g.triangles.len(), g2.triangles.len(), runtime.map(|r| r.len()), bake.map(|b| b.index().len())));
        });
        let (rounds, swaps, live, lookups, slowest, missing, slowest_tick, _first, last, runtime, bake) =
            done_rx.recv_timeout(Duration::from_secs(10)).expect("the swap test finished within 10 s (nothing hung)");
        println!("{rounds} bakes written, {swaps} swapped in, {live} live reads, {lookups} lookups (slowest {slowest:?}), slowest tick {slowest_tick:?}");
        assert!(rounds > 1 && swaps > 1 && live > 1 && lookups > 0);
        assert!(slowest <= Duration::from_millis(1), "slowest lookup {slowest:?}");
        assert_eq!(missing, 0, "every baked model is found by every lookup");
        assert_eq!(last, 40, "every body has its baked face once the last bake's models arrived");
        assert!(runtime.is_ok_and(|n| n > 0), "the runtime cache parses");
        assert!(bake.is_ok_and(|n| n == 45), "the bake parses");
    }

    /// The real generator run by the runtime's bake job, end to end through `Templates`: the
    /// environment names the installed generator (`SVPM_BAKE_EXE`), its names list (`SVPM_BAKE_NAMES`), the game folder
    /// (`SVPM_BAKE_GAME`) and an empty cache folder (`SVPM_BAKE_CACHE`). Prints the log lines and the time to loaded.
    /// `cargo test -p skatev-runtime --release prop_bake_job::tests::real_bake_job -- --ignored --nocapture`
    #[test]
    #[ignore]
    fn real_bake_job() {
        let var = |k: &str| PathBuf::from(std::env::var(k).unwrap_or_else(|_| panic!("{k}")));
        let p = BakePaths { exe: var("SVPM_BAKE_EXE"), names: var("SVPM_BAKE_NAMES"), game: Some(var("SVPM_BAKE_GAME")), cache_dir: var("SVPM_BAKE_CACHE") };
        std::fs::create_dir_all(&p.cache_dir).unwrap();
        let counts = Arc::new(crate::prop_store::ShapeCounts::default());
        let started = Instant::now();
        let log: crate::worker::Log = Arc::new(move |m: &str| println!("{:7.2} s  {m}", started.elapsed().as_secs_f64()));
        let kept = KeptLines::default();
        let keep = kept.log();
        let mut t = crate::dynamic::Templates::open(Some(&p.cache_dir), Arc::clone(&counts), Some(p.clone()), Arc::new(move |m: &str| {
            log(m);
            keep(m);
        }));
        let (mut slowest_tick, mut ticks) = (Duration::ZERO, 0u32);
        while started.elapsed() < Duration::from_secs(600) && !kept.all().iter().any(|m| m.starts_with("prop bake: ") && (m.ends_with(", loaded") || m.contains("failed"))) {
            let tick = Instant::now();
            let _ = t.geometry(&[]);
            slowest_tick = slowest_tick.max(tick.elapsed());
            ticks += 1;
            std::thread::sleep(Duration::from_millis(16));
        }
        println!("{ticks} ticks of the worker meanwhile, the slowest {slowest_tick:?}; to loaded {:.1} s", started.elapsed().as_secs_f64());
        let file = PropFile::open(&p.bake()).unwrap();
        let some = file.index().models().nth(file.index().len() / 2).unwrap();
        assert_eq!(counts.triangles(some), file.index().triangles(some).unwrap());
        assert!(!p.lock().exists() && !p.temp().exists());
        drop(t);
    }
}
