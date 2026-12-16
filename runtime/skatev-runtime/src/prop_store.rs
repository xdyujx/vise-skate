// Written by worthlessnorms for GTA VI (vise-skate): the prop model caches (bake and runtime cache) and their IO thread (Apache-2.0, see NOTICE).
//! The prop model caches `dynamic::Templates` looks models up in (spec 2026-12-13 prop physics revamp, decisions 14 to
//! 16), in `plugins/skate/cache/`:
//!
//! 1. `props.svpm`, Setup's bake: written only by the generator (temp file and rename), never by the runtime. Read
//!    lazily: only its header and index are loaded; a model is read from the file when the worker first needs it
//!    (`PropStore::fetch`, answered by `Event::Model`). The file stays open, shared for reading and deleting, so a new
//!    bake can be renamed over it. A bake of another format or translation is ignored, with one log line
//!    (`prop cache: bake <path> is format F / translation T, want F' / T': ignored`).
//!    The IO thread looks at the file's time and size at most every `BAKE_POLL`; a new file (the runtime's own bake
//!    job, `prop_bake_job`, or another session's) is opened (`load_bake`) and handed to the worker,
//!    which swaps it in (`Templates::reload_bake`). A new file that does not load leaves the old bake in place and is
//!    tried again at the next poll (logged once). The bake job's lines and its end arrive on the IO thread's command
//!    channel (they wake it; its end polls at once), and the IO thread ends on `Cmd::Close` (the store's drop).
//!    The IO thread writes its lines to the runtime log itself, as they happen: the worker only drains the store while
//!    skating, and the bake runs while the game loads.
//! 2. `props-runtime.svpm`, the runtime cache: models the runtime read live, written only by the runtime, read whole.
//!
//! Every file read and write happens on this module's own thread ("skatev-prop-cache"); the simulation worker never
//! waits on it. The worker holds each cache as an `Arc` it replaces in one assignment, so a lookup sees the old data
//! or the new, never a mix. No lock is held across file IO. The bake wins over the runtime cache, and a rewrite of the
//! runtime cache drops the models the bake covers. A leftover `props-runtime.svpm.tmp` (a write cut short) is deleted
//! at start. The triangle count of each cached model (`ShapeCounts`) is published for the plugin's budgets
//! (`sv_prop_triangles`).

use std::collections::{BTreeMap, HashSet};
use std::path::{Path, PathBuf};
use std::sync::{mpsc, Arc, Mutex};
use std::time::{Duration, Instant};

use svwc::prop_cache::{read_cache, temp_path, write_cache, CacheError, OpenError, PropCache, PropFile, FORMAT_VERSION};
use svwc::prop_model::PropModel;

use crate::worker::Log;

pub const BAKE_FILE: &str = "props.svpm";
pub const RUNTIME_FILE: &str = "props-runtime.svpm";
/// The runtime cache's `generator_version`, and the bake's this runtime reads: the prop translation's version
/// (`svwc::zbn::PROP_TRANSLATION`). A runtime cache of another translation is treated as missing (rebuilt from live
/// reads); a bake of another one is ignored.
pub const RUNTIME_GENERATOR: u32 = svwc::zbn::PROP_TRANSLATION;
/// How long dropping a `PropStore` waits for its IO thread's last write (on the thread that drops it: the simulation
/// worker, as `sv_destroy` does not join it; never the game thread). A recreated runtime then starts its own IO thread
/// after the old one has finished with the file, unless the old write takes longer than this.
pub const CLOSE_WAIT: Duration = Duration::from_secs(2);
/// The runtime cache is rewritten at most this often while new models arrive.
pub const REWRITE_GAP: Duration = Duration::from_secs(10);
/// The bake file is looked at (time and size) at most this often for a new one (spec decision 16).
pub const BAKE_POLL: Duration = Duration::from_secs(5);

enum Cmd {
    /// A model read live: kept in the runtime cache unless the bake has it.
    Add(u32, Box<PropModel>),
    /// A new bake (`Templates::reload_bake`): its models leave the runtime cache at the next rewrite, and later
    /// fetches read it.
    Bake(Arc<PropFile>),
    /// Read this model from the bake (the worker's bake generation, echoed in the answer).
    Fetch(u32, u64),
    /// Write now if anything is pending, then answer (tests).
    #[cfg(test)]
    Sync(mpsc::Sender<()>),
    /// The bake job's line or its end (`prop_bake_job`, its own thread).
    Job(crate::prop_bake_job::JobMsg),
    /// The store is dropped: write what is pending and end.
    Close,
    /// Tests: wait until the sender is dropped, then end without handling anything more (a dead IO thread).
    #[cfg(test)]
    Exit(mpsc::Receiver<()>),
    /// Tests: the next fetch of this model fails so.
    #[cfg(test)]
    Fail(u32, svwc::prop_cache::FetchError),
    /// Tests: the IO thread panics.
    #[cfg(test)]
    Panic,
}

enum Event {
    Loaded { bake: Arc<PropFile>, runtime: Arc<PropCache> },
    /// A fetched model, or why it could not be read.
    Model { model: u32, generation: u64, read: Result<Box<PropModel>, FetchFail> },
    /// A new bake on disk, opened (`BAKE_POLL`).
    Bake(Arc<PropFile>),
}

/// Why a bake model was not read.
#[derive(Clone, Debug, PartialEq)]
pub enum FetchFail {
    /// Its record is bad (or the index lost it): a miss from now on, the runtime cache or a live read is used.
    Bad(String),
    /// The read itself failed (`FetchError::Io`): asked again when the model is next met.
    Retry(String),
}

impl std::fmt::Display for FetchFail {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            FetchFail::Bad(e) | FetchFail::Retry(e) => f.write_str(e),
        }
    }
}

/// A fetch's answer: an IO error can be retried; a bad record (or a model the index does not have) cannot.
fn answer(read: Result<PropModel, svwc::prop_cache::FetchError>) -> Result<Box<PropModel>, FetchFail> {
    use svwc::prop_cache::FetchError;
    read.map(Box::new).map_err(|e| match e {
        FetchError::Io(_) => FetchFail::Retry(e.to_string()),
        FetchError::Missing | FetchError::BadBlob => FetchFail::Bad(e.to_string()),
    })
}

/// The triangle count of each model the caches hold (the bake's index, the runtime cache as loaded), for the plugin's
/// triangle budgets (`sv_prop_triangles`, the game thread): a short lock and two binary searches. A bake model whose
/// record turned out bad counts nothing. Replaced by the IO thread when the caches arrive and by `set_bake`.
#[derive(Default)]
pub struct ShapeCounts {
    slot: Mutex<Counts>,
}

#[derive(Default)]
struct Counts {
    /// The bake generation these are of (a stale publish is ignored).
    generation: u64,
    bake: Arc<PropFile>,
    runtime: Arc<PropCache>,
    bad: HashSet<u32>,
}

impl ShapeCounts {
    /// The triangles the runtime will install for `model` from its caches (0: they have none for it).
    pub fn triangles(&self, model: u32) -> u32 {
        let c = self.slot.lock().unwrap_or_else(|e| e.into_inner());
        if !c.bad.contains(&model)
            && let Some(n) = c.bake.index().triangles(model)
        {
            return n;
        }
        c.runtime.triangles(model).unwrap_or(0)
    }

    /// The bake of `generation` (ignored when a newer one is published: `set_bake` before the IO thread's load) and
    /// the runtime cache as loaded.
    /// The replaced caches are dropped after the lock is released (the last reference to an old bake closes its file).
    fn publish(&self, generation: u64, bake: &Arc<PropFile>, runtime: Option<&Arc<PropCache>>) {
        let mut c = self.slot.lock().unwrap_or_else(|e| e.into_inner());
        let old_runtime = runtime.map(|r| std::mem::replace(&mut c.runtime, Arc::clone(r)));
        if generation < c.generation {
            drop(c);
            drop(old_runtime);
            return;
        }
        if generation > c.generation {
            c.bad.clear();
        }
        c.generation = generation;
        let old_bake = std::mem::replace(&mut c.bake, Arc::clone(bake));
        drop(c);
        drop((old_bake, old_runtime));
    }

    fn mark_bad(&self, generation: u64, model: u32) {
        let mut c = self.slot.lock().unwrap_or_else(|e| e.into_inner());
        if generation == c.generation {
            c.bad.insert(model);
        }
    }
}

pub struct PropStore {
    /// The bake (its index; models are fetched) and the runtime cache as loaded: each replaced in one assignment.
    pub bake: Arc<PropFile>,
    pub runtime: Arc<PropCache>,
    /// Bumped by `set_bake`: a fetch answered for an older bake is dropped.
    generation: u64,
    /// Bake models whose record did not read (a miss: the runtime cache or a live read is used instead).
    bad: HashSet<u32>,
    counts: Arc<ShapeCounts>,
    loaded: bool,
    /// The caches arrived and `take_arrived` has not said so yet.
    arrived: bool,
    /// Fetched models not taken yet (`take_fetched`).
    fetched: Vec<(u32, Result<PropModel, FetchFail>)>,
    /// A new bake from disk not taken yet (`take_reloaded`).
    reloaded: Option<Arc<PropFile>>,
    /// The IO thread ended and `take_died` has not said so yet.
    died: bool,
    /// `set_bake` ran: the bake the IO thread loads from disk is older and does not replace it.
    bake_set: bool,
    commands: Option<mpsc::Sender<Cmd>>,
    events: Option<mpsc::Receiver<Event>>,
    thread: Option<std::thread::JoinHandle<()>>,
}

impl PropStore {
    /// The caches in `dir` (created when missing), loaded on the IO thread; `None`: no cache files (both caches
    /// empty, nothing written). Their triangle counts go to `counts`; the IO thread's lines to `log`.
    pub fn open(dir: Option<&Path>, counts: Arc<ShapeCounts>, log: Log) -> Self {
        Self::with_bake_job(dir, counts, None, log)
    }

    /// `open`, and, once the caches are loaded, the bake job (`prop_bake_job`) with `bake` when given.
    pub fn with_bake_job(dir: Option<&Path>, counts: Arc<ShapeCounts>, bake: Option<crate::prop_bake_job::BakePaths>, log: Log) -> Self {
        Self::start(dir, counts, bake, BAKE_POLL, log)
    }

    /// Tests: `open`, looking for a new bake on disk every `poll`.
    #[cfg(test)]
    pub fn with_poll(dir: Option<&Path>, counts: Arc<ShapeCounts>, poll: Duration, log: Log) -> Self {
        Self::start(dir, counts, None, poll, log)
    }

    fn start(dir: Option<&Path>, counts: Arc<ShapeCounts>, bake: Option<crate::prop_bake_job::BakePaths>, poll: Duration, log: Log) -> Self {
        let mut store = PropStore {
            bake: Arc::default(),
            runtime: Arc::default(),
            generation: 0,
            bad: HashSet::new(),
            counts: Arc::clone(&counts),
            loaded: dir.is_none(),
            arrived: false,
            fetched: Vec::new(),
            reloaded: None,
            died: false,
            bake_set: false,
            commands: None,
            events: None,
            thread: None,
        };
        let Some(dir) = dir else { return store };
        let (commands, command_rx) = mpsc::channel();
        let (event_tx, events) = mpsc::channel();
        let dir = dir.to_path_buf();
        // the bake job sends into the IO thread's own command channel (its lines and its end wake it); the IO thread
        // itself keeps no sender, and ends on Cmd::Close
        let job = bake.map(|paths| {
            let tx = commands.clone();
            let out: Arc<dyn Fn(crate::prop_bake_job::JobMsg) + Send + Sync> = Arc::new(move |m| {
                let _ = tx.send(Cmd::Job(m));
            });
            (paths, out)
        });
        let spawned = std::thread::Builder::new().name("skatev-prop-cache".into()).spawn(move || {
            let caches_sent = std::cell::Cell::new(false);
            let ended_log = Arc::clone(&log);
            let ran = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| run(dir, command_rx, event_tx, counts, job, poll, log, &caches_sent)));
            if ran.is_err() {
                ended_log(if caches_sent.get() {
                    "prop cache: the IO thread ended (it panicked); models read live from now on are not kept, baked models not read"
                } else {
                    "prop cache: the IO thread ended (it panicked) before the caches were read; no cached models this session, live reads only (not kept)"
                });
            }
        });
        if let Ok(thread) = spawned {
            store.commands = Some(commands);
            store.events = Some(events);
            store.thread = Some(thread);
        } else {
            store.loaded = true;
        }
        store
    }

    /// Whether the caches have been read (until then a lookup can't tell a miss from a model not loaded yet).
    pub fn loaded(&self) -> bool {
        self.loaded
    }

    /// Takes what the IO thread sent (never waits; the thread logs its own lines, its end included): fetched models of
    /// the current bake are kept for `take_fetched` (a record that did not read is an `Err` with why: a bad one makes
    /// the model a bake miss from now on, a failed read does not); a new bake from disk for `take_reloaded`. An IO
    /// thread that ended (a panic) counts as loaded with what is there: the bake is dropped (its models can no longer
    /// be read; the plugin's counts drop them too), lookups go on with the runtime cache, live reads are not kept.
    pub fn poll(&mut self) {
        while let Some(events) = &self.events {
            match events.try_recv() {
                Ok(Event::Loaded { bake, runtime }) => {
                    if !self.bake_set {
                        self.bake = bake;
                    }
                    self.runtime = runtime;
                    self.loaded = true;
                    self.arrived = true;
                }
                Ok(Event::Model { model, generation, read }) => {
                    if generation == self.generation {
                        if matches!(read, Err(FetchFail::Bad(_))) {
                            self.bad.insert(model);
                        }
                        self.fetched.push((model, read.map(|m| *m)));
                    }
                }
                Ok(Event::Bake(file)) => self.reloaded = Some(file),
                Err(mpsc::TryRecvError::Empty) => break,
                Err(mpsc::TryRecvError::Disconnected) => {
                    self.events = None;
                    self.commands = None;
                    self.arrived |= !self.loaded;
                    self.loaded = true;
                    self.died = true;
                    self.reloaded = None;
                    self.fetched.clear();
                    self.generation += 1;
                    self.bad.clear();
                    self.bake = Arc::default();
                    self.counts.publish(self.generation, &self.bake, None);
                }
            }
        }
    }

    /// True once after the caches arrived (`poll`).
    pub fn take_arrived(&mut self) -> bool {
        std::mem::take(&mut self.arrived)
    }

    /// The fetched models `poll` received since the last call.
    pub fn take_fetched(&mut self) -> Vec<(u32, Result<PropModel, FetchFail>)> {
        std::mem::take(&mut self.fetched)
    }

    /// The newest bake the IO thread found on disk since the last call (`Templates::reload_bake` swaps it in).
    pub fn take_reloaded(&mut self) -> Option<Arc<PropFile>> {
        self.reloaded.take()
    }

    /// True once after the IO thread ended (`poll`): fetches still out are never answered.
    pub fn take_died(&mut self) -> bool {
        std::mem::take(&mut self.died)
    }

    /// Whether the bake has a readable record of the model (its index lists it and no fetch found it bad).
    pub fn in_bake(&self, model: u32) -> bool {
        self.bake.index().contains(model) && !self.bad.contains(&model)
    }

    /// Whether either cache has the model.
    pub fn has(&self, model: u32) -> bool {
        self.in_bake(model) || self.runtime.contains(model)
    }

    /// Asks the IO thread for a bake model (never waits); the answer comes through `poll`. False when there is no IO
    /// thread to ask (the model is then a miss).
    pub fn fetch(&self, model: u32) -> bool {
        self.commands.as_ref().is_some_and(|c| c.send(Cmd::Fetch(model, self.generation)).is_ok())
    }

    /// Hands a model read live to the IO thread (never waits).
    pub fn add(&self, model: u32, m: &PropModel) {
        if let Some(c) = &self.commands {
            let _ = c.send(Cmd::Add(model, Box::new(m.clone())));
        }
    }

    /// Replaces the bake in one assignment and tells the IO thread. It wins over the bake the IO thread reads from disk
    /// at start, even when that arrives later; the IO thread handles this after its load, so it agrees. Fetches still
    /// out for the old bake are dropped when they answer.
    pub fn set_bake(&mut self, bake: Arc<PropFile>) {
        self.generation += 1;
        self.bad.clear();
        self.bake = Arc::clone(&bake);
        self.bake_set = true;
        self.counts.publish(self.generation, &bake, None);
        if let Some(c) = &self.commands {
            let _ = c.send(Cmd::Bake(bake));
        }
    }

    /// Tests: waits (up to 10 s) until the caches are loaded and the IO thread has handled every command sent so far,
    /// writing what is pending, then polls (fetched models are kept for `take_fetched`).
    #[cfg(test)]
    pub fn sync(&mut self) {
        let deadline = Instant::now() + Duration::from_secs(10);
        while !self.loaded && Instant::now() < deadline {
            self.poll();
            std::thread::sleep(Duration::from_millis(2));
        }
        if let Some(c) = &self.commands {
            let (tx, rx) = mpsc::channel();
            if c.send(Cmd::Sync(tx)).is_ok() {
                let _ = rx.recv_timeout(Duration::from_secs(10));
            }
        }
        self.poll();
    }

    /// Tests: the IO thread stops handling commands until the returned sender is dropped, then ends.
    #[cfg(test)]
    pub fn stall_and_end(&self) -> mpsc::Sender<()> {
        let (tx, rx) = mpsc::channel();
        self.commands.as_ref().unwrap().send(Cmd::Exit(rx)).unwrap();
        tx
    }

    /// Tests: waits (up to 10 s) until the IO thread has ended.
    #[cfg(test)]
    pub fn wait_ended(&self) {
        let deadline = Instant::now() + Duration::from_secs(10);
        while self.thread.as_ref().is_some_and(|t| !t.is_finished()) && Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(1));
        }
    }

    /// Tests: the IO thread panics.
    #[cfg(test)]
    pub fn panic_io(&self) {
        self.commands.as_ref().unwrap().send(Cmd::Panic).unwrap();
    }

    /// Tests: the next fetch of `model` fails with `e`.
    #[cfg(test)]
    pub fn fail_next(&self, model: u32, e: svwc::prop_cache::FetchError) {
        self.commands.as_ref().unwrap().send(Cmd::Fail(model, e)).unwrap();
    }
}

impl Drop for PropStore {
    /// Ends the IO thread (it writes what is pending) and waits for it, at most `CLOSE_WAIT`.
    fn drop(&mut self) {
        if let Some(c) = self.commands.take() {
            let _ = c.send(Cmd::Close);
        }
        let Some(thread) = self.thread.take() else { return };
        let deadline = Instant::now() + CLOSE_WAIT;
        while !thread.is_finished() && Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(1));
        }
        if thread.is_finished() {
            let _ = thread.join();
        }
    }
}

/// The bake's header and index (`PropFile::open`), or an empty bake when it is missing, unreadable, invalid, or of
/// another format or translation than this runtime reads (logged in one line). Off the worker (file IO): the IO thread
/// at start, and whatever opens a new bake for `Templates::reload_bake`.
pub fn load_bake(path: &Path, log: &dyn Fn(String)) -> Arc<PropFile> {
    let ignored = |format: u32, generator: u32| {
        format!("prop cache: bake {} is format {format} / translation {generator}, want {FORMAT_VERSION} / {RUNTIME_GENERATOR}: ignored", path.display())
    };
    let started = Instant::now();
    match PropFile::open(path) {
        Ok(f) if f.index().generator_version() != RUNTIME_GENERATOR => {
            log(ignored(FORMAT_VERSION, f.index().generator_version()));
            Arc::default()
        }
        Ok(f) => {
            log(format!(
                "prop cache: bake {}: {} models (translation {}), index of {} KB read in {} ms; models are read when first met",
                path.display(),
                f.index().len(),
                f.index().generator_version(),
                f.resident_bytes() / 1024,
                started.elapsed().as_millis()
            ));
            Arc::new(f)
        }
        Err(OpenError::Io(e)) if e.kind() == std::io::ErrorKind::NotFound => {
            log(format!("prop cache: no bake at {}", path.display()));
            Arc::default()
        }
        Err(OpenError::Io(e)) => {
            log(format!("prop cache: bake {} unreadable ({e}); not used", path.display()));
            Arc::default()
        }
        Err(OpenError::Cache(CacheError::Version { format, generator })) => {
            log(ignored(format, generator));
            Arc::default()
        }
        Err(OpenError::Cache(e)) => {
            log(format!("prop cache: bake {} rejected ({e}); not used", path.display()));
            Arc::default()
        }
    }
}

/// The runtime cache, read whole, or an empty cache when it is missing, unreadable, invalid or of another translation.
fn load_runtime(path: &Path, log: &dyn Fn(String)) -> Arc<PropCache> {
    let what = "runtime cache";
    let bytes = match std::fs::read(path) {
        Ok(b) => b,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            log(format!("prop cache: no {what} at {}", path.display()));
            return Arc::default();
        }
        Err(e) => {
            log(format!("prop cache: {what} {} unreadable ({e}); not used", path.display()));
            return Arc::default();
        }
    };
    match read_cache(bytes) {
        Ok(c) if c.generator_version() != RUNTIME_GENERATOR => {
            log(format!(
                "prop cache: {what} {} is from translation {} (this runtime writes {RUNTIME_GENERATOR}); treated as missing, rebuilt from live reads",
                path.display(),
                c.generator_version(),
            ));
            Arc::default()
        }
        Ok(c) => {
            log(format!("prop cache: {what} {}: {} models (generator {})", path.display(), c.len(), c.generator_version()));
            Arc::new(c)
        }
        Err(e) => {
            log(format!("prop cache: {what} {} rejected ({e}); treated as missing", path.display()));
            Arc::default()
        }
    }
}

/// A file's modified time and size (None: missing): a new bake renamed into place changes it.
fn stamp(path: &Path) -> Option<(std::time::SystemTime, u64)> {
    let m = std::fs::metadata(path).ok()?;
    Some((m.modified().ok()?, m.len()))
}

/// The IO thread: loads the bake's index and the runtime cache (publishing their triangle counts; `caches_sent` once
/// they are handed over), answers fetches from the bake, keeps the runtime cache's models and rewrites the file (temp
/// file and rename) at most once per `REWRITE_GAP` while new ones arrive. Then starts the bake job (`bake`, when
/// given), and every `BAKE_POLL` (or at once when the job ends) hands over a new bake on disk. Its lines and the bake
/// job's go to `runtime_log` as they happen. Ends (after a last write) when `Templates` is dropped.
#[allow(clippy::type_complexity, clippy::too_many_arguments)]
fn run(
    dir: PathBuf,
    commands: mpsc::Receiver<Cmd>,
    events: mpsc::Sender<Event>,
    counts: Arc<ShapeCounts>,
    bake_job: Option<(crate::prop_bake_job::BakePaths, Arc<dyn Fn(crate::prop_bake_job::JobMsg) + Send + Sync>)>,
    poll: Duration,
    runtime_log: Log,
    caches_sent: &std::cell::Cell<bool>,
) {
    let log = |line: String| runtime_log(&line);
    if let Err(e) = std::fs::create_dir_all(&dir) {
        log(format!("prop cache: cannot create {} ({e})", dir.display()));
    }
    let path = dir.join(RUNTIME_FILE);
    let leftover = temp_path(&path);
    if leftover.exists() {
        match std::fs::remove_file(&leftover) {
            Ok(()) => log(format!("prop cache: deleted the leftover {}", leftover.display())),
            Err(e) => log(format!("prop cache: leftover {} not deleted ({e})", leftover.display())),
        }
    }
    crate::prop_bake_job::clear_leftover(&dir, &|l: &str| log(l.to_string()));
    let bake_path = dir.join(BAKE_FILE);
    // taken before the load: a bake renamed in during it is loaded again at the first poll
    let mut bake_stamp = stamp(&bake_path);
    let mut bake = load_bake(&bake_path, &log);
    let runtime = load_runtime(&path, &log);
    // a live read of such a model is kept in the runtime cache
    let mut unreadable_bake_models: HashSet<u32> = HashSet::new();
    let mut entries: BTreeMap<u32, PropModel> = runtime.models().filter(|&m| !bake.index().contains(m)).filter_map(|m| runtime.get(m).map(|p| (m, p))).collect();
    counts.publish(0, &bake, Some(&runtime));
    let _ = events.send(Event::Loaded { bake: Arc::clone(&bake), runtime });
    caches_sent.set(true);
    if let Some((paths, out)) = bake_job {
        crate::prop_bake_job::spawn(paths, out);
    }
    let mut polled = Instant::now();
    let (mut bake_job_took, mut newest_bake_model_count): (Option<Duration>, Option<usize>) = (None, None);
    let mut failed_load_stamp = None;
    #[cfg(test)]
    let mut fail: std::collections::HashMap<u32, svwc::prop_cache::FetchError> = Default::default();

    let (mut dirty, mut last_write, mut failing): (bool, Option<Instant>, bool) = (false, None, false);
    // One rewrite; a failure is logged once until a write succeeds again (retried every REWRITE_GAP).
    let mut write = |entries: &BTreeMap<u32, PropModel>| {
        let started = Instant::now();
        match write_cache(&path, entries, RUNTIME_GENERATOR) {
            Ok(()) => {
                log(format!("prop cache: wrote {} models to {} in {} ms", entries.len(), path.display(), started.elapsed().as_millis()));
                failing = false;
                true
            }
            Err(e) => {
                if !failing {
                    log(format!("prop cache: writing {} failed ({e}); retried every {} s", path.display(), REWRITE_GAP.as_secs()));
                }
                failing = true;
                false
            }
        }
    };
    loop {
        let poll_in = poll.saturating_sub(polled.elapsed());
        if poll_in.is_zero() || bake_job_took.is_some() {
            polled = Instant::now();
            let now = stamp(&bake_path);
            if now.is_some() && now != bake_stamp {
                // a file that did not load keeps the old state: tried again at the next poll, logged once
                let file = if now == failed_load_stamp { load_bake(&bake_path, &|_| {}) } else { load_bake(&bake_path, &log) };
                if file.index().is_empty() {
                    failed_load_stamp = now;
                } else {
                    bake_stamp = now;
                    failed_load_stamp = None;
                    newest_bake_model_count = Some(file.index().len());
                    let _ = events.send(Event::Bake(file));
                }
            }
            if let Some(took) = bake_job_took.take() {
                match newest_bake_model_count {
                    Some(n) => log(format!("prop bake: {n} models in {:.1} s, loaded", took.as_secs_f64())),
                    None => log(format!("prop bake: finished in {:.1} s, but its file was not loaded (see above)", took.as_secs_f64())),
                }
            }
            continue;
        }
        let wait = match (dirty, last_write) {
            (false, _) => poll_in,
            (true, None) => Duration::ZERO,
            (true, Some(at)) => REWRITE_GAP.saturating_sub(at.elapsed()).min(poll_in),
        };
        if dirty && last_write.is_none_or(|at| at.elapsed() >= REWRITE_GAP) {
            dirty = !write(&entries);
            last_write = Some(Instant::now());
            continue;
        }
        match commands.recv_timeout(wait) {
            Ok(Cmd::Add(model, m)) => {
                if !bake.index().contains(model) || unreadable_bake_models.contains(&model) {
                    entries.insert(model, *m);
                    dirty = true;
                }
            }
            Ok(Cmd::Bake(new)) => {
                bake = new;
                unreadable_bake_models.clear();
                let before = entries.len();
                entries.retain(|&m, _| !bake.index().contains(m));
                dirty |= entries.len() != before;
            }
            Ok(Cmd::Fetch(model, generation)) => {
                let read = bake.fetch(model);
                #[cfg(test)]
                let read = fail.remove(&model).map_or(read, Err);
                let read = answer(read);
                if matches!(read, Err(FetchFail::Bad(_))) {
                    unreadable_bake_models.insert(model);
                    counts.mark_bad(generation, model);
                }
                let _ = events.send(Event::Model { model, generation, read });
            }
            #[cfg(test)]
            Ok(Cmd::Sync(reply)) => {
                if dirty {
                    dirty = !write(&entries);
                    last_write = Some(Instant::now());
                }
                let _ = reply.send(());
            }
            #[cfg(test)]
            Ok(Cmd::Exit(until)) => {
                let _ = until.recv();
                return;
            }
            #[cfg(test)]
            Ok(Cmd::Fail(model, e)) => {
                fail.insert(model, e);
            }
            #[cfg(test)]
            Ok(Cmd::Panic) => panic!("the test asked the prop cache's IO thread to panic"),
            Ok(Cmd::Job(crate::prop_bake_job::JobMsg::Log(line))) => log(line),
            // its file is in place: polled at once
            Ok(Cmd::Job(crate::prop_bake_job::JobMsg::Done(took))) => bake_job_took = Some(took),
            Ok(Cmd::Close) => {
                if dirty {
                    write(&entries);
                }
                return;
            }
            Err(mpsc::RecvTimeoutError::Timeout) => {}
            Err(mpsc::RecvTimeoutError::Disconnected) => {
                if dirty {
                    write(&entries);
                }
                return;
            }
        }
    }
}

/// Tests: a runtime log that keeps its lines.
#[cfg(test)]
#[derive(Clone, Default)]
pub(crate) struct KeptLines(Arc<Mutex<Vec<String>>>);

#[cfg(test)]
impl KeptLines {
    pub(crate) fn log(&self) -> Log {
        let lines = Arc::clone(&self.0);
        Arc::new(move |line: &str| lines.lock().unwrap().push(line.to_string()))
    }

    pub(crate) fn all(&self) -> Vec<String> {
        self.0.lock().unwrap().clone()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A store whose IO thread has ended without sending anything.
    fn dead() -> PropStore {
        let (commands, _) = mpsc::channel();
        let (_, events) = mpsc::channel();
        PropStore {
            bake: Arc::default(),
            runtime: Arc::default(),
            generation: 0,
            bad: HashSet::new(),
            counts: Arc::default(),
            loaded: false,
            arrived: false,
            fetched: Vec::new(),
            reloaded: None,
            died: false,
            bake_set: false,
            commands: Some(commands),
            events: Some(events),
            thread: None,
        }
    }

    #[test]
    fn dead_io_thread_counts_as_loaded() {
        let mut store = dead();

        store.poll();

        assert!(store.loaded());
    }

    #[test]
    fn an_io_thread_that_panics_logs_its_end_once_when_it_ends() {
        // Arrange: caches loaded
        let dir = std::env::temp_dir().join(format!("skatev-panic-{}", std::process::id()));
        let log = KeptLines::default();
        let mut store = PropStore::open(Some(&dir), Arc::default(), log.log());
        store.sync();

        // Act: the IO thread panics; the worker does not poll
        store.panic_io();
        store.wait_ended();

        // Assert: one line in the runtime log, saying the bake is no longer read; polling adds none
        let ended = |lines: &[String]| lines.iter().filter(|l| l.contains("the IO thread ended")).cloned().collect::<Vec<_>>();
        let at_end = ended(&log.all());
        assert_eq!(at_end.len(), 1, "{:?}", log.all());
        assert!(at_end[0].contains("baked models not read"), "{at_end:?}");
        store.poll();
        store.poll();
        assert!(store.loaded());
        assert_eq!(ended(&log.all()).len(), 1, "{:?}", log.all());
        drop(store);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_bake_set_before_the_load_keeps_its_counts_and_the_runtime_caches_arrive() {
        // the IO thread's load (generation 0) published after a set_bake (generation 1)
        let counts = ShapeCounts::default();
        let dir = std::env::temp_dir().join(format!("skatev-counts-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let face = svwc::prop_model::build_prop_model(vec![], vec![([[0., 0., 0.], [1., 0., 0.], [0., 1., 0.]], 1)]);
        let ball = svwc::prop_model::build_prop_model(vec![(svwc::prop_model::Primitive::Sphere { c: [0.0; 3], r: 1.0 }, 1)], vec![]);
        write_cache(&dir.join("new.svpm"), &BTreeMap::from([(5, face.clone())]), RUNTIME_GENERATOR).unwrap();
        write_cache(&dir.join("old.svpm"), &BTreeMap::from([(5, ball.clone()), (9, ball.clone())]), RUNTIME_GENERATOR).unwrap();
        let new = Arc::new(PropFile::open(&dir.join("new.svpm")).unwrap());
        let old = Arc::new(PropFile::open(&dir.join("old.svpm")).unwrap());
        let runtime = Arc::new(read_cache(svwc::prop_cache::encode_cache(&BTreeMap::from([(6, ball)]), RUNTIME_GENERATOR)).unwrap());

        counts.publish(1, &new, None);
        counts.publish(0, &old, Some(&runtime));

        // the newer bake's count, and the runtime cache's
        assert_eq!([5, 6, 9].map(|m| counts.triangles(m)), [1, 32, 0]);
        drop((new, old, counts));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn an_io_error_is_retryable_and_a_bad_blob_is_not() {
        use svwc::prop_cache::FetchError;

        assert!(matches!(answer(Err(FetchError::Io("disk".into()))), Err(FetchFail::Retry(_))));
        assert!(matches!(answer(Err(FetchError::BadBlob)), Err(FetchFail::Bad(_))));
        assert!(matches!(answer(Err(FetchError::Missing)), Err(FetchFail::Bad(_))));
    }

    /// Opening a bake of 50 MB or more grows the process's private bytes by
    /// less than one of its models' records: only the index is read, no blob stays in memory.
    #[cfg(windows)]
    #[test]
    fn opening_a_big_bake_adds_only_its_index_to_private_bytes() {
        // 60 models of 20,000 triangles (about 1 MB each)
        let dir = std::env::temp_dir().join(format!("skatev-big-bake-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join(BAKE_FILE);
        {
            let tris: Vec<([[f32; 3]; 3], u8)> = (0..20_000).map(|i| {
                let x = i as f32 * 0.01;
                ([[x, 0., 0.], [x, 1., 0.], [x, 0., 1.]], 1)
            }).collect();
            let model = svwc::prop_model::build_prop_model(vec![], tris);
            let models: BTreeMap<u32, PropModel> = (1..=60).map(|k| (k, model.clone())).collect();
            write_cache(&path, &models, RUNTIME_GENERATOR).unwrap();
        }
        let file_len = std::fs::metadata(&path).unwrap().len();
        assert!(file_len >= 50_000_000, "{file_len}");
        let (_, before) = memory();

        let file = PropFile::open(&path).unwrap();
        let (_, after) = memory();

        let smallest_record = file.index().models().map(|m| file.index().entry(m).unwrap().len as usize).min().unwrap();
        let grown = after.saturating_sub(before);
        println!("{file_len} byte bake: private bytes +{grown} on open (index {} bytes, smallest record {smallest_record})", file.resident_bytes());
        assert!(grown < smallest_record, "private bytes grew {grown} opening a {file_len} byte bake");
        drop(file);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    /// The process's working set and private bytes (PROCESS_MEMORY_COUNTERS_EX).
    #[cfg(windows)]
    fn memory() -> (usize, usize) {
        #[repr(C)]
        #[derive(Default)]
        struct Counters {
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
            fn GetCurrentProcess() -> isize;
            fn K32GetProcessMemoryInfo(process: isize, counters: *mut Counters, cb: u32) -> i32;
        }
        let mut m = Counters { cb: std::mem::size_of::<Counters>() as u32, ..Default::default() };
        unsafe { K32GetProcessMemoryInfo(GetCurrentProcess(), &mut m, m.cb) };
        (m.working_set, m.private)
    }

    /// The real Setup bake read lazily. `SVPM_BENCH_DIR` names a directory holding `props.svpm`
    /// (the generator's output). Prints the index-only load time and what stays resident, then single fetches (the
    /// largest model and 200 spread over the index) on the file, and the IO thread's round trip through `PropStore`.
    /// `cargo test -p skatev-runtime --release prop_store::tests::bench_real_bake -- --ignored --nocapture`
    #[cfg(windows)]
    #[test]
    #[ignore]
    fn bench_real_bake() {
        let dir = PathBuf::from(std::env::var("SVPM_BENCH_DIR").expect("SVPM_BENCH_DIR"));
        let path = dir.join(BAKE_FILE);
        let file_len = std::fs::metadata(&path).unwrap().len();
        let (ws0, pb0) = memory();
        let t = Instant::now();
        let file = PropFile::open(&path).unwrap();
        let open_ms = t.elapsed().as_secs_f64() * 1000.0;
        let (ws1, pb1) = memory();
        let index = file.index();
        println!(
            "file {file_len} bytes, {} models, translation {}; index-only open {open_ms:.2} ms; index resident {} bytes; process working set +{} KB, private +{} KB",
            index.len(),
            index.generator_version(),
            file.resident_bytes(),
            (ws1 as i64 - ws0 as i64) / 1024,
            (pb1 as i64 - pb0 as i64) / 1024
        );
        let largest = index.models().max_by_key(|&m| index.triangles(m).unwrap()).unwrap();
        let t = Instant::now();
        let big = file.fetch(largest).unwrap();
        println!(
            "largest model {largest:08x}: {} triangles, blob {} bytes, fetch {:.2} ms",
            index.triangles(largest).unwrap(),
            index.entry(largest).unwrap().len,
            t.elapsed().as_secs_f64() * 1000.0
        );
        assert_eq!(big.triangle_count() as u32, index.triangles(largest).unwrap());
        let models: Vec<u32> = index.models().collect();
        let mut times: Vec<f64> = models
            .iter()
            .step_by(models.len() / 200)
            .map(|&m| {
                let t = Instant::now();
                file.fetch(m).unwrap();
                t.elapsed().as_secs_f64() * 1000.0
            })
            .collect();
        times.sort_by(f64::total_cmp);
        println!(
            "{} spread fetches: median {:.3} ms, p95 {:.3} ms, max {:.3} ms",
            times.len(),
            times[times.len() / 2],
            times[times.len() * 95 / 100],
            times[times.len() - 1]
        );
        let (ws2, pb2) = memory();
        println!("after the fetches: working set +{} KB, private +{} KB over the start", (ws2 as i64 - ws0 as i64) / 1024, (pb2 as i64 - pb0 as i64) / 1024);
        // every model, lazily and from a full load: the same PropModel
        let full = read_cache(std::fs::read(&path).unwrap()).unwrap();
        let t = Instant::now();
        let same = models.iter().filter(|&&m| file.fetch(m).ok() == full.get(m)).count();
        println!("all {} models fetched one by one in {:.0} ms; {same} equal to the full load's", models.len(), t.elapsed().as_secs_f64() * 1000.0);
        assert_eq!(same, models.len());
        drop((file, big, full));

        // through the store: the IO thread loads the index, then answers one fetch
        let t = Instant::now();
        let log = KeptLines::default();
        let mut store = PropStore::open(Some(&dir), Arc::default(), log.log());
        while !store.loaded() {
            store.poll();
            std::thread::sleep(Duration::from_micros(200));
        }
        let loaded_ms = t.elapsed().as_secs_f64() * 1000.0;
        let t = Instant::now();
        assert!(store.fetch(largest));
        while store.fetched.is_empty() {
            store.poll();
            std::thread::yield_now();
        }
        println!(
            "PropStore: loaded in {loaded_ms:.2} ms (bake index and runtime cache); the largest model's fetch round trip {:.2} ms; {}",
            t.elapsed().as_secs_f64() * 1000.0,
            log.all().iter().find(|m| m.starts_with("prop cache: bake")).cloned().unwrap_or_default()
        );
        assert!(store.take_fetched()[0].1.is_ok());
    }
}
