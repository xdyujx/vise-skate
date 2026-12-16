//! Crash and stall diagnostics inside GTA's process.
//!
//! GTA's own unhandled-exception filter ends the process without a Windows
//! error report, and a Rust abort (a panic that cannot unwind) leaves
//! nothing in the log. This module records, in the runtime log's folder:
//! - every panic, synchronously, with its thread and backtrace (the panic
//!   hook runs before any abort);
//! - first-chance fatal exceptions (vectored handler, first in line): code,
//!   address as module + offset, thread; a minidump for the first few. Only
//!   our own module and stack overflows make the faulting thread wait; other
//!   modules' faults are written asynchronously (or dropped while the reporter
//!   is busy) and the game's `0xC000001D` traps are only counted;
//! - unhandled fatal exceptions (the last-chance filter), synchronously;
//! - a watchdog: a runtime thread busy in one stage for over 4 s, and the
//!   private heap growing past 1 GB (with a minidump, once).
#![cfg(windows)]

use std::ffi::c_void;
use std::fs::File;
use std::io::Write;
use std::os::windows::io::AsRawHandle;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicIsize, AtomicU32, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Mutex, OnceLock};
use std::time::{Duration, Instant};

#[repr(C)]
struct ExceptionRecord {
    code: u32,
    flags: u32,
    record: *mut ExceptionRecord,
    address: *mut c_void,
    count: u32,
    info: [usize; 15],
}

#[repr(C)]
struct ExceptionPointers {
    record: *mut ExceptionRecord,
    context: *mut c_void,
}

#[repr(C, packed(4))]
struct DumpException {
    thread: u32,
    pointers: *mut ExceptionPointers,
    client: i32,
}

#[repr(C)]
#[derive(Default)]
struct MemoryCounters {
    cb: u32,
    page_faults: u32,
    peak_working_set: usize,
    working_set: usize,
    quota_peak_paged: usize,
    quota_paged: usize,
    quota_peak_nonpaged: usize,
    quota_nonpaged: usize,
    pagefile: usize,
    peak_pagefile: usize,
    private: usize,
}

#[link(name = "kernel32")]
unsafe extern "system" {
    fn GetModuleHandleW(name: *const u16) -> isize;
    fn GetTickCount64() -> u64;
    fn Sleep(ms: u32);
    fn ResetEvent(event: isize) -> i32;
    fn SetUnhandledExceptionFilter(filter: unsafe extern "system" fn(*mut ExceptionPointers) -> i32) -> *mut c_void;
    fn AddVectoredExceptionHandler(first: u32, handler: unsafe extern "system" fn(*mut ExceptionPointers) -> i32) -> *mut c_void;
    fn GetModuleHandleExW(flags: u32, address: *const u16, module: *mut isize) -> i32;
    fn GetModuleFileNameW(module: isize, name: *mut u16, size: u32) -> u32;
    fn GetCurrentThreadId() -> u32;
    fn GetCurrentProcess() -> isize;
    fn GetCurrentProcessId() -> u32;
    fn K32GetProcessMemoryInfo(process: isize, counters: *mut MemoryCounters, cb: u32) -> i32;
    fn CreateEventW(attributes: *const c_void, manual: i32, initial: i32, name: *const u16) -> isize;
    fn SetEvent(event: isize) -> i32;
    fn WaitForSingleObject(handle: isize, ms: u32) -> u32;
    fn RtlCaptureStackBackTrace(skip: u32, count: u32, frames: *mut *mut c_void, hash: *mut u32) -> u16;
}

#[link(name = "dbghelp")]
unsafe extern "system" {
    fn MiniDumpWriteDump(
        process: isize,
        pid: u32,
        file: *mut c_void,
        kind: u32,
        exception: *const DumpException,
        user: *const c_void,
        callback: *const c_void,
    ) -> i32;
}

const EXCEPTION_CONTINUE_SEARCH: i32 = 0;
/// MiniDumpWithIndirectlyReferencedMemory | WithProcessThreadData |
/// WithThreadInfo | WithUnloadedModules: stacks and what they point at, a few
/// MB. Not WithDataSegs: GTA's data sections made dumps too big for players
/// to send (2026-10-10); the stack line in the log carries the call chain.
const DUMP_KIND: u32 = 0x40 | 0x100 | 0x1000 | 0x20;

struct State {
    dir: PathBuf,
    log: Mutex<Option<File>>,
    start: Instant,
}

static STATE: OnceLock<State> = OnceLock::new();
static LINES: AtomicUsize = AtomicUsize::new(0);
static DUMPS: AtomicUsize = AtomicUsize::new(0);
static OWN_BASE: AtomicUsize = AtomicUsize::new(0);

/// Runtime thread stages the watchdog watches: a stage code and when it
/// was entered (ms since install; 0 = idle), reported past `limit` ms.
pub struct Stage {
    pub name: &'static str,
    limit: u64,
    code: AtomicU32,
    since: AtomicU64,
}

impl Stage {
    const fn new(name: &'static str, limit: u64) -> Stage {
        Stage { name, limit, code: AtomicU32::new(0), since: AtomicU64::new(0) }
    }
    pub fn enter(&self, code: u32) {
        self.code.store(code, Ordering::Relaxed);
        self.since.store(now_ms().max(1), Ordering::Relaxed);
    }
    pub fn leave(&self) {
        self.since.store(0, Ordering::Relaxed);
    }
}

pub static AUDIO: Stage = Stage::new("skatev-audio", 4000);
pub static WORKER: Stage = Stage::new("skatev-skate", 4000);
/// The session preload (14-38 s in players' logs); a player's never finished.
pub static PRELOAD: Stage = Stage::new("skatev-preload", 120_000);

fn now_ms() -> u64 {
    STATE.get().map_or(0, |s| s.start.elapsed().as_millis() as u64)
}

fn write_line(text: &str) {
    let Some(s) = STATE.get() else { return };
    if let Ok(mut f) = s.log.try_lock()
        && let Some(f) = f.as_mut()
    {
        let _ = writeln!(f, "[{:>9.3}] {text}", s.start.elapsed().as_secs_f64());
        let _ = f.flush();
    }
}

fn module_of(address: usize) -> (usize, String) {
    let mut base = 0isize;
    // FROM_ADDRESS | UNCHANGED_REFCOUNT
    if unsafe { GetModuleHandleExW(0x4 | 0x2, address as *const u16, &mut base) } == 0 {
        return (0, "?".into());
    }
    let mut name = [0u16; 260];
    let n = unsafe { GetModuleFileNameW(base, name.as_mut_ptr(), name.len() as u32) } as usize;
    let full = String::from_utf16_lossy(&name[..n.min(name.len())]);
    let short = full.rsplit(['\\', '/']).next().unwrap_or(&full).to_string();
    (base as usize, short)
}

fn dump(tag: &str, thread: u32, pointers: usize) {
    let Some(s) = STATE.get() else { return };
    let stamp = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs());
    let path = s.dir.join(format!("SkateVRuntime-{stamp}-{}-{tag}.dmp", DUMPS.load(Ordering::Relaxed)));
    let Ok(file) = File::create(&path) else { return };
    let info = DumpException { thread, pointers: pointers as *mut ExceptionPointers, client: 0 };
    let ok = unsafe {
        MiniDumpWriteDump(
            GetCurrentProcess(),
            GetCurrentProcessId(),
            file.as_raw_handle(),
            DUMP_KIND,
            if pointers != 0 { &info } else { std::ptr::null() },
            std::ptr::null(),
            std::ptr::null(),
        )
    };
    write_line(&format!("crash: minidump {} {}", path.display(), if ok != 0 { "written" } else { "FAILED" }));
}

fn fatal(code: u32) -> Option<&'static str> {
    Some(match code {
        0xC000_0005 => "access violation",
        0xC000_00FD => "stack overflow",
        0xC000_001D => "illegal instruction",
        0xC000_0094 => "integer divide by zero",
        0xC000_0096 => "privileged instruction",
        0xC000_0374 => "heap corruption",
        0xC000_0409 => "fail fast",
        _ => return None,
    })
}

/// The pending exception, handed to the reporter thread (the faulting
/// thread's own stack may be spent).
static BUSY: AtomicBool = AtomicBool::new(false);
static OWNER_TID: AtomicU32 = AtomicU32::new(0);
static REPORTER_TID: AtomicU32 = AtomicU32::new(0);
static P_KIND: AtomicU32 = AtomicU32::new(0);
static PREV_FILTER: AtomicUsize = AtomicUsize::new(0);
static OWN_END: AtomicUsize = AtomicUsize::new(0);
static LAST_DUMP_ADDR: AtomicUsize = AtomicUsize::new(0);
static LAST_DUMP_TID: AtomicU32 = AtomicU32::new(0);
static UNHANDLED_DUMPS: AtomicUsize = AtomicUsize::new(0);
static TRAPS: AtomicUsize = AtomicUsize::new(0);
static DROPS: AtomicUsize = AtomicUsize::new(0);
static P_SYNC: AtomicBool = AtomicBool::new(false);
static P_CODE: AtomicU32 = AtomicU32::new(0);
static P_ADDRESS: AtomicUsize = AtomicUsize::new(0);
static P_ACCESS: [AtomicUsize; 3] = [AtomicUsize::new(0), AtomicUsize::new(0), AtomicUsize::new(0)];
static P_THREAD: AtomicU32 = AtomicU32::new(0);
static P_POINTERS: AtomicUsize = AtomicUsize::new(0);
/// The faulting thread's return addresses (through the exception dispatch).
static P_FRAMES: [AtomicUsize; 48] = [const { AtomicUsize::new(0) }; 48];
static P_FRAME_COUNT: AtomicUsize = AtomicUsize::new(0);
/// Fault addresses already reported, and how often they came back.
static SEEN: [AtomicUsize; 16] = [const { AtomicUsize::new(0) }; 16];
static SEEN_COUNT: AtomicUsize = AtomicUsize::new(0);
static REPEATS: AtomicUsize = AtomicUsize::new(0);
static REQUEST: AtomicIsize = AtomicIsize::new(0);
static DONE: AtomicIsize = AtomicIsize::new(0);

/// What the vectored handler does with a first-chance exception.
#[derive(Debug, PartialEq, Eq)]
enum Action {
    /// Not a fatal code: not ours to look at.
    Ignore,
    /// Count only: the recompiled game raises `0xC000001D` constantly as its own
    /// trap mechanism and resolves it (2-3k per second in players' sessions).
    Count,
    /// Our module or a stack overflow: the thread may be about to die, so it
    /// waits for the reporter (line, stack, minidump with the exception).
    Sync,
    /// Another module: handed to the reporter without waiting (line and stack
    /// only); dropped if it is busy.
    Async,
}

/// Where a fault address lies.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Where {
    Own,
    /// The main exe, the larp image, or no module at all (generated code).
    Game,
    Other,
}

fn classify(code: u32, at: Where) -> Action {
    if fatal(code).is_none() {
        Action::Ignore
    } else if at == Where::Own || code == 0xC000_00FD {
        Action::Sync
    } else if code == 0xC000_001D && at == Where::Game {
        Action::Count
    } else {
        Action::Async
    }
}

fn base_of(address: usize) -> usize {
    let mut base = 0isize;
    // FROM_ADDRESS | UNCHANGED_REFCOUNT
    if unsafe { GetModuleHandleExW(0x4 | 0x2, address as *const u16, &mut base) } == 0 { 0 } else { base as usize }
}

/// SizeOfImage from the PE header of a loaded module.
fn image_size(base: usize) -> usize {
    unsafe {
        let lfanew = *((base + 0x3C) as *const u32) as usize;
        *((base + lfanew + 24 + 56) as *const u32) as usize
    }
}

/// Whether the module at `base` is the game image: the main exe or `larp-image*`.
/// No allocation: this runs inside the exception handler.
fn is_game_image(base: usize) -> bool {
    if base as isize == unsafe { GetModuleHandleW(std::ptr::null()) } {
        return true;
    }
    let mut name = [0u16; 260];
    let n = (unsafe { GetModuleFileNameW(base as isize, name.as_mut_ptr(), name.len() as u32) } as usize).min(name.len());
    let start = name[..n].iter().rposition(|&c| c == b'\\' as u16 || c == b'/' as u16).map_or(0, |i| i + 1);
    let prefix = b"larp-image";
    name[start..n].len() >= prefix.len()
        && name[start..start + prefix.len()].iter().zip(prefix).all(|(&c, &p)| c < 128 && (c as u8).to_ascii_lowercase() == p)
}

const GAME_SLOTS: usize = 16;
const OTHER_SLOTS: usize = 8;
/// Known address ranges (base, end) of faulting modules, filled on the first
/// fault from each: the game image (and 4 KB pages of generated code with no
/// module), and other DLLs. A slot is claimed by its base; `end == 0` until
/// filled reads as an empty range.
static GAME_RANGES: [[AtomicUsize; 2]; GAME_SLOTS] = [const { [AtomicUsize::new(0), AtomicUsize::new(0)] }; GAME_SLOTS];
static OTHER_RANGES: [[AtomicUsize; 2]; OTHER_SLOTS] = [const { [AtomicUsize::new(0), AtomicUsize::new(0)] }; OTHER_SLOTS];

fn in_ranges(ranges: &[[AtomicUsize; 2]], address: usize) -> bool {
    ranges.iter().any(|r| (r[0].load(Ordering::Acquire)..r[1].load(Ordering::Acquire)).contains(&address))
}

fn cache_range(ranges: &[[AtomicUsize; 2]], base: usize, end: usize) {
    for r in ranges {
        if r[0].compare_exchange(0, base, Ordering::AcqRel, Ordering::Relaxed).is_ok() {
            r[1].store(end, Ordering::Release);
            return;
        }
    }
}

/// A few loads for our own module and every module seen before; a module
/// lookup (it takes the loader lock; no allocation) only the first time an
/// address in a new module, or a new page of generated code, faults.
fn locate(address: usize) -> Where {
    let (ob, oe) = (OWN_BASE.load(Ordering::Relaxed), OWN_END.load(Ordering::Relaxed));
    if ob != 0 && (ob..oe).contains(&address) {
        return Where::Own;
    }
    if in_ranges(&GAME_RANGES, address) {
        return Where::Game;
    }
    if in_ranges(&OTHER_RANGES, address) {
        return Where::Other;
    }
    let base = base_of(address);
    if base == 0 {
        let page = address & !0xFFF;
        cache_range(&GAME_RANGES, page, page + 0x1000);
        return Where::Game;
    }
    let end = base + image_size(base);
    if is_game_image(base) {
        cache_range(&GAME_RANGES, base, end);
        Where::Game
    } else {
        cache_range(&OTHER_RANGES, base, end);
        Where::Other
    }
}

/// Takes the pending-exception slot. A synchronous caller waits for it, bounded:
/// spins, then sleeps until the deadline; an asynchronous one never waits.
fn acquire(sync: bool) -> bool {
    let try_take = || BUSY.compare_exchange(false, true, Ordering::Acquire, Ordering::Relaxed).is_ok();
    if try_take() {
        return true;
    }
    if !sync {
        return false;
    }
    for _ in 0..1000 {
        std::hint::spin_loop();
        if try_take() {
            return true;
        }
    }
    let deadline = unsafe { GetTickCount64() } + 15_000;
    while unsafe { GetTickCount64() } < deadline {
        unsafe { Sleep(1) };
        if try_take() {
            return true;
        }
    }
    false
}

/// Hands the exception to the reporter thread; false when it was not handed
/// over (the reporter's own faults, a drop). `sync` waits (bounded) until it is
/// written and passes the exception pointers for the dump; otherwise a busy
/// reporter means the fault is counted as dropped and the caller never waits.
/// Only the reporter frees the slot again.
unsafe fn submit(p: *mut ExceptionPointers, rec: &ExceptionRecord, sync: bool, kind: u32) -> bool {
    let tid = unsafe { GetCurrentThreadId() };
    if tid == REPORTER_TID.load(Ordering::Relaxed) || tid == OWNER_TID.load(Ordering::Relaxed) {
        return false;
    }
    let (request, done) = (REQUEST.load(Ordering::Acquire), DONE.load(Ordering::Acquire));
    if request == 0 || done == 0 {
        return false;
    }
    if !acquire(sync) {
        DROPS.fetch_add(1, Ordering::Relaxed);
        return false;
    }
    OWNER_TID.store(tid, Ordering::Relaxed);
    P_SYNC.store(sync, Ordering::Relaxed);
    P_KIND.store(kind, Ordering::Relaxed);
    P_CODE.store(rec.code, Ordering::Relaxed);
    P_ADDRESS.store(rec.address as usize, Ordering::Relaxed);
    let access = rec.code == 0xC000_0005 && rec.count >= 2;
    P_ACCESS[0].store(access as usize, Ordering::Relaxed);
    P_ACCESS[1].store(rec.info[0], Ordering::Relaxed);
    P_ACCESS[2].store(rec.info[1], Ordering::Relaxed);
    P_THREAD.store(tid, Ordering::Relaxed);
    // Not on a spent stack (overflow): the walk itself needs some.
    let mut frames = [std::ptr::null_mut::<c_void>(); 48];
    let n = if rec.code == 0xC000_00FD {
        0
    } else {
        unsafe { RtlCaptureStackBackTrace(0, 48, frames.as_mut_ptr(), std::ptr::null_mut()) as usize }
    };
    for (slot, f) in P_FRAMES.iter().zip(&frames[..n]) {
        slot.store(*f as usize, Ordering::Relaxed);
    }
    P_FRAME_COUNT.store(n, Ordering::Relaxed);
    // The pointers live on the faulting thread's stack: only valid while it waits.
    P_POINTERS.store(if sync { p as usize } else { 0 }, Ordering::Release);
    unsafe {
        if sync {
            ResetEvent(done);
        }
        SetEvent(request);
        if sync {
            WaitForSingleObject(done, 15_000);
        }
    }
    true
}

unsafe extern "system" fn on_exception(p: *mut ExceptionPointers) -> i32 {
    let Some(rec) = (unsafe { p.as_ref() }).and_then(|p| unsafe { p.record.as_ref() }) else {
        return EXCEPTION_CONTINUE_SEARCH;
    };
    if fatal(rec.code).is_none() {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    let address = rec.address as usize;
    // A fault another module catches and hits again every frame (Rampage.asi):
    // reported once, then only counted, so the game thread doesn't wait on the reporter each time.
    let seen = || address != 0 && SEEN.iter().any(|a| a.load(Ordering::Relaxed) == address);
    // Before any module lookup, except for the game's trap code, which `locate` caches.
    if rec.code != 0xC000_001D && seen() {
        REPEATS.fetch_add(1, Ordering::Relaxed);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    let action = classify(rec.code, locate(address));
    if action == Action::Count {
        TRAPS.fetch_add(1, Ordering::Relaxed);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if rec.code == 0xC000_001D && seen() {
        REPEATS.fetch_add(1, Ordering::Relaxed);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if LINES.load(Ordering::Relaxed) >= 60 {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if unsafe { submit(p, rec, action == Action::Sync, 0) } {
        LINES.fetch_add(1, Ordering::Relaxed);
        if let Some(slot) = SEEN.get(SEEN_COUNT.fetch_add(1, Ordering::Relaxed)) {
            slot.store(address, Ordering::Relaxed);
        }
    }
    EXCEPTION_CONTINUE_SEARCH
}

/// Last resort for a real crash: nothing handled the exception, so the process
/// is ending. Reported synchronously, with the exception for the dump, whatever
/// the module; then the filter that was installed before ours gets its turn.
unsafe extern "system" fn on_unhandled(p: *mut ExceptionPointers) -> i32 {
    if let Some(rec) = (unsafe { p.as_ref() }).and_then(|p| unsafe { p.record.as_ref() })
        && fatal(rec.code).is_some()
    {
        unsafe { submit(p, rec, true, 1) };
    }
    let prev = PREV_FILTER.load(Ordering::Relaxed);
    if prev != 0 {
        let prev: unsafe extern "system" fn(*mut ExceptionPointers) -> i32 = unsafe { std::mem::transmute(prev) };
        return unsafe { prev(p) };
    }
    EXCEPTION_CONTINUE_SEARCH
}

fn reporter() {
    REPORTER_TID.store(unsafe { GetCurrentThreadId() }, Ordering::Relaxed);
    let (request, done) = (REQUEST.load(Ordering::Acquire), DONE.load(Ordering::Acquire));
    loop {
        unsafe { WaitForSingleObject(request, u32::MAX) };
        let code = P_CODE.load(Ordering::Relaxed);
        let address = P_ADDRESS.load(Ordering::Relaxed);
        let thread = P_THREAD.load(Ordering::Relaxed);
        let sync = P_SYNC.load(Ordering::Relaxed);
        let kind = P_KIND.load(Ordering::Relaxed);
        let pointers = P_POINTERS.load(Ordering::Acquire);
        let (base, module) = module_of(address);
        let own = base != 0 && base == OWN_BASE.load(Ordering::Relaxed);
        let access = if P_ACCESS[0].load(Ordering::Relaxed) != 0 {
            let kind = match P_ACCESS[1].load(Ordering::Relaxed) { 0 => "reading", 1 => "writing", _ => "executing" };
            format!(", {kind} {:#x}", P_ACCESS[2].load(Ordering::Relaxed))
        } else {
            String::new()
        };
        write_line(&format!(
            "crash: {} {} ({code:#010x}) at {module}+{:#x} ({address:#x}) on thread {thread}{access}",
            if kind == 1 { "unhandled" } else { "first-chance" },
            fatal(code).unwrap_or("?"),
            address - base
        ));
        #[cfg(test)]
        if tests::FAULT_IN_REPORTER.load(Ordering::Relaxed) {
            unsafe { std::ptr::read_volatile(0x10 as *const u8) };
        }
        let frames: Vec<String> = P_FRAMES[..P_FRAME_COUNT.load(Ordering::Relaxed)]
            .iter()
            .map(|f| {
                let f = f.load(Ordering::Relaxed);
                let (base, module) = module_of(f);
                format!("{module}+{:#x}", f - base)
            })
            .collect();
        if !frames.is_empty() {
            write_line(&format!("crash: stack {}", frames.join(" < ")));
        }
        // Dumps only from synchronous reports (the exception is valid while the
        // thread waits): our own module and stack overflows, up to four; and the
        // first unhandled crash, always, unless the same fault was just dumped.
        let again = LAST_DUMP_ADDR.load(Ordering::Relaxed) == address && LAST_DUMP_TID.load(Ordering::Relaxed) == thread;
        let want = if !sync {
            false
        } else if kind == 1 {
            !again && UNHANDLED_DUMPS.fetch_add(1, Ordering::Relaxed) == 0
        } else {
            DUMPS.load(Ordering::Relaxed) < 4
        };
        if want {
            if kind == 0 {
                DUMPS.fetch_add(1, Ordering::Relaxed);
            }
            dump(if kind == 1 { "unhandled" } else if own { "runtime" } else { "overflow" }, thread, pointers);
            LAST_DUMP_ADDR.store(address, Ordering::Relaxed);
            LAST_DUMP_TID.store(thread, Ordering::Relaxed);
        }
        OWNER_TID.store(0, Ordering::Relaxed);
        if sync {
            unsafe { SetEvent(done) };
        }
        BUSY.store(false, Ordering::Release);
    }
}

fn private_bytes() -> usize {
    let mut m = MemoryCounters { cb: std::mem::size_of::<MemoryCounters>() as u32, ..Default::default() };
    if unsafe { K32GetProcessMemoryInfo(GetCurrentProcess(), &mut m, m.cb) } == 0 {
        return 0;
    }
    m.private
}

fn watchdog() {
    let mut reported = [false; 3];
    let mut stall_dumped = [false; 3];
    let base_private = private_bytes();
    let mut next_memory = base_private + (1 << 30);
    let (mut seen_counts, mut counts_at) = ([0usize; 3], 0);
    let mut logged = [0usize; GAME_SLOTS + OTHER_SLOTS];
    loop {
        std::thread::sleep(Duration::from_millis(250));
        let now = now_ms();
        // Which modules faults came from, once each (the game's traps: expected larp-image*).
        for (i, r) in GAME_RANGES.iter().chain(&OTHER_RANGES).enumerate() {
            let (base, end) = (r[0].load(Ordering::Acquire), r[1].load(Ordering::Acquire));
            if base != 0 && end != 0 && logged[i] != base {
                logged[i] = base;
                let (mbase, name) = module_of(base);
                let kind = if i < GAME_SLOTS { "game image or generated code" } else { "other module" };
                write_line(&format!("crash: faults seen in {kind}: {name} (module base {mbase:#x}, range {base:#x}..{end:#x})"));
            }
        }
        let counts = [TRAPS.load(Ordering::Relaxed), REPEATS.load(Ordering::Relaxed), DROPS.load(Ordering::Relaxed)];
        if counts != seen_counts && now >= counts_at + 10_000 {
            write_line(&format!(
                "crash: faults not reported: game traps +{} ({}), repeats +{} ({}), dropped +{} ({})",
                counts[0] - seen_counts[0], counts[0], counts[1] - seen_counts[1], counts[1], counts[2] - seen_counts[2], counts[2]
            ));
            (seen_counts, counts_at) = (counts, now);
        }
        for (k, stage) in [&AUDIO, &WORKER, &PRELOAD].into_iter().enumerate() {
            let since = stage.since.load(Ordering::Relaxed);
            let busy = if since == 0 { 0 } else { now.saturating_sub(since) };
            if busy > stage.limit && !reported[k] {
                reported[k] = true;
                write_line(&format!("crash: {} busy {busy} ms in stage {}", stage.name, stage.code.load(Ordering::Relaxed)));
                if !stall_dumped[k] {
                    stall_dumped[k] = true;
                    dump("stall", 0, 0);
                }
            } else if busy == 0 && reported[k] {
                reported[k] = false;
                write_line(&format!("crash: {} running again", stage.name));
            }
        }
        let private = private_bytes();
        if private > next_memory {
            write_line(&format!("crash: process private bytes {} MB (at start {} MB)", private >> 20, base_private >> 20));
            next_memory = private + (1 << 30);
        }
    }
}

/// Once per process: the panic hook, the exception handler and the
/// watchdog, logging to `<log dir>/SkateVRuntime-crash.log`.
pub fn install(log_path: Option<&std::path::Path>) {
    let dir = log_path.and_then(|p| p.parent()).map(PathBuf::from).unwrap_or_else(std::env::temp_dir);
    let file = std::fs::OpenOptions::new().create(true).append(true).open(dir.join("SkateVRuntime-crash.log")).ok();
    if STATE.set(State { dir, log: Mutex::new(file), start: Instant::now() }).is_err() {
        return;
    }
    let own_base = module_of(install as *const () as usize).0;
    if own_base != 0 {
        OWN_END.store(own_base + image_size(own_base), Ordering::Relaxed);
    }
    OWN_BASE.store(own_base, Ordering::Relaxed);
    write_line(&format!("crash: diagnostics armed, private bytes {} MB", private_bytes() >> 20));
    let previous = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        let thread = std::thread::current();
        let bt = std::backtrace::Backtrace::force_capture();
        write_line(&format!("crash: panic on thread '{}': {info}\n{bt}", thread.name().unwrap_or("?")));
        previous(info);
    }));
    let (request, done) = unsafe { (CreateEventW(std::ptr::null(), 0, 0, std::ptr::null()), CreateEventW(std::ptr::null(), 0, 0, std::ptr::null())) };
    if request != 0 && done != 0 {
        REQUEST.store(request, Ordering::Release);
        DONE.store(done, Ordering::Release);
        let _ = std::thread::Builder::new().name("skatev-crash".into()).spawn(reporter);
        unsafe {
            AddVectoredExceptionHandler(1, on_exception);
            let prev = SetUnhandledExceptionFilter(on_unhandled) as usize;
            PREV_FILTER.store(prev, Ordering::Relaxed);
            if prev != 0 {
                write_line(&format!("crash: chaining to the previous unhandled-exception filter in {}", module_of(prev).1));
            }
        }
    }
    let _ = std::thread::Builder::new().name("skatev-watchdog".into()).spawn(watchdog);
}

#[cfg(test)]
mod tests {
    use super::{Action, Where, classify};
    use std::sync::atomic::AtomicBool;

    /// Makes the reporter thread fault itself (the reentrancy guard test).
    pub static FAULT_IN_REPORTER: AtomicBool = AtomicBool::new(false);

    static CHAIN_MARK: std::sync::OnceLock<std::path::PathBuf> = std::sync::OnceLock::new();
    unsafe extern "system" fn marking_filter(_: *mut super::ExceptionPointers) -> i32 {
        if let Some(p) = CHAIN_MARK.get() {
            let _ = std::fs::write(p, "chained");
        }
        0
    }

    #[test]
    fn classify_decides_by_code_and_module() {
        // arrange: (code, in our module) -> expected action
        let cases = [
            (0xC000_001D, Where::Game, Action::Count),
            (0xC000_001D, Where::Other, Action::Async),
            (0xC000_001D, Where::Own, Action::Sync),
            (0xC000_0005, Where::Game, Action::Async),
            (0xC000_0005, Where::Own, Action::Sync),
            (0xC000_00FD, Where::Game, Action::Sync),
            (0x4000_0015, Where::Game, Action::Ignore),
            (0xE06D_7363, Where::Own, Action::Ignore),
        ];
        for (code, at, want) in cases {
            // act + assert
            assert_eq!(classify(code, at), want, "code {code:#x} at {at:?}");
        }
    }

    /// Run explicitly (it ends the test process with a real fault):
    /// `cargo test -p skatev-runtime crash::tests -- --ignored --nocapture`
    /// with SKATEV_CRASH_TEST=av|panic|overflow|chain|reporter and SKATEV_CRASH_DIR.
    #[test]
    #[ignore]
    fn faults_are_recorded() {
        let dir = std::path::PathBuf::from(std::env::var("SKATEV_CRASH_DIR").unwrap());
        if std::env::var("SKATEV_CRASH_TEST").as_deref() == Ok("chain") {
            // A filter installed before install(): it must still be called.
            let _ = CHAIN_MARK.set(dir.join("chained.txt"));
            unsafe { super::SetUnhandledExceptionFilter(marking_filter) };
        }
        if std::env::var("SKATEV_CRASH_TEST").as_deref() == Ok("reporter") {
            FAULT_IN_REPORTER.store(true, std::sync::atomic::Ordering::Relaxed);
        }
        super::install(Some(&dir.join("x.log")));
        match std::env::var("SKATEV_CRASH_TEST").as_deref() {
            Ok("av" | "chain" | "reporter") => unsafe {
                std::ptr::read_volatile(0x10 as *const u8);
            },
            Ok("overflow") => {
                fn deep(n: u64) -> u64 {
                    // Never true in practice: the stack overflows long before.
                    if std::hint::black_box(n) == u64::MAX {
                        return 0;
                    }
                    let a = [n; 512];
                    std::hint::black_box(&a);
                    deep(n + 1) + a[3]
                }
                std::thread::Builder::new().name("deep".into()).stack_size(256 << 10).spawn(|| deep(0)).unwrap().join().ok();
            }
            _ => {
                let _ = std::thread::spawn(|| -> u32 { let v: Vec<u32> = Vec::new(); v[3] }).join();
                std::thread::sleep(std::time::Duration::from_millis(500));
            }
        }
    }
}
