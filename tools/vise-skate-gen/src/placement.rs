//! `placement-index`: the prop placement index (placements.sqlite + names.tsv), a port of
//! `gen_skate_object_rails.py index` that writes the same rows: every *_metadata.rpf under levels/americas/map read in
//! memory (the Python extracts 2.8 GB to temp), every 8-aligned u64 that is the name64 of a prop drawable / fragment
//! checked as an entity record (quaternion at R-0x10, position R+0x18, scale R+0x34 / R+0x38).

use crate::game::Game;
use crate::pymath::{py_round_n, NeumaierSum};
use crate::{Log, Progress};
use anyhow::{Context, Result};
use rayon::prelude::*;
use std::collections::{BTreeMap, HashSet};
use std::path::Path;
use std::sync::atomic::{AtomicUsize, Ordering};
use vicerpf_core::rpf::Archive;

/// vicerpf's glob (ASCII case folded, * and ?).
pub fn glob(p: &str, s: &str) -> bool {
    let (p, s) = (p.as_bytes(), s.as_bytes());
    let eq = |a: u8, b: u8| a == b'?' || a.eq_ignore_ascii_case(&b);
    let (mut pi, mut si, mut star, mut mark) = (0, 0, None, 0);
    while si < s.len() {
        if pi < p.len() && p[pi] != b'*' && eq(p[pi], s[si]) {
            pi += 1;
            si += 1
        } else if pi < p.len() && p[pi] == b'*' {
            star = Some(pi);
            mark = si;
            pi += 1
        } else if let Some(st) = star {
            pi = st + 1;
            mark += 1;
            si = mark
        } else {
            return false;
        }
    }
    p[pi..].iter().all(|&c| c == b'*')
}

/// `vicerpf find <game> <pattern>`: archive path + shown name of every matching entry.
pub fn find(game: &Game, archives: &[Archive], pattern: &str) -> Vec<String> {
    let mut out = Vec::new();
    for a in archives {
        for e in &a.entries {
            let name = game.name(e);
            let path = format!("{}/{name}", a.label);
            if glob(pattern, &name) || glob(pattern, &path) {
                out.push(path);
            }
        }
    }
    out
}

/// name_index() of the Python: name64 -> archive entry path (.zft preferred over .zdr), props + every fragment.
pub fn build_names(game: &Game, archives: &[Archive]) -> BTreeMap<u64, String> {
    let props = |v: Vec<String>| v.into_iter().filter(|x| x.contains("levels/americas/props/")).collect::<Vec<_>>();
    let zft = find(game, archives, "*.zft");
    let mut lines = props(zft.clone());
    lines.extend(props(find(game, archives, "*.zdr")));
    lines.extend(zft.into_iter().filter(|x| x.ends_with(".zft")));
    let mut out: BTreeMap<u64, String> = BTreeMap::new();
    for p in lines {
        let base = p.rsplit('/').next().unwrap();
        let (name, ext) = match base.rfind('.') {
            Some(i) if i > 0 => (&base[..i], &base[i..]),
            _ => (base, ""),
        };
        if (ext != ".zft" && ext != ".zdr") || p.contains("core_bvh4") {
            continue;
        }
        let k = vicerpf_core::hash::name64(name);
        match out.get(&k) {
            Some(old) if !(ext == ".zft" && !old.ends_with(".zft")) => {}
            _ => {
                out.insert(k, p);
            }
        }
    }
    out
}

pub fn hexkey(k: u64) -> String {
    format!("0x{k:016X}")
}

/// vicerpf extract's file-name cleaning of one path part.
fn safe_part(part: &str) -> String {
    let s: String = part.chars().map(|c| if "<>:\"|?*".contains(c) || c.is_control() { '_' } else { c }).collect();
    if s == ".." || s == "." {
        "_".into()
    } else {
        s
    }
}

struct Rec {
    k: u64,
    pos: [f64; 3],
    q: [f64; 4],
    sxy: f64,
    sz: f64,
    ymap: String,
}

struct Scan {
    files: u64,
    bytes: u64,
    cand: u64,
    ents: Vec<Rec>,
}

/// scan_meta of the Python: one *_metadata.rpf, its entries as vicerpf extracts them (non-recursive) in path order.
fn scan_meta(game: &Game, a: &Archive, keys: &HashSet<u64>) -> Scan {
    let dir: Vec<String> = a.label.split('/').map(safe_part).collect();
    let mut by_path: BTreeMap<String, &vicerpf_core::rpf::Entry> = BTreeMap::new();
    for e in &a.entries {
        let mut p = dir.clone();
        p.extend(game.name(e).split('/').map(safe_part));
        by_path.insert(p.join("/"), e); // a repeated name overwrites on disk
    }
    let mut s = Scan { files: 0, bytes: 0, cand: 0, ents: Vec::new() };
    for (ymap, e) in by_path {
        let Ok(d) = a.read(&game.exe, e) else { continue };
        s.files += 1;
        s.bytes += d.len() as u64;
        let n8 = d.len() / 8;
        if n8 < 8 {
            continue;
        }
        let mut hits: Vec<(u64, usize)> = Vec::new();
        for i in 0..n8 {
            let k = u64::from_le_bytes(d[i * 8..i * 8 + 8].try_into().unwrap());
            if keys.contains(&k) {
                hits.push((k, i * 8));
            }
        }
        hits.sort();
        let f = |o: usize| f32::from_le_bytes(d[o..o + 4].try_into().unwrap()) as f64;
        for (k, r) in hits {
            if r < 0x10 || r + 0x3C > d.len() {
                continue;
            }
            s.cand += 1;
            let q = [f(r - 0x10), f(r - 0xC), f(r - 8), f(r - 4)];
            let pos = [f(r + 0x18), f(r + 0x1C), f(r + 0x20)];
            let (sxy, sz) = (f(r + 0x34), f(r + 0x38));
            let mut qq = NeumaierSum::new();
            for c in q {
                qq.add(c * c);
            }
            if q.iter().all(|c| c.is_finite())
                && (qq.value() - 1.0).abs() <= 1e-3
                && pos.iter().all(|c| c.is_finite() && c.abs() < 30000.0)
                && 0.05 < sxy
                && sxy < 20.0
                && 0.05 < sz
                && sz < 20.0
            {
                s.ents.push(Rec {
                    k,
                    pos: pos.map(|c| py_round_n(c, 4)),
                    q: q.map(|c| py_round_n(c, 6)),
                    sxy: py_round_n(sxy, 5),
                    sz: py_round_n(sz, 5),
                    ymap: ymap.clone(),
                });
            }
        }
    }
    s
}

pub fn run(game: &Game, an: &Path, log: &Log, prog: &Progress) -> Result<()> {
    let t0 = std::time::Instant::now();
    std::fs::create_dir_all(an)?;
    prog.report(0.0, "opening the archives");
    let archives = game.archives(&[])?;
    // names.tsv: kept when it exists (the Python's cache; world-cache reads it too)
    let names_p = an.join("names.tsv");
    let mut names: BTreeMap<u64, String> = BTreeMap::new();
    if names_p.is_file() {
        for line in std::fs::read_to_string(&names_p)?.lines() {
            let (k, p) = line.split_once('\t').context("names.tsv: key<TAB>path")?;
            names.insert(u64::from_str_radix(k.trim_start_matches("0x"), 16)?, p.to_string());
        }
    } else {
        names = build_names(game, &archives);
        // CRLF: the Python writes it in text mode on Windows
        let s: String = names.iter().map(|(k, p)| format!("{}\t{p}\r\n", hexkey(*k))).collect();
        std::fs::write(&names_p, s)?;
    }
    let keys: HashSet<u64> = names.iter().filter(|(_, p)| p.contains("levels/americas/props/")).map(|(k, _)| *k).collect();
    let mut metas: Vec<&Archive> = archives.iter().filter(|a| glob("*_metadata.rpf", &a.label) && a.label.contains("levels/americas/map/")).collect();
    metas.sort_by(|a, b| a.label.cmp(&b.label));
    log.line(&format!("index: {} prop archetype keys, {} *_metadata.rpf containers", keys.len(), metas.len()));
    let done = AtomicUsize::new(0);
    let scans: Vec<Scan> = metas
        .par_iter()
        .map(|a| {
            let s = scan_meta(game, a, &keys);
            let d = done.fetch_add(1, Ordering::Relaxed) + 1;
            prog.report_n(d, metas.len(), 0.0, 95.0, &format!("containers {d} / {}", metas.len()));
            s
        })
        .collect();
    let (nfiles, nbytes, cand, nrows) = scans.iter().fold((0, 0, 0, 0), |t, s| (t.0 + s.files, t.1 + s.bytes, t.2 + s.cand, t.3 + s.ents.len()));
    let db = an.join("placements.sqlite");
    if db.exists() {
        std::fs::remove_file(&db)?;
    }
    let mut con = rusqlite::Connection::open(&db)?;
    con.execute(
        "CREATE TABLE p (n64 TEXT, x REAL, y REAL, z REAL, qx REAL, qy REAL, qz REAL, qw REAL, sxy REAL, sz REAL, cx INTEGER, cy INTEGER, ymap TEXT, rpf TEXT)",
        [],
    )?;
    let tx = con.transaction()?;
    let mut n = 0u64;
    {
        let mut ins = tx.prepare("INSERT INTO p VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?)")?;
        // lod copies / variants: one record per model + position (the first, in container order)
        let mut seen: HashSet<(u64, [u64; 3])> = HashSet::new();
        for (a, s) in metas.iter().zip(&scans) {
            for e in &s.ents {
                if !seen.insert((e.k, e.pos.map(|c| py_round_n(c, 2).to_bits()))) {
                    continue;
                }
                let [x, y, z] = e.pos;
                ins.execute(rusqlite::params![
                    hexkey(e.k),
                    x,
                    y,
                    z,
                    e.q[0],
                    e.q[1],
                    e.q[2],
                    e.q[3],
                    e.sxy,
                    e.sz,
                    (x / 64.0).floor() as i64,
                    (y / 64.0).floor() as i64,
                    e.ymap,
                    a.label
                ])?;
                n += 1;
            }
        }
    }
    tx.commit()?;
    con.execute("CREATE INDEX pc ON p (cx, cy)", [])?;
    con.execute("CREATE INDEX pk ON p (n64)", [])?;
    log.line(&format!(
        "index: {nfiles} metadata files ({:.2} GB), {cand} name64 matches, {nrows} valid records -> {n} placements (deduped) in {}, {:.0} s",
        nbytes as f64 / 1e9,
        db.display(),
        t0.elapsed().as_secs_f64()
    ));
    prog.report(100.0, "placement index done");
    Ok(())
}
