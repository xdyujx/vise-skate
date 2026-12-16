//! `prop-bake`: the Setup bake of prop and vehicle collision models, `props.svpm` (the runtime's
//! `plugins/skate/cache/props.svpm`, spec 2026-12-13 prop physics revamp, decisions 13 to 16). Every props-folder
//! drawable / fragment the names list names (`levels/americas/props/`, as the placement index's names), every vehicle
//! model (the `vehicles_*` `.zft` fragments the entity-bounds generator takes with --vehicles: vehicles are spawned,
//! not placed) and, with --placements, every distinct model of the prop placement index (placements.sqlite) whose file
//! holds a physics bound is decoded with the runtime's own decode (`svwc::zbn::file_prop`, the live read's
//! `decode_prop_checked`) and stored as its `svwc::prop_model::PropModel` under the low 32 bits of its name64 (the
//! model hash the plugin sends), with each part's GTA material. Same bytes, same model: the live read and the bake
//! never disagree (anti-goal).
//!
//! No Python reference (decision 13: the Rust/Python parity check does not cover this file). The file is written
//! whole to `<out>.tmp` and renamed over `<out>`; its index carries each model's triangle count (`svwc::prop_cache`
//! format 2) and its `generator_version` is `svwc::zbn::PROP_TRANSLATION` (the runtime cache's too;
//! `vise-skate-gen --version-number` prints the format and then it). Setup, and the runtime at game start (its copy of
//! this exe and the names list in `plugins/skate/bake/`, `prop_bake_job`), rebake when either differs from what this
//! generator writes; the runtime ignores a bake of another format or translation (one log line, `prop_store`), so a
//! stale bake is never read. Raise PROP_TRANSLATION whenever the bake's output for the same game files changes (this
//! file, `svwc::zbn`, `svwc::prop_model` or the cache encoding).

use crate::game::Game;
use crate::placement::{build_names, find, glob};
use crate::{Log, Progress};
use anyhow::{Context, Result};
use rayon::prelude::*;
use std::collections::{BTreeMap, HashMap};
use std::path::PathBuf;
use std::sync::atomic::{AtomicUsize, Ordering};
use svwc::prop_model::PropModel;
use vicerpf_core::rpf::Archive;

pub struct Opts {
    /// The placement index (`placements.sqlite`): its models are baked too. None: the props folder and vehicles only.
    pub placements: Option<PathBuf>,
    pub out: PathBuf,
}

/// The bake's `generator_version`: the prop translation's version (the runtime cache's too).
pub fn generator_version() -> u32 {
    svwc::zbn::PROP_TRANSLATION
}

/// `--version-number`'s line: the file format and the generator_version the bake writes ("2 6"), as the bake's header
/// holds them (bytes 4..8 and 8..12); Setup rebakes when either differs.
pub fn version_line() -> String {
    format!("{} {}", svwc::prop_cache::FORMAT_VERSION, generator_version())
}

/// The runtime's model key of a name64: its low 32 bits.
fn model_key(key64: u64) -> u32 {
    (key64 & 0xFFFF_FFFF) as u32
}

/// What the bake did with the models it was given.
#[derive(Default, Debug, PartialEq)]
pub struct Tally {
    pub baked: usize,
    /// Of `baked`: models with no part people collide with (every child of their bound left out by the flag rule):
    /// baked as an empty shape, so the entity gets no collision, not a box.
    pub no_collision: usize,
    /// The file holds no bound the prop decode reads: no composite and no geometry / BVH bound (a drawable with no
    /// collision).
    pub no_bound: usize,
    /// Its bound did not decode (an undecoded type, a bad index or read, no usable part): `reasons` counts why.
    pub failed: usize,
    /// Another model with the same low 32 bits came first (by name64): this one is left out.
    pub shared_key: usize,
    pub reasons: BTreeMap<String, usize>,
}

/// One model's file bytes -> its `PropModel`, as the runtime's live read builds it from the same bound.
pub fn model_of(bytes: Vec<u8>) -> Result<PropModel, String> {
    svwc::zbn::file_prop(bytes).map(|d| d.model())
}

/// The decoded models by runtime key, in name64 order (the first of a shared low 32 bits wins). `decoded` holds each
/// model's name64 and its decode (Err `svwc::zbn::NO_BOUND` or why it failed).
pub fn collect(decoded: Vec<(u64, Result<PropModel, String>)>) -> (BTreeMap<u32, PropModel>, Tally, Vec<String>) {
    let mut decoded = decoded;
    decoded.sort_by_key(|d| d.0);
    let (mut models, mut tally, mut shared) = (BTreeMap::new(), Tally::default(), Vec::new());
    for (key64, r) in decoded {
        match r {
            Ok(m) => {
                let key = model_key(key64);
                if models.contains_key(&key) {
                    tally.shared_key += 1;
                    shared.push(format!("{key64:016X}: low 32 bits {key:08x} already baked from another model; left out"));
                    continue;
                }
                tally.no_collision += usize::from(!m.has_collision());
                models.insert(key, m);
                tally.baked += 1;
            }
            Err(e) if e == svwc::zbn::NO_BOUND => tally.no_bound += 1,
            Err(e) => {
                tally.failed += 1;
                let reason_without_counts = e.split(':').next().unwrap_or(&e).trim().to_string();
                *tally.reasons.entry(reason_without_counts).or_default() += 1;
            }
        }
    }
    (models, tally, shared)
}

/// A model to bake: its name64, archive label and file name in it.
struct Job {
    key: u64,
    arch: String,
    file: String,
    vehicle: bool,
}

/// Whether an archive path is in the props folder (`levels/americas/props/`, as the placement index's names).
fn in_props(path: &str) -> bool {
    path.contains("levels/americas/props/")
}

/// The distinct name64s of the placement index (`placements.sqlite`, table p), ascending.
fn read_placed(path: &std::path::Path) -> Result<Vec<u64>> {
    let con = rusqlite::Connection::open_with_flags(path, rusqlite::OpenFlags::SQLITE_OPEN_READ_ONLY)
        .with_context(|| format!("opening the placement index {} (vise-skate-gen placement-index writes it)", path.display()))?;
    let mut placed: Vec<u64> = Vec::new();
    let mut q = con.prepare("SELECT DISTINCT n64 FROM p")?;
    for r in q.query_map([], |r| r.get::<_, String>(0))? {
        let s = r?;
        placed.push(u64::from_str_radix(s.trim_start_matches("0x").trim_start_matches("0X"), 16).with_context(|| format!("placement key {s}"))?);
    }
    placed.sort_unstable();
    placed.dedup();
    Ok(placed)
}

/// The models to bake, each once: every props-folder drawable / fragment of `names` (name64 -> archive path,
/// `build_names`), every placed model (`placed`, when a placement index is given) and every vehicle fragment. A placed
/// model the names list lacks is counted (the second value) unless it is a vehicle.
fn select(names: &BTreeMap<u64, String>, placed: Option<&[u64]>, vehicles: BTreeMap<u64, (String, String)>) -> (Vec<Job>, usize) {
    let job = |key: u64, path: &str, vehicle: bool| {
        let (arch, file) = path.rsplit_once('/').unwrap_or(("", path));
        Job { key, arch: arch.into(), file: file.into(), vehicle }
    };
    let mut jobs: BTreeMap<u64, Job> = names.iter().filter(|(_, p)| in_props(p)).map(|(&k, p)| (k, job(k, p, false))).collect();
    let mut unnamed = 0;
    for &key in placed.unwrap_or(&[]) {
        match names.get(&key) {
            Some(p) => {
                jobs.entry(key).or_insert_with(|| job(key, p, false));
            }
            None if vehicles.contains_key(&key) => {}
            None => unnamed += 1,
        }
    }
    for (key, (arch, file)) in vehicles {
        jobs.entry(key).or_insert(Job { key, arch, file, vehicle: true });
    }
    (jobs.into_values().collect(), unnamed)
}

/// Every vehicle fragment by name64 (archive label, file name), by the entity-bounds generator's rule: a fragment in a
/// `vehicles_*` archive with no '_' in its name.
fn vehicle_fragments(game: &Game, archives: &[Archive]) -> BTreeMap<u64, (String, String)> {
    let mut vehicles: BTreeMap<u64, (String, String)> = BTreeMap::new();
    for p in find(game, archives, "*.zft") {
        let Some((arch, file)) = p.rsplit_once('/') else { continue };
        let Some(name) = file.strip_suffix(".zft") else { continue };
        if arch.rsplit('/').next().unwrap_or("").starts_with("vehicles_") && !name.contains('_') {
            vehicles.entry(vicerpf_core::hash::name64(name)).or_insert_with(|| (arch.into(), file.into()));
        }
    }
    vehicles
}

pub fn run(game: &Game, opts: &Opts, log: &Log, prog: &Progress) -> Result<()> {
    let t0 = std::time::Instant::now();
    let version = generator_version();
    log.line(&format!("vise-skate-gen prop-bake -> {} (generator_version {version})", opts.out.display()));
    let placed = match &opts.placements {
        Some(p) => {
            prog.report(0.0, "reading the placement index");
            Some(read_placed(p).map_err(crate::exit::input)?)
        }
        None => None,
    };
    prog.report(2.0, "opening the archives");
    let archives = game.archives(&[])?;
    // a model's fragment (.zft) is preferred over its drawable
    let archive_path_by_name64 = build_names(game, &archives);
    let vehicles = vehicle_fragments(game, &archives);
    let vehicle_count = vehicles.len();
    let (jobs, unnamed) = select(&archive_path_by_name64, placed.as_deref(), vehicles);
    let placed_note = match &placed {
        Some(p) => format!(", {} placed models ({unnamed} without an archive entry)", p.len()),
        None => ", no placement index".to_string(),
    };
    log.line(&format!(
        "{} props-folder models{placed_note}, {vehicle_count} vehicle models: {} files to read ({:.1} s to open the archives)",
        archive_path_by_name64.values().filter(|p| in_props(p)).count(),
        jobs.len(),
        t0.elapsed().as_secs_f64()
    ));
    // per archive: its entries by shown name (the last of a repeated name, as entity-bounds' lookup)
    let by_label: HashMap<&str, &Archive> = archives.iter().map(|a| (a.label.as_str(), a)).collect();
    let mut by_arch: BTreeMap<&str, Vec<&Job>> = BTreeMap::new();
    for j in &jobs {
        by_arch.entry(j.arch.as_str()).or_default().push(j);
    }
    let done = AtomicUsize::new(0);
    let total = jobs.len();
    let decoded: Vec<(u64, bool, Result<PropModel, String>)> = by_arch
        .par_iter()
        .flat_map_iter(|(arch, list)| {
            let a = by_label.get(arch).copied();
            let mut entries: HashMap<String, &vicerpf_core::rpf::Entry> = HashMap::new();
            if let Some(a) = a {
                for e in &a.entries {
                    entries.insert(game.name(e).to_ascii_lowercase(), e);
                }
            }
            let out: Vec<_> = list
                .par_iter()
                .map(|j| {
                    let entry = entries.get(&j.file.to_ascii_lowercase()).copied().or_else(|| a.and_then(|a| a.entries.iter().filter(|e| glob(&j.file, &game.name(e))).last()));
                    let r = match (a, entry) {
                        (Some(a), Some(e)) => match a.read(&game.exe, e) {
                            Ok(bytes) => model_of(bytes),
                            Err(e) => Err(format!("unreadable: {e:#}")),
                        },
                        _ => Err(format!("unreadable: {} not in {arch}", j.file)),
                    };
                    let d = done.fetch_add(1, Ordering::Relaxed) + 1;
                    prog.report_n(d, total, 5.0, 95.0, &format!("models {d} / {total}"));
                    (j.key, j.vehicle, r)
                })
                .collect();
            out
        })
        .collect();
    let veh_baked = decoded.iter().filter(|d| d.1 && d.2.is_ok()).count();
    let (models, tally, shared) = collect(decoded.into_iter().map(|(k, _, r)| (k, r)).collect());
    for line in &shared {
        log.line(line);
    }
    for (why, n) in &tally.reasons {
        log.line(&format!("  {n} models failed: {why}"));
    }
    // the largest models (the file's size is mostly their mesh triangles)
    let mut big: Vec<(usize, u32)> = models.iter().map(|(&k, m)| (m.mesh.len(), k)).collect();
    big.sort_unstable_by(|a, b| b.cmp(a));
    let big: Vec<String> = big.iter().take(8).map(|(n, k)| format!("{k:08x} {n}")).collect();
    log.line(&format!("decoded in {:.1} s; most mesh triangles: {}", t0.elapsed().as_secs_f64(), big.join(", ")));
    prog.report(96.0, "writing the bake");
    if let Some(d) = opts.out.parent().filter(|d| !d.as_os_str().is_empty()) {
        std::fs::create_dir_all(d)?;
    }
    svwc::prop_cache::write_cache(&opts.out, &models, version).with_context(|| format!("writing {}", opts.out.display()))?;
    let size = std::fs::metadata(&opts.out)?.len();
    let (prims, tris): (usize, usize) = models.values().fold((0, 0), |a, m| (a.0 + m.prims.len(), a.1 + m.mesh.len()));
    log.line(&format!(
        "done: {} models baked ({veh_baked} vehicles, {} with no collision people meet), {} without a bound, {} failed, {} sharing a key; {prims} primitives, {tris} mesh triangles; {} ({:.1} MB) in {:.1} s",
        tally.baked,
        tally.no_collision,
        tally.no_bound,
        tally.failed,
        tally.shared_key,
        opts.out.display(),
        size as f64 / 1e6,
        t0.elapsed().as_secs_f64()
    ));
    prog.report(100.0, "prop bake done");
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    const BASE: u64 = svwc::zbn::BASE;

    fn put(b: &mut [u8], o: usize, v: &[u8]) {
        b[o..o + v.len()].copy_from_slice(v);
    }

    /// A fragment's virtual block: a two-child composite at +0x100 (a box of material `m` and a sphere of material 12).
    fn fragment(m: u8) -> Vec<u8> {
        let mut b = vec![0u8; 0x400];
        let f3 = |b: &mut Vec<u8>, o: usize, v: [f32; 3]| (0..3).for_each(|k| put(b, o + 4 * k, &v[k].to_le_bytes()));
        b[0x110] = 6;
        f3(&mut b, 0x120, [2.0, 2.0, 2.0]);
        put(&mut b, 0x170, &(BASE + 0x300).to_le_bytes());
        put(&mut b, 0x198, &2u16.to_le_bytes());
        put(&mut b, 0x19A, &2u16.to_le_bytes());
        put(&mut b, 0x300, &(BASE + 0x200).to_le_bytes());
        put(&mut b, 0x308, &(BASE + 0x280).to_le_bytes());
        b[0x210] = 3;
        f3(&mut b, 0x220, [1.0, 1.0, 2.0]);
        b[0x24C] = m;
        b[0x290] = 0;
        f3(&mut b, 0x2A0, [0.5, 0.5, 2.5]);
        f3(&mut b, 0x2B0, [-0.5, -0.5, 1.5]);
        b[0x2CC] = 12;
        b
    }

    #[test]
    fn a_bound_becomes_the_fixtures_shapes_with_their_materials() {
        let m = model_of(fragment(9)).unwrap();

        // the box child (0..1 x 0..1 x 0..2) and the type 0 sphere (centre (0, 0, 2), radius 0.5), as
        // primitives with the materials at their +0x4C, and nothing tessellated
        const AXES: [[f32; 3]; 3] = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]];
        let want = vec![
            (svwc::prop_model::Primitive::Box { c: [0.5, 0.5, 1.0], basis: AXES, half: [0.5, 0.5, 1.0], r: 0.0 }, 9),
            (svwc::prop_model::Primitive::Sphere { c: [0.0, 0.0, 2.0], r: 0.5 }, 12),
        ];
        assert_eq!(m.prims, want);
        assert!(m.mesh.is_empty());
        assert_eq!((m.lo, m.hi), ([-0.5, -0.5, 0.0], [1.0, 1.0, 2.5]));
    }

    #[test]
    fn a_file_without_a_bound_is_counted_not_baked() {
        let (models, tally, _) = collect(vec![(1, model_of(vec![0u8; 0x400])), (2, model_of(fragment(9)))]);

        assert_eq!((models.len(), tally.baked, tally.no_bound, tally.failed), (1, 1, 1, 0));
    }

    #[test]
    fn a_model_people_never_collide_with_is_baked_with_no_collision() {
        // Arrange: both children weapon-only (type 0x2; include projectile, weapon and camera tests)
        let mut weapon_only = fragment(9);
        put(&mut weapon_only, 0x188, &(BASE + 0x380).to_le_bytes());
        for i in 0..2 {
            put(&mut weapon_only, 0x380 + 16 * i, &0x2u64.to_le_bytes());
            put(&mut weapon_only, 0x388 + 16 * i, &0x61_0000u64.to_le_bytes());
        }

        // Act
        let (models, tally, _) = collect(vec![(3, model_of(weapon_only)), (4, model_of(fragment(9)))]);

        // Assert
        assert_eq!((models.len(), tally.baked, tally.no_collision, tally.failed), (2, 2, 1, 0), "{tally:?}");
        assert!(!models[&3].has_collision());
    }

    #[test]
    fn a_shared_low_key_keeps_the_first_model_by_name64() {
        // two name64s with the same low 32 bits, the higher one given first
        let (hi, lo) = (0x2_0000_0007u64, 0x1_0000_0007u64);

        let (models, tally, shared) = collect(vec![(hi, model_of(fragment(4))), (lo, model_of(fragment(9)))]);

        assert_eq!((models.len(), tally.shared_key, shared.len()), (1, 1, 1));
        assert_eq!(models[&7].prims[0].1, 9);
    }

    #[test]
    fn the_written_bake_reads_back_with_the_generator_version() {
        let (models, _, _) = collect(vec![(0xABCD_0000_1234_5678, model_of(fragment(9)))]);
        let dir = std::env::temp_dir().join(format!("propbake-test-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let out = dir.join("props.svpm");

        svwc::prop_cache::write_cache(&out, &models, generator_version()).unwrap();

        let cache = svwc::prop_cache::read_cache(std::fs::read(&out).unwrap()).unwrap();
        assert_eq!((cache.len(), cache.generator_version()), (1, generator_version()));
        assert_eq!(cache.get(0x1234_5678), Some(models[&0x1234_5678].clone()));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    fn names(paths: &[(u64, &str)]) -> BTreeMap<u64, String> {
        paths.iter().map(|&(k, p)| (k, p.to_string())).collect()
    }

    fn keys(jobs: &[Job]) -> Vec<(u64, bool)> {
        let mut k: Vec<(u64, bool)> = jobs.iter().map(|j| (j.key, j.vehicle)).collect();
        k.sort_unstable();
        k
    }

    #[test]
    fn without_placements_every_props_folder_model_and_every_vehicle_is_baked() {
        // two props-folder models, a fragment outside the props folder, a vehicle
        let names = names(&[
            (1, "levels.rpf/levels/americas/props/a.rpf/bench.zdr"),
            (2, "levels.rpf/levels/americas/props/b.rpf/bin.zft"),
            (3, "levels.rpf/levels/americas/map/c.rpf/bridge.zft"),
        ]);
        let vehicles = BTreeMap::from([(9u64, ("vehicles.rpf/vehicles_x.rpf".to_string(), "car.zft".to_string()))]);

        let (jobs, unnamed) = select(&names, None, vehicles);

        assert_eq!(keys(&jobs), vec![(1, false), (2, false), (9, true)]);
        assert_eq!(unnamed, 0);
        assert_eq!((jobs[0].arch.as_str(), jobs[0].file.as_str()), ("levels.rpf/levels/americas/props/a.rpf", "bench.zdr"));
    }

    #[test]
    fn placements_add_their_models_and_count_the_unnamed() {
        // placed: a props-folder model (no double), a map fragment, a vehicle, a name64 the names list lacks
        let names = names(&[
            (1, "levels.rpf/levels/americas/props/a.rpf/bench.zdr"),
            (3, "levels.rpf/levels/americas/map/c.rpf/bridge.zft"),
        ]);
        let vehicles = BTreeMap::from([(9u64, ("vehicles.rpf/vehicles_x.rpf".to_string(), "car.zft".to_string()))]);

        let (jobs, unnamed) = select(&names, Some(&[1, 3, 9, 77]), vehicles);

        // a placed vehicle is baked once, as a placed model (the names list lacks it: its vehicle entry)
        assert_eq!(keys(&jobs), vec![(1, false), (3, false), (9, true)]);
        assert_eq!(unnamed, 1);
    }

    #[test]
    fn the_version_line_names_the_file_format_and_the_translation() {
        // Setup compares both with the bake's header (bytes 4..12) to decide whether to rebake
        assert_eq!(version_line(), format!("{} {}", svwc::prop_cache::FORMAT_VERSION, svwc::zbn::PROP_TRANSLATION));
    }
}
