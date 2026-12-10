//! `world-cache`: the static-world collision cache (SKWC tiles), a port of tools/gen/gen_skate_world_cache.py that
//! writes the same bytes (Python stays the reference: `--python-world-data` in setup.ps1, compare-tiles here).
//!
//! Stages (as the Python generator):
//!   geom   every map container (levels/americas/map, environment + terrain, water / low-poly left out) read in memory:
//!          its base .zbn files decoded, the children a ped collides with kept, primitives tessellated, every triangle
//!          clipped into the 64 m cells in millimetres. One block per (cell, container), zlib level 1, in a parts file
//!          per container under the work folder (the Python generator's parts/<cell>/<container>.bin, same raw bytes).
//!   props  footprints of placed props with their own collision (placements.sqlite + names.tsv of the prop placement
//!          index, the archetypes' embedded bound boxes): a 1 m mask per cell.
//!   tiles  per cell: the blocks in container-tag order, exact repeats / degenerates dropped, under --zcut dropped,
//!          coplanar merge (simplify.rs), encoded and compressed with the Windows Compression API (LZMS by default).
//! Format: gen_skate_world_cache.py's docstring and code/brain/world/skate/notes/2026-12-09-world-cache.md.

use crate::game::Game;
use crate::pymath::py_round;
use crate::zbn::{self, Bad, Mat, Tri, V3};
use crate::{compress, Log, Progress};
use anyhow::{bail, Context, Result};
use rayon::prelude::*;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Mutex;
use vicerpf_core::rpf::Archive;

pub const CELL_MM: i64 = 64000;
const PED: u64 = 1 << 9;
const FOLIAGE: u64 = 1 << 19;
const STAIRS: u64 = 1 << 30;
const PROP_PAD: f64 = 0.25;

pub struct Opts {
    pub out: PathBuf,
    pub work: PathBuf,
    pub only: Vec<String>,
    pub region: Option<[i64; 4]>,
    pub simplify: bool,
    pub compress: u32,
    pub zcut: Option<f64>,
    pub props: bool,
    pub placements: PathBuf,
    pub prop_names: PathBuf,
    pub tiles_only: bool,
    pub keep_parts: bool,
    pub compare_parts: Option<PathBuf>,
    pub compare_props: Option<PathBuf>,
    pub python_parts: Option<PathBuf>,
    pub cells: Option<Vec<(i64, i64)>>,
}

// =====================================================================================================================
// container / file selection
// =====================================================================================================================
fn file_class(name: &str, re_block: &regex::Regex, re_terrain: &regex::Regex, re_hash: &regex::Regex) -> &'static str {
    let n = name.to_lowercase();
    if n.starts_with("hi@") || n.starts_with("ma@") {
        return "hi";
    }
    if n.contains("low_poly") || n.contains("_water") {
        return "skip";
    }
    if re_block.is_match(&n) || re_terrain.is_match(&n) {
        return "base";
    }
    if re_hash.is_match(&n) {
        return "hashed";
    }
    "state"
}

fn keep_child(tf: u64, inc: u64) -> bool {
    if tf == 0 && inc == 0 {
        return true;
    }
    inc & PED != 0 && tf & FOLIAGE == 0 && tf & STAIRS == 0
}

/// Python's safe(): runs of other characters -> '_', the last 150 characters.
pub fn safe_tag(p: &str) -> String {
    let mut s = String::new();
    let mut run = false;
    for c in p.chars() {
        if c.is_ascii_alphanumeric() || c == '_' || c == '.' || c == '-' {
            s.push(c);
            run = false;
        } else if !run {
            s.push('_');
            run = true;
        }
    }
    let n = s.chars().count();
    if n > 150 {
        s.chars().skip(n - 150).collect()
    } else {
        s
    }
}

// =====================================================================================================================
// decode
// =====================================================================================================================
#[derive(Default, Clone)]
pub struct GeomStats {
    pub files: u64,
    pub bytes: u64,
    pub base_files: u64,
    pub skipped: BTreeMap<String, u64>,
    pub errors: u64,
    pub child_kept: u64,
    pub child_dropped: u64,
    pub tris: u64,
    pub tris_dropped: u64,
    pub boxes: u64,
    pub tubes: u64,
    pub spheres: u64,
    pub bad_index: u64,
    pub unknown_type: u64,
    pub dropped_by_flags: BTreeMap<String, u64>,
    pub out_tris: u64,
    pub split: u64,
    pub cells: u64,
    pub dup_names: u64,
}

impl GeomStats {
    fn merge(&mut self, o: &GeomStats) {
        self.files += o.files;
        self.bytes += o.bytes;
        self.base_files += o.base_files;
        for (k, v) in &o.skipped {
            *self.skipped.entry(k.clone()).or_default() += v;
        }
        self.errors += o.errors;
        self.child_kept += o.child_kept;
        self.child_dropped += o.child_dropped;
        self.tris += o.tris;
        self.tris_dropped += o.tris_dropped;
        self.boxes += o.boxes;
        self.tubes += o.tubes;
        self.spheres += o.spheres;
        self.bad_index += o.bad_index;
        self.unknown_type += o.unknown_type;
        for (k, v) in &o.dropped_by_flags {
            *self.dropped_by_flags.entry(k.clone()).or_default() += v;
        }
        self.out_tris += o.out_tris;
        self.split += o.split;
        self.cells += o.cells;
        self.dup_names += o.dup_names;
    }
}

/// Bad = Python's caught errors (the file is skipped); Fatal = an error Python does not catch (TypeError on a null
/// pointer, NaN coordinates, int overflow): the Python worker fails and the whole container is left out.
enum E {
    Bad,
    Fatal(&'static str),
}
impl From<Bad> for E {
    fn from(_: Bad) -> E {
        E::Bad
    }
}

fn walk(b: &[u8], o: usize, mat: &Mat, flags: (u64, u64), out: &mut Vec<(Tri, u64)>, st: &mut GeomStats) -> Result<(), E> {
    use zbn::*;
    let t = u8_at(b, o + 0x10)?;
    if t == T_COMPOSITE {
        let arr = ptr_at(b, o + 0x70)?;
        let mats = ptr_at(b, o + 0x78)?;
        let fl = ptr_at(b, o + 0x88)?;
        let n = u16_at(b, o + 0x9A)? as usize;
        for i in 0..n {
            let Some(arr) = arr else { return Err(E::Fatal("composite without a child array")) };
            let Some(c) = ptr_at(b, arr + 8 * i)? else { continue };
            let mut m: Mat = None;
            if let Some(mp) = mats {
                let base = mp + 0x40 * i;
                let mut v = [0f64; 16];
                for (k, x) in v.iter_mut().enumerate() {
                    *x = f32_at(b, base + 4 * k)?;
                }
                let mm = [[v[0], v[1], v[2]], [v[4], v[5], v[6]], [v[8], v[9], v[10]], [v[12], v[13], v[14]]];
                let ident = (0..4).all(|i2| (0..3).all(|k| (mm[i2][k] - if i2 == k { 1.0 } else { 0.0 }).abs() < 1e-7));
                if !ident {
                    m = Some(mm);
                }
            }
            let f = match fl {
                Some(fp) => (u64_at(b, fp + 16 * i)?, u64_at(b, fp + 16 * i + 8)?),
                None => (0, 0),
            };
            walk(b, c, &mul(mat, &m), f, out, st)?;
        }
        return Ok(());
    }
    let keep = keep_child(flags.0, flags.1);
    if t == T_BVH || t == T_GEOM {
        let nv = u32_at(b, o + 0xD0)? as usize;
        let np = u32_at(b, o + 0xD4)? as usize;
        if !keep {
            st.child_dropped += 1;
            st.tris_dropped += np as u64;
            *st.dropped_by_flags.entry(format!("{:#x}/{:#x}", flags.0, flags.1)).or_default() += np as u64;
            return Ok(());
        }
        st.child_kept += 1;
        let uq = vec3_at(b, o + 0x90)?;
        let ctr = vec3_at(b, o + 0xA0)?;
        let vp = ptr_at(b, o + 0xB0)?;
        let pp = ptr_at(b, o + 0x88)?;
        let Some(vp) = vp else { return Err(E::Fatal("geometry without vertices")) };
        if nv > 0 && vp + 6 * nv > b.len() {
            return Err(E::Bad);
        }
        let mut vv: Vec<V3> = Vec::with_capacity(nv);
        for i in 0..nv {
            let q = vp + 6 * i;
            let a0 = i16::from_le_bytes([b[q], b[q + 1]]) as f64;
            let a1 = i16::from_le_bytes([b[q + 2], b[q + 3]]) as f64;
            let a2 = i16::from_le_bytes([b[q + 4], b[q + 5]]) as f64;
            vv.push([a0 * uq[0] + ctr[0], a1 * uq[1] + ctr[1], a2 * uq[2] + ctr[2]]);
        }
        if mat.is_some() {
            for p in vv.iter_mut() {
                *p = xf(mat, *p);
            }
        }
        let nm = u8_at(b, o + 0x120)? as usize;
        let mp = ptr_at(b, o + 0xF0)?;
        let ip = ptr_at(b, o + 0x118)?;
        let mut mids = Vec::with_capacity(nm);
        if let Some(mp) = mp {
            for k in 0..nm {
                mids.push(u64_at(b, mp + 8 * k)?);
            }
        }
        let pm: &[u8] = match ip {
            Some(ip) => &b[ip.min(b.len())..(ip + np).min(b.len())],
            None => &[],
        };
        let pm_none = ip.is_none();
        let Some(pp) = pp else { return Err(E::Fatal("geometry without polygons")) };
        if np > 0 && pp + 16 * np > b.len() {
            return Err(E::Bad);
        }
        let mut tmp: Vec<Tri> = Vec::new();
        for k in 0..np {
            let q = pp + 16 * k;
            let w = |x: usize| u16::from_le_bytes([b[q + 2 * x], b[q + 2 * x + 1]]) as usize;
            let typ = b[q + 3];
            // pm = bytes(np) when there is no index array: material index 0
            let mi = if pm_none { 0 } else if k < pm.len() { pm[k] as usize } else { 0 };
            let mid = if mi < mids.len() { mids[mi] } else { 0 };
            if typ == P_TRI {
                let (i0, i1, i2) = (w(2) & 0x7FFF, w(3) & 0x7FFF, w(4) & 0x7FFF);
                if i0 >= nv || i1 >= nv || i2 >= nv {
                    st.bad_index += 1;
                    continue;
                }
                out.push(([vv[i0], vv[i1], vv[i2]], mid));
                st.tris += 1;
            } else if typ == P_CAPSULE || typ == P_CYLINDER {
                let (e0, e1) = (w(0), w(4));
                let r = f32_at(b, q + 4)?;
                if e0 < nv && e1 < nv && 0.0 < r && r < 50.0 {
                    tmp.clear();
                    prism_tris(vv[e0], vv[e1], r, &mut tmp);
                    out.extend(tmp.iter().map(|t| (*t, mid)));
                    st.tubes += 1;
                }
            } else if typ == P_BOX {
                let vs = [w(2), w(3), w(4), w(5)];
                if vs.iter().all(|&x| x < nv) {
                    tmp.clear();
                    box_tris([vv[vs[0]], vv[vs[1]], vv[vs[2]], vv[vs[3]]], &mut tmp);
                    out.extend(tmp.iter().map(|t| (*t, mid)));
                    st.boxes += 1;
                }
            } else if typ == P_SPHERE {
                let e0 = w(0);
                let r = f32_at(b, q + 4)?;
                if e0 < nv && 0.0 < r && r < 50.0 {
                    let c = vv[e0];
                    tmp.clear();
                    prism_tris([c[0], c[1], c[2] - r * 0.7], [c[0], c[1], c[2] + r * 0.7], r, &mut tmp);
                    out.extend(tmp.iter().map(|t| (*t, mid)));
                    st.spheres += 1;
                }
            }
        }
        return Ok(());
    }
    if !keep {
        st.child_dropped += 1;
        return Ok(());
    }
    let mn = vec3_at(b, o + 0x30)?;
    let mx = vec3_at(b, o + 0x20)?;
    let mid = u32_at(b, o + 0x4C)? as u64;
    let mut tmp: Vec<Tri> = Vec::new();
    if t == T_BOX {
        let loc = [[mn[0], mn[1], mn[2]], [mx[0], mx[1], mn[2]], [mx[0], mn[1], mx[2]], [mn[0], mx[1], mx[2]]];
        box_tris([xf(mat, loc[0]), xf(mat, loc[1]), xf(mat, loc[2]), xf(mat, loc[3])], &mut tmp);
        out.extend(tmp.iter().map(|t| (*t, mid)));
        st.boxes += 1;
    } else if ROUND.contains(&t) {
        let (cx, cy, cz) = ((mn[0] + mx[0]) * 0.5, (mn[1] + mx[1]) * 0.5, (mn[2] + mx[2]) * 0.5);
        let (r, hy) = ((mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5);
        let h = if t == 1 { crate::pymath::py_max(0.0, hy - r) } else { hy * if t == 0 { 0.7 } else { 1.0 } };
        prism_tris(xf(mat, [cx, cy - h, cz]), xf(mat, [cx, cy + h, cz]), r, &mut tmp);
        out.extend(tmp.iter().map(|t| (*t, mid)));
        st.tubes += 1;
    } else {
        st.unknown_type += 1;
    }
    Ok(())
}

// =====================================================================================================================
// clipping into 64 m cells (millimetres)
// =====================================================================================================================
fn mm(p: V3) -> Option<[i64; 3]> {
    Some([py_round(p[0] * 1000.0)?, py_round(p[1] * 1000.0)?, py_round(p[2] * 1000.0)?])
}

fn clip(poly: &[V3], axis: usize, val: f64, keep_ge: bool) -> Vec<V3> {
    let mut out = Vec::with_capacity(poly.len() + 2);
    let n = poly.len();
    for i in 0..n {
        let (p, q) = (poly[i], poly[(i + 1) % n]);
        let pin = if keep_ge { p[axis] >= val } else { p[axis] <= val };
        let qin = if keep_ge { q[axis] >= val } else { q[axis] <= val };
        if pin {
            out.push(p);
        }
        if pin != qin {
            let t = (val - p[axis]) / (q[axis] - p[axis]);
            let mut r = [0.0; 3];
            for k in 0..3 {
                r[k] = if k != axis { p[k] + (q[k] - p[k]) * t } else { val };
            }
            out.push(r);
        }
    }
    out
}

type ITri = [i64; 9];

/// split_cells: one float triangle -> (cx, cy, integer-mm triangle) pieces. None = NaN / infinite corner (Python
/// raises there, outside its try: the container fails).
fn split_cells(t: &Tri, out: &mut Vec<(i64, i64, ITri)>) -> Option<()> {
    let (a, b, c) = (mm(t[0])?, mm(t[1])?, mm(t[2])?);
    let (x0, x1) = (a[0].min(b[0]).min(c[0]), a[0].max(b[0]).max(c[0]));
    let (y0, y1) = (a[1].min(b[1]).min(c[1]), a[1].max(b[1]).max(c[1]));
    let (cx0, mut cx1, cy0, mut cy1) = (x0.div_euclid(CELL_MM), x1.div_euclid(CELL_MM), y0.div_euclid(CELL_MM), y1.div_euclid(CELL_MM));
    if x1.rem_euclid(CELL_MM) == 0 && cx1 > cx0 {
        cx1 -= 1;
    }
    if y1.rem_euclid(CELL_MM) == 0 && cy1 > cy0 {
        cy1 -= 1;
    }
    if cx0 == cx1 && cy0 == cy1 {
        out.push((cx0, cy0, [a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1], c[2]]));
        return Some(());
    }
    let f = |p: [i64; 3]| [p[0] as f64, p[1] as f64, p[2] as f64];
    let base = [f(a), f(b), f(c)];
    for cx in cx0..=cx1 {
        let px = clip(&clip(&base, 0, (cx * CELL_MM) as f64, true), 0, ((cx + 1) * CELL_MM) as f64, false);
        if px.len() < 3 {
            continue;
        }
        for cy in cy0..=cy1 {
            let poly = clip(&clip(&px, 1, (cy * CELL_MM) as f64, true), 1, ((cy + 1) * CELL_MM) as f64, false);
            if poly.len() < 3 {
                continue;
            }
            let mut q = Vec::with_capacity(poly.len());
            for p in &poly {
                q.push([py_round(p[0])?, py_round(p[1])?, py_round(p[2])?]);
            }
            for i in 1..q.len() - 1 {
                out.push((cx, cy, [q[0][0], q[0][1], q[0][2], q[i][0], q[i][1], q[i][2], q[i + 1][0], q[i + 1][1], q[i + 1][2]]));
            }
        }
    }
    Some(())
}

// =====================================================================================================================
// stage geom
// =====================================================================================================================
/// One container's blocks: (cell, offset in its parts file, stored length, triangles).
#[derive(Clone)]
pub struct Block {
    pub cell: (i64, i64),
    pub off: u64,
    pub len: u32,
    pub ntris: u32,
}

pub struct ContainerParts {
    pub label: String,
    pub tag: String,
    pub file: PathBuf,
    pub blocks: Vec<Block>,
    pub stats: GeomStats,
    pub failed: Option<String>,
}

/// The raw block of the Python parts format: u32 n, u32 0, n x 9 i32, n x u64.
fn encode_block(ints: &[i32], mids: &[u64]) -> Vec<u8> {
    let n = mids.len();
    let mut raw = Vec::with_capacity(8 + 36 * n + 8 * n);
    raw.extend_from_slice(&(n as u32).to_le_bytes());
    raw.extend_from_slice(&0u32.to_le_bytes());
    for v in ints {
        raw.extend_from_slice(&v.to_le_bytes());
    }
    for m in mids {
        raw.extend_from_slice(&m.to_le_bytes());
    }
    raw
}

fn zlib1(raw: &[u8]) -> Vec<u8> {
    let mut e = flate2::write::ZlibEncoder::new(Vec::with_capacity(raw.len() / 3), flate2::Compression::new(1));
    e.write_all(raw).unwrap();
    e.finish().unwrap()
}

fn unzlib(z: &[u8]) -> Result<Vec<u8>> {
    let mut out = Vec::new();
    flate2::read::ZlibDecoder::new(z).read_to_end(&mut out)?;
    Ok(out)
}

struct Regs {
    block: regex::Regex,
    terrain: regex::Regex,
    hash: regex::Regex,
}

fn do_container(game: &Game, a: &Archive, region: Option<[i64; 4]>, parts_dir: &Path, regs: &Regs, compare: Option<&Path>, cmp: &CompareStats) -> ContainerParts {
    let tag = safe_tag(&a.label);
    let file = parts_dir.join(format!("{tag}.parts"));
    let mut cp = ContainerParts { label: a.label.clone(), tag: tag.clone(), file: file.clone(), blocks: Vec::new(), stats: GeomStats::default(), failed: None };
    // the .zbn entries as vicerpf extracts them (non-recursive), by shown name; a repeated name overwrites on disk
    let mut by_name: BTreeMap<String, &vicerpf_core::rpf::Entry> = BTreeMap::new();
    for e in &a.entries {
        let n = game.name(e);
        if n.ends_with(".zbn") {
            if by_name.insert(n.replace('/', "\\"), e).is_some() {
                cp.stats.dup_names += 1;
            }
        }
    }
    cp.stats.files = by_name.len() as u64;
    // decode (files in parallel), then clip in file order
    let names: Vec<(&String, &&vicerpf_core::rpf::Entry)> = by_name.iter().collect();
    struct FileOut {
        tris: Vec<(Tri, u64)>,
        st: GeomStats,
        fatal: Option<&'static str>,
        cls: &'static str,
        name: String,
    }
    let decoded: Vec<FileOut> = names
        .par_iter()
        .map(|(n, e)| {
            let short = n.rsplit('\\').next().unwrap_or(n).to_string();
            let cls = file_class(&short, &regs.block, &regs.terrain, &regs.hash);
            let mut fo = FileOut { tris: Vec::new(), st: GeomStats::default(), fatal: None, cls, name: short };
            if cls != "base" {
                return fo;
            }
            fo.st.base_files = 1;
            let b = match a.read(&game.exe, e) {
                Ok(b) => b,
                Err(_) => {
                    fo.st.errors = 1;
                    return fo;
                }
            };
            fo.st.bytes = b.len() as u64;
            match walk(&b, 0, &None, (0, 0), &mut fo.tris, &mut fo.st) {
                Ok(()) => {}
                Err(E::Bad) => {
                    fo.st.errors += 1;
                    fo.tris.clear();
                }
                Err(E::Fatal(why)) => fo.fatal = Some(why),
            }
            fo
        })
        .collect();
    let mut cells: HashMap<(i64, i64), (Vec<i32>, Vec<u64>)> = HashMap::new();
    let mut pieces = Vec::new();
    let mut state_files = 0;
    for fo in decoded {
        if fo.cls != "base" {
            *cp.stats.skipped.entry(fo.cls.to_string()).or_default() += 1;
            if fo.cls == "state" {
                state_files += 1;
            }
            continue;
        }
        cp.stats.merge(&fo.st);
        if let Some(why) = fo.fatal {
            cp.failed = Some(format!("{}: {why}", fo.name));
            return cp;
        }
        for (t, mid) in &fo.tris {
            pieces.clear();
            if split_cells(t, &mut pieces).is_none() {
                cp.failed = Some(format!("{}: a NaN / infinite corner", fo.name));
                return cp;
            }
            if pieces.len() > 1 {
                cp.stats.split += 1;
            }
            for (cx, cy, tri) in &pieces {
                if let Some(r) = region {
                    if !(r[0] <= *cx && *cx <= r[2] && r[1] <= *cy && *cy <= r[3]) {
                        continue;
                    }
                }
                let ent = cells.entry((*cx, *cy)).or_default();
                for v in tri {
                    match i32::try_from(*v) {
                        Ok(x) => ent.0.push(x),
                        Err(_) => {
                            cp.failed = Some(format!("{}: a coordinate past 32 bits", fo.name));
                            return cp;
                        }
                    }
                }
                ent.1.push(*mid);
                cp.stats.out_tris += 1;
            }
        }
    }
    let _ = state_files;
    cp.stats.cells = cells.len() as u64;
    // write: one parts file per container, blocks in cell order
    let mut keys: Vec<(i64, i64)> = cells.keys().copied().collect();
    keys.sort();
    let mut f = match std::fs::File::create(&file) {
        Ok(f) => std::io::BufWriter::new(f),
        Err(e) => {
            cp.failed = Some(format!("creating {}: {e}", file.display()));
            return cp;
        }
    };
    let mut off = 0u64;
    for k in keys {
        let (ints, mids) = &cells[&k];
        let raw = encode_block(ints, mids);
        if let Some(dir) = compare {
            compare_block(dir, k, &tag, &raw, cmp);
        }
        let z = zlib1(&raw);
        if f.write_all(&z).is_err() {
            cp.failed = Some(format!("writing {}", file.display()));
            return cp;
        }
        cp.blocks.push(Block { cell: k, off, len: z.len() as u32, ntris: mids.len() as u32 });
        off += z.len() as u64;
    }
    if f.flush().is_err() {
        cp.failed = Some(format!("writing {}", file.display()));
    }
    cp
}

#[derive(Default)]
pub struct CompareStats {
    pub same: AtomicUsize,
    pub differ: AtomicUsize,
    pub missing: AtomicUsize,
    pub examples: Mutex<Vec<String>>,
}

/// --compare-parts: the Python parts file of the same (cell, container), decompressed, must hold the same bytes.
fn compare_block(dir: &Path, cell: (i64, i64), tag: &str, raw: &[u8], cmp: &CompareStats) {
    let p = dir.join(format!("{}_{}", cell.0, cell.1)).join(format!("{tag}.bin"));
    let got = std::fs::read(&p).ok().and_then(|z| unzlib(&z).ok());
    match got {
        None => {
            cmp.missing.fetch_add(1, Ordering::Relaxed);
            let mut ex = cmp.examples.lock().unwrap();
            if ex.len() < 20 {
                ex.push(format!("python part missing: {}", p.display()));
            }
        }
        Some(py) if py == raw => {
            cmp.same.fetch_add(1, Ordering::Relaxed);
        }
        Some(py) => {
            cmp.differ.fetch_add(1, Ordering::Relaxed);
            let mut ex = cmp.examples.lock().unwrap();
            if ex.len() < 20 {
                let n_py = u32::from_le_bytes(py[0..4].try_into().unwrap());
                let n_rs = u32::from_le_bytes(raw[0..4].try_into().unwrap());
                let first = py.iter().zip(raw.iter()).position(|(a, b)| a != b);
                ex.push(format!("differs: {} (python {n_py} tris, rust {n_rs}; first differing byte {first:?})", p.display()));
            }
        }
    }
}

/// Parts index (work/parts.tsv): container, tag, file, then one line per block. --tiles-only reads it back.
fn save_parts_index(path: &Path, parts: &[ContainerParts]) -> Result<()> {
    let mut s = String::from("# vise-skate-gen world-cache parts index v1\n");
    for c in parts {
        if c.failed.is_some() {
            continue;
        }
        s.push_str(&format!("C\t{}\t{}\t{}\n", c.label, c.tag, c.file.display()));
        for b in &c.blocks {
            s.push_str(&format!("B\t{}\t{}\t{}\t{}\t{}\n", b.cell.0, b.cell.1, b.off, b.len, b.ntris));
        }
    }
    std::fs::write(path, s)?;
    Ok(())
}

fn load_parts_index(path: &Path) -> Result<Vec<ContainerParts>> {
    let text = std::fs::read_to_string(path).with_context(|| format!("reading {} (run without --tiles-only first)", path.display()))?;
    let mut out: Vec<ContainerParts> = Vec::new();
    for line in text.lines() {
        let f: Vec<&str> = line.split('\t').collect();
        match f[0] {
            "C" => out.push(ContainerParts { label: f[1].into(), tag: f[2].into(), file: f[3].into(), blocks: Vec::new(), stats: GeomStats::default(), failed: None }),
            "B" => out.last_mut().context("parts index: block before container")?.blocks.push(Block {
                cell: (f[1].parse()?, f[2].parse()?),
                off: f[3].parse()?,
                len: f[4].parse()?,
                ntris: f[5].parse()?,
            }),
            _ => {}
        }
    }
    Ok(out)
}

// =====================================================================================================================
// stage props
// =====================================================================================================================
type BBox = ([f64; 3], [f64; 3]);

/// {key: local bbox or None} of every archetype placed by the map (prop_bbox_container of each props container).
fn props_bboxes(game: &Game, archives: &HashMap<String, &Archive>, opts: &Opts, log: &Log) -> Result<HashMap<String, Option<BBox>>> {
    if !opts.placements.is_file() || !opts.prop_names.is_file() {
        log.line(&format!(
            "props: {} or {} missing (run the prop placement index first): prop footprints left out",
            opts.placements.display(),
            opts.prop_names.display()
        ));
        return Ok(HashMap::new());
    }
    let con = rusqlite::Connection::open_with_flags(&opts.placements, rusqlite::OpenFlags::SQLITE_OPEN_READ_ONLY)?;
    let mut keys: Vec<String> = Vec::new();
    {
        let mut q = con.prepare("SELECT DISTINCT n64 FROM p")?;
        let rows = q.query_map([], |r| r.get::<_, String>(0))?;
        for r in rows {
            keys.push(r?);
        }
    }
    let mut names: HashMap<String, String> = HashMap::new();
    for line in std::fs::read_to_string(&opts.prop_names)?.lines() {
        if let Some((k, p)) = line.split_once('\t') {
            names.insert(k.to_uppercase().replace("0X", "0x"), p.to_string());
        }
    }
    let mut by_rpf: Vec<(String, Vec<(String, String)>)> = Vec::new();
    let mut rpf_ix: HashMap<String, usize> = HashMap::new();
    let mut missing = 0;
    for k in &keys {
        let Some(p) = names.get(k) else {
            missing += 1;
            continue;
        };
        let (rpf, f) = p.rsplit_once('/').unwrap_or(("", p));
        let i = *rpf_ix.entry(rpf.to_string()).or_insert_with(|| {
            by_rpf.push((rpf.to_string(), Vec::new()));
            by_rpf.len() - 1
        });
        by_rpf[i].1.push((k.clone(), f.to_string()));
    }
    log.line(&format!("props: {} placed archetypes in {} containers ({} without a name)", keys.len(), by_rpf.len(), missing));
    let res: Vec<Vec<(String, Option<BBox>)>> = by_rpf
        .par_iter()
        .map(|(rpf, list)| {
            let mut out: Vec<(String, Option<BBox>)> = Vec::new();
            // by lower-case file name -> key (the last key of a repeated name wins, as Python's dict)
            let mut by_name: HashMap<String, String> = HashMap::new();
            for (k, nm) in list {
                by_name.insert(nm.to_lowercase(), k.clone());
            }
            let mut found: HashMap<String, Option<BBox>> = HashMap::new();
            if let Some(a) = archives.get(rpf) {
                for e in &a.entries {
                    let shown = game.name(e);
                    let fname = shown.rsplit('/').next().unwrap_or(&shown).to_lowercase();
                    let Some(k) = by_name.get(&fname) else { continue };
                    let bb = a.read(&game.exe, e).ok().and_then(|b| match zbn::find_embedded(&b, b.len()) {
                        Ok(roots) if !roots.is_empty() => {
                            let o = roots[0];
                            match (zbn::vec3_at(&b, o + 0x30), zbn::vec3_at(&b, o + 0x20)) {
                                (Ok(mn), Ok(mx)) => Some((mn, mx)),
                                _ => None,
                            }
                        }
                        _ => None,
                    });
                    found.insert(k.clone(), bb);
                }
            }
            for (k, _) in list {
                out.push((k.clone(), found.get(k).copied().flatten()));
            }
            out
        })
        .collect();
    let mut m = HashMap::new();
    for v in res {
        for (k, b) in v {
            m.insert(k, b);
        }
    }
    let n_b = m.values().filter(|v| v.is_some()).count();
    log.line(&format!("props: {} archetypes with an embedded bound, {} without", n_b, m.len() - n_b));
    if let Some(p) = &opts.compare_props {
        // the Python generator's props_bbox.json: {key: [mn, mx] or null}
        let j: serde_json::Value = serde_json::from_str(&std::fs::read_to_string(p)?)?;
        let obj = j.as_object().context("props_bbox.json: an object")?;
        let (mut same, mut differ, mut only_py, mut only_rs) = (0, 0, 0, 0);
        let mut ex = Vec::new();
        for (k, v) in obj {
            let py: Option<BBox> = v.as_array().map(|a| {
                let f = |x: &serde_json::Value, i: usize| x.as_array().unwrap()[i].as_f64().unwrap();
                ([f(&a[0], 0), f(&a[0], 1), f(&a[0], 2)], [f(&a[1], 0), f(&a[1], 1), f(&a[1], 2)])
            });
            match m.get(k) {
                None => only_py += 1,
                Some(rs) if *rs == py => same += 1,
                Some(rs) => {
                    differ += 1;
                    if ex.len() < 10 {
                        ex.push(format!("{k}: python {py:?}, rust {rs:?}"));
                    }
                }
            }
        }
        for k in m.keys() {
            if !obj.contains_key(k) {
                only_rs += 1;
            }
        }
        log.line(&format!("compare-props: {same} archetype bboxes identical to {}, {differ} differ, {only_py} only in Python, {only_rs} only here", p.display()));
        for e in ex {
            log.line(&format!("  {e}"));
        }
    }
    Ok(m)
}

/// {(cx, cy): 512-byte mask} of 1 m squares under placed props with an embedded bound.
fn prop_masks(bboxes: &HashMap<String, Option<BBox>>, opts: &Opts) -> Result<(HashMap<(i64, i64), Vec<u8>>, u64)> {
    let mut masks: HashMap<(i64, i64), Vec<u8>> = HashMap::new();
    if bboxes.is_empty() || !opts.placements.is_file() {
        return Ok((masks, 0));
    }
    let con = rusqlite::Connection::open_with_flags(&opts.placements, rusqlite::OpenFlags::SQLITE_OPEN_READ_ONLY)?;
    let mut sql = String::from("SELECT n64, x, y, z, qx, qy, qz, qw, sxy, sz FROM p");
    let mut args: Vec<i64> = Vec::new();
    if let Some(r) = opts.region {
        sql.push_str(" WHERE cx BETWEEN ? AND ? AND cy BETWEEN ? AND ?");
        args = vec![r[0] - 1, r[2] + 1, r[1] - 1, r[3] + 1];
    }
    let mut q = con.prepare(&sql)?;
    let mut rows = q.query(rusqlite::params_from_iter(args.iter()))?;
    let mut n = 0u64;
    while let Some(row) = rows.next()? {
        let k: String = row.get(0)?;
        let Some(Some((mn, mx))) = bboxes.get(&k) else { continue };
        let g = |i: usize| -> rusqlite::Result<f64> { row.get::<_, f64>(i) };
        let (x, y, z, qx, qy, qz, qw, sxy, sz) = (g(1)?, g(2)?, g(3)?, g(4)?, g(5)?, g(6)?, g(7)?, g(8)?, g(9)?);
        if crate::pymath::py_max(mx[0] - mn[0], mx[1] - mn[1]) > 40.0 {
            continue;
        }
        let m = Some(zbn::quat_matrix([-qx, -qy, -qz, qw], [x, y, z], [sxy, sxy, sz]));
        let mut pts = Vec::with_capacity(8);
        for cx_ in [mn[0], mx[0]] {
            for cy_ in [mn[1], mx[1]] {
                for cz_ in [mn[2], mx[2]] {
                    pts.push(zbn::xf(&m, [cx_, cy_, cz_]));
                }
            }
        }
        let pmin = |k: usize| pts.iter().map(|p| p[k]).fold(f64::INFINITY, |a, b| if b < a { b } else { a });
        let pmax = |k: usize| pts.iter().map(|p| p[k]).fold(f64::NEG_INFINITY, |a, b| if b > a { b } else { a });
        let (x0, x1, y0, y1) = (pmin(0) - PROP_PAD, pmax(0) + PROP_PAD, pmin(1) - PROP_PAD, pmax(1) + PROP_PAD);
        n += 1;
        for gx in (x0.floor() as i64)..=(x1.floor() as i64) {
            for gy in (y0.floor() as i64)..=(y1.floor() as i64) {
                let (cx, cy) = (gx.div_euclid(64), gy.div_euclid(64));
                let (ix, iy) = (gx - cx * 64, gy - cy * 64);
                let mk = masks.entry((cx, cy)).or_insert_with(|| vec![0u8; 512]);
                mk[((iy * 64 + ix) >> 3) as usize] |= 1 << (ix & 7);
            }
        }
    }
    Ok((masks, n))
}

// =====================================================================================================================
// stage tiles
// =====================================================================================================================
#[derive(Default, Clone)]
#[allow(dead_code)]
pub struct TileStats {
    pub cell: (i64, i64),
    pub parts: u64,
    pub tris_in: u64,
    pub degenerate: u64,
    pub repeats: u64,
    pub clean: u64,
    pub underwater: u64,
    pub tris: u64,
    pub verts: u64,
    pub bytes: u64,
    pub raw: u64,
    pub zmin: i64,
    pub zmax: i64,
    pub props: u64,
    pub mats: u64,
}

fn simplify_cell(tt: &[ITri], mm_: &[u64]) -> (Vec<ITri>, Vec<u64>) {
    let mut order: Vec<u64> = Vec::new();
    let mut groups: HashMap<u64, Vec<[V3; 3]>> = HashMap::new();
    for (t, &m) in tt.iter().zip(mm_) {
        let g = groups.entry(m).or_insert_with(|| {
            order.push(m);
            Vec::new()
        });
        let f = |i: usize| t[i] as f64 / 1000.0;
        g.push([[f(0), f(1), f(2)], [f(3), f(4), f(5)], [f(6), f(7), f(8)]]);
    }
    let (mut out_t, mut out_m) = (Vec::with_capacity(tt.len()), Vec::with_capacity(tt.len()));
    for m in order {
        let lst = &groups[&m];
        let res = crate::simplify::simplify(lst);
        for [a, b, c] in res {
            let (a, b, c) = (mm(a).unwrap(), mm(b).unwrap(), mm(c).unwrap());
            out_t.push([a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1], c[2]]);
            out_m.push(m);
        }
    }
    (out_t, out_m)
}

fn build_tile(cell: (i64, i64), blocks: &[(&ContainerParts, &Block)], out_dir: &Path, mask: Option<&Vec<u8>>, opts: &Opts) -> Result<TileStats> {
    let (cx, cy) = cell;
    let mut tris: Vec<ITri> = Vec::new();
    let mut mids: Vec<u64> = Vec::new();
    for (cp, b) in blocks {
        let mut z = vec![0u8; b.len as usize];
        {
            use std::os::windows::fs::FileExt;
            let f = std::fs::File::open(&cp.file).with_context(|| format!("opening {}", cp.file.display()))?;
            f.seek_read(&mut z, b.off)?;
        }
        let raw = unzlib(&z)?;
        let n = u32::from_le_bytes(raw[0..4].try_into().unwrap()) as usize;
        for i in 0..n {
            let mut t = [0i64; 9];
            for k in 0..9 {
                let o = 8 + 4 * (9 * i + k);
                t[k] = i32::from_le_bytes(raw[o..o + 4].try_into().unwrap()) as i64;
            }
            tris.push(t);
            let o = 8 + 36 * n + 8 * i;
            mids.push(u64::from_le_bytes(raw[o..o + 8].try_into().unwrap()));
        }
    }
    let n_in = tris.len() as u64;
    let mut seen: HashSet<[i64; 9]> = HashSet::with_capacity(tris.len());
    let (mut tt, mut mm_) = (Vec::with_capacity(tris.len()), Vec::with_capacity(tris.len()));
    let (mut degen, mut rep) = (0u64, 0u64);
    for (t, &m) in tris.iter().zip(&mids) {
        let v = [[t[0], t[1], t[2]], [t[3], t[4], t[5]], [t[6], t[7], t[8]]];
        if v[0] == v[1] || v[1] == v[2] || v[0] == v[2] {
            degen += 1;
            continue;
        }
        let (ax, ay, az) = ((t[3] - t[0]) as i128, (t[4] - t[1]) as i128, (t[5] - t[2]) as i128);
        let (bx, by, bz) = ((t[6] - t[0]) as i128, (t[7] - t[1]) as i128, (t[8] - t[2]) as i128);
        let n = (ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx);
        if n.0 * n.0 + n.1 * n.1 + n.2 * n.2 < 4 {
            degen += 1;
            continue;
        }
        let mut k = 0;
        for i in 1..3 {
            if v[i] < v[k] {
                k = i;
            }
        }
        let (p, q, r) = (v[k], v[(k + 1) % 3], v[(k + 2) % 3]);
        let key = [p[0], p[1], p[2], q[0], q[1], q[2], r[0], r[1], r[2]];
        if !seen.insert(key) {
            rep += 1;
            continue;
        }
        tt.push(*t);
        mm_.push(m);
    }
    drop(seen);
    drop(tris);
    drop(mids);
    let n_clean = tt.len() as u64;
    let mut under = 0;
    if let Some(zc) = opts.zcut {
        let zc = py_round(zc * 1000.0).unwrap();
        let (mut t2, mut m2) = (Vec::with_capacity(tt.len()), Vec::with_capacity(tt.len()));
        for (t, m) in tt.into_iter().zip(mm_) {
            if t[2].max(t[5]).max(t[8]) >= zc {
                t2.push(t);
                m2.push(m);
            }
        }
        under = n_clean - t2.len() as u64;
        tt = t2;
        mm_ = m2;
    }
    if opts.simplify && !tt.is_empty() {
        let (a, b) = simplify_cell(&tt, &mm_);
        tt = a;
        mm_ = b;
    }
    // encode
    let (ox, oy) = (cx * CELL_MM, cy * CELL_MM);
    let mut vid: HashMap<[i64; 3], u32> = HashMap::with_capacity(tt.len());
    let mut verts: Vec<[i64; 3]> = Vec::with_capacity(tt.len());
    let mut idx: Vec<u32> = Vec::with_capacity(tt.len() * 3);
    for t in &tt {
        for k in 0..3 {
            let p = [(t[3 * k] - ox).max(0).min(CELL_MM), (t[3 * k + 1] - oy).max(0).min(CELL_MM), t[3 * k + 2]];
            let i = *vid.entry(p).or_insert_with(|| {
                verts.push(p);
                (verts.len() - 1) as u32
            });
            idx.push(i);
        }
    }
    let mut mat_order: Vec<u64> = Vec::new();
    let mut mat_count: HashMap<u64, u64> = HashMap::new();
    for &m in &mm_ {
        let c = mat_count.entry(m).or_insert_with(|| {
            mat_order.push(m);
            0
        });
        *c += 1;
    }
    let mut ranked: Vec<(u64, u64)> = mat_order.iter().map(|m| (*m, mat_count[m])).collect();
    ranked.sort_by(|a, b| b.1.cmp(&a.1)); // stable: ties keep first-seen order
    let mat_list: Vec<u64> = ranked.iter().take(255).map(|x| x.0).collect();
    let mat_ix: HashMap<u64, u8> = mat_list.iter().enumerate().map(|(i, m)| (*m, i as u8)).collect();
    let zmin = verts.iter().map(|p| p[2]).min().unwrap_or(0);
    let zmax = verts.iter().map(|p| p[2]).max().unwrap_or(0);
    let props: u64 = mask.map_or(0, |m| m.iter().map(|x| x.count_ones() as u64).sum());
    let nv = verts.len();
    let mut payload: Vec<u8> = Vec::with_capacity(8 * mat_list.len() + 8 * nv + 6 * tt.len() + tt.len() + 512);
    for m in &mat_list {
        payload.extend_from_slice(&m.to_le_bytes());
    }
    let (mut lx, mut ly, mut lz) = (0i64, 0i64, 0i64);
    let (mut dx, mut dy, mut dz) = (Vec::with_capacity(2 * nv), Vec::with_capacity(2 * nv), Vec::with_capacity(4 * nv));
    for p in &verts {
        dx.extend_from_slice(&(((p[0] - lx) & 0xFFFF) as u16).to_le_bytes());
        dy.extend_from_slice(&(((p[1] - ly) & 0xFFFF) as u16).to_le_bytes());
        dz.extend_from_slice(&((p[2] - lz) as i32).to_le_bytes());
        lx = p[0];
        ly = p[1];
        lz = p[2];
    }
    payload.extend_from_slice(&dx);
    payload.extend_from_slice(&dy);
    payload.extend_from_slice(&dz);
    let mut codes: Vec<u32> = Vec::with_capacity(idx.len());
    let mut hw = 0u32;
    for &i in &idx {
        if i == hw {
            codes.push(0);
            hw += 1;
        } else {
            codes.push(hw - i);
        }
    }
    let wide = codes.iter().copied().max().unwrap_or(0) > 0xFFFF;
    for &c in &codes {
        if wide {
            payload.extend_from_slice(&c.to_le_bytes());
        } else {
            payload.extend_from_slice(&(c as u16).to_le_bytes());
        }
    }
    for m in &mm_ {
        payload.push(*mat_ix.get(m).unwrap_or(&255));
    }
    match mask {
        Some(m) => payload.extend_from_slice(m),
        None => payload.extend_from_slice(&[0u8; 512]),
    }
    let mut algo = opts.compress;
    let mut stored = if algo != 0 { compress::compress(&payload, algo)? } else { payload.clone() };
    if stored.len() >= payload.len() {
        algo = 0;
        stored = payload.clone();
    }
    let mut hdr = Vec::with_capacity(64);
    hdr.extend_from_slice(b"SKWC");
    for v in [1u32, crate::IMAGE_SIZE, crate::TIMESTAMP] {
        hdr.extend_from_slice(&v.to_le_bytes());
    }
    hdr.extend_from_slice(&(cx as i32).to_le_bytes());
    hdr.extend_from_slice(&(cy as i32).to_le_bytes());
    for v in [nv as u32, tt.len() as u32, mat_list.len() as u32, if wide { 1 } else { 0 }] {
        hdr.extend_from_slice(&v.to_le_bytes());
    }
    hdr.extend_from_slice(&(zmin as i32).to_le_bytes());
    hdr.extend_from_slice(&(zmax as i32).to_le_bytes());
    for v in [props as u32, algo, payload.len() as u32, stored.len() as u32] {
        hdr.extend_from_slice(&v.to_le_bytes());
    }
    debug_assert_eq!(hdr.len(), 64);
    let bytes = (hdr.len() + stored.len()) as u64;
    if !tt.is_empty() {
        let path = out_dir.join("tiles").join(format!("{cx}_{cy}.skwc"));
        let tmp = path.with_extension("skwc.tmp");
        {
            let mut f = std::fs::File::create(&tmp)?;
            f.write_all(&hdr)?;
            f.write_all(&stored)?;
        }
        std::fs::rename(&tmp, &path)?;
    }
    Ok(TileStats {
        cell,
        parts: blocks.len() as u64,
        tris_in: n_in,
        degenerate: degen,
        repeats: rep,
        clean: n_clean,
        underwater: under,
        tris: tt.len() as u64,
        verts: nv as u64,
        bytes: if tt.is_empty() { 0 } else { bytes },
        raw: payload.len() as u64 + 64,
        zmin,
        zmax,
        props,
        mats: mat_order.len() as u64,
    })
}

// =====================================================================================================================
// main
// =====================================================================================================================
pub fn run(game: Option<&Game>, opts: &Opts, log: &Log, prog: &Progress) -> Result<()> {
    let t0 = std::time::Instant::now();
    std::fs::create_dir_all(opts.out.join("tiles"))?;
    let parts_dir = opts.work.join("worldcache-parts");
    std::fs::create_dir_all(&parts_dir)?;
    let index_path = parts_dir.join("parts.tsv");
    let regs = Regs {
        block: regex::Regex::new(r"^[a-z]+[0-9]*(?:_[a-z]+[0-9]*)?_[0-9]+[a-z]?_[0-9]+\.zbn$").unwrap(),
        terrain: regex::Regex::new(r"^[ns][0-9]+_[ew][0-9]+_(?:[0-9]+|placement_instances_[0-9]+)\.zbn$").unwrap(),
        hash: regex::Regex::new(r"^[0-9a-f]{16}\.zbn$").unwrap(),
    };
    let cont_skip = regex::Regex::new(r"low_poly_collisions|/water/|_water").unwrap();
    let mut archives_store: Vec<Archive> = Vec::new();
    let mut geom_total = GeomStats::default();
    let parts: Vec<ContainerParts>;
    let need_archives = !opts.tiles_only || opts.props;
    if need_archives {
        let game = game.context("the game folder is needed (--game)")?;
        prog.report(0.0, "opening the archives");
        let ta = std::time::Instant::now();
        archives_store = game.archives(&[])?;
        log.line(&format!("archives: {} opened in {:.1} s", archives_store.len(), ta.elapsed().as_secs_f64()));
    }
    if !opts.tiles_only {
        let game = game.unwrap();
        let mut n_zbn = 0usize;
        let mut conts: Vec<&Archive> = Vec::new();
        let mut skipped: Vec<&str> = Vec::new();
        let mut n_conts = 0usize;
        for a in &archives_store {
            let k = a.entries.iter().filter(|e| game.name(e).ends_with(".zbn")).count();
            if k == 0 {
                continue;
            }
            n_zbn += k;
            n_conts += 1;
            if !a.label.contains("/map/") {
                continue;
            }
            if cont_skip.is_match(&a.label) {
                skipped.push(&a.label);
                continue;
            }
            if !opts.only.is_empty() && !opts.only.iter().any(|s| a.label.contains(s.as_str())) {
                continue;
            }
            conts.push(a);
        }
        conts.sort_by(|a, b| a.label.cmp(&b.label));
        skipped.sort();
        log.line(&format!(
            "vise-skate-gen world-cache: {} .zbn in {} containers; {} map containers to decode, {} left out ({}){}",
            n_zbn,
            n_conts,
            conts.len(),
            skipped.len(),
            skipped.iter().take(6).map(|s| s.rsplit('/').next().unwrap_or(s)).collect::<Vec<_>>().join(", ") + if skipped.len() > 6 { " ..." } else { "" },
            opts.region.map_or(String::new(), |r| format!("; cells {r:?}"))
        ));
        // big containers first (scheduling only; results are kept by container)
        let mut order: Vec<usize> = (0..conts.len()).collect();
        order.sort_by_key(|&i| std::cmp::Reverse(conts[i].len));
        let done = AtomicUsize::new(0);
        let cmp = CompareStats::default();
        let tg = std::time::Instant::now();
        let mut res: Vec<(usize, ContainerParts)> = order
            .par_iter()
            .map(|&i| {
                let cp = do_container(game, conts[i], opts.region, &parts_dir, &regs, opts.compare_parts.as_deref(), &cmp);
                let d = done.fetch_add(1, Ordering::Relaxed) + 1;
                prog.report_n(d, conts.len(), 0.0, 55.0, &format!("geometry: containers {d} / {}", conts.len()));
                (i, cp)
            })
            .collect();
        res.sort_by_key(|x| x.0);
        parts = res.into_iter().map(|x| x.1).collect();
        for c in &parts {
            if let Some(why) = &c.failed {
                log.line(&format!("  container {} FAILED: {why}", c.label));
            } else {
                geom_total.merge(&c.stats);
            }
        }
        let cells: HashSet<(i64, i64)> = parts.iter().filter(|c| c.failed.is_none()).flat_map(|c| c.blocks.iter().map(|b| b.cell)).collect();
        log.line(&format!(
            "geom: {} containers, {} files ({} base, {} errors, {} repeated names), {} triangles read ({} boxes, {} tubes, {} spheres, {} bad index), {} out ({} split), {} cells, {:.1} s",
            parts.len(),
            geom_total.files,
            geom_total.base_files,
            geom_total.errors,
            geom_total.dup_names,
            geom_total.tris,
            geom_total.boxes,
            geom_total.tubes,
            geom_total.spheres,
            geom_total.bad_index,
            geom_total.out_tris,
            geom_total.split,
            cells.len(),
            tg.elapsed().as_secs_f64()
        ));
        let mut top: Vec<(&String, &u64)> = geom_total.dropped_by_flags.iter().collect();
        top.sort_by(|a, b| b.1.cmp(a.1));
        log.line(&format!(
            "geom: polygons dropped by child flags (type/include): {}",
            top.iter().take(12).map(|(k, v)| format!("{k} {v}")).collect::<Vec<_>>().join(", ")
        ));
        if opts.compare_parts.is_some() {
            log.line(&format!(
                "compare-parts: {} blocks byte-identical to the Python parts, {} differ, {} missing on the Python side",
                cmp.same.load(Ordering::Relaxed),
                cmp.differ.load(Ordering::Relaxed),
                cmp.missing.load(Ordering::Relaxed)
            ));
            for e in cmp.examples.lock().unwrap().iter() {
                log.line(&format!("  {e}"));
            }
        }
        save_parts_index(&index_path, &parts)?;
    } else if let Some(pp) = &opts.python_parts {
        // verification: tiles from the Python generator's parts (parts/<cell>/<tag>.bin, one zlib block each)
        let mut v = Vec::new();
        for d in std::fs::read_dir(pp)? {
            let d = d?.path();
            let Some(name) = d.file_name().map(|n| n.to_string_lossy().into_owned()) else { continue };
            let Some((x, y)) = name.rsplit_once('_') else { continue };
            let (Ok(x), Ok(y)) = (x.parse::<i64>(), y.parse::<i64>()) else { continue };
            if let Some(cs) = &opts.cells {
                if !cs.contains(&(x, y)) {
                    continue;
                }
            }
            for f in std::fs::read_dir(&d)? {
                let f = f?.path();
                let tag = f.file_stem().unwrap().to_string_lossy().into_owned();
                let len = std::fs::metadata(&f)?.len() as u32;
                v.push(ContainerParts {
                    label: tag.clone(),
                    tag,
                    file: f,
                    blocks: vec![Block { cell: (x, y), off: 0, len, ntris: len }],
                    stats: GeomStats::default(),
                    failed: None,
                });
            }
        }
        log.line(&format!("python-parts: {} blocks from {}", v.len(), pp.display()));
        parts = v;
    } else {
        parts = load_parts_index(&index_path)?;
        log.line(&format!("tiles-only: {} containers' parts from {}", parts.len(), index_path.display()));
    }
    // ---- props
    let (masks, nprops) = if opts.props {
        let game = game.unwrap();
        let by_label: HashMap<String, &Archive> = archives_store.iter().map(|a| (a.label.clone(), a)).collect();
        let tp = std::time::Instant::now();
        prog.report(55.0, "props: placed prop footprints");
        let bb = props_bboxes(game, &by_label, opts, log)?;
        let (m, n) = prop_masks(&bb, opts)?;
        log.line(&format!("props: {n} placements with a bound footprint, masks in {} cells ({:.1} s)", m.len(), tp.elapsed().as_secs_f64()));
        (m, n)
    } else {
        (HashMap::new(), 0)
    };
    drop(archives_store);
    // ---- tiles
    let mut by_cell: BTreeMap<(i64, i64), Vec<(&ContainerParts, &Block)>> = BTreeMap::new();
    for c in parts.iter().filter(|c| c.failed.is_none()) {
        for b in &c.blocks {
            if let Some(r) = opts.region {
                if !(r[0] <= b.cell.0 && b.cell.0 <= r[2] && r[1] <= b.cell.1 && b.cell.1 <= r[3]) {
                    continue;
                }
            }
            if let Some(cs) = &opts.cells {
                if !cs.contains(&b.cell) {
                    continue;
                }
            }
            by_cell.entry(b.cell).or_default().push((c, b));
        }
    }
    // blocks in the Python order: parts/<cell>/<tag>.bin sorted by file name
    for v in by_cell.values_mut() {
        v.sort_by(|a, b| format!("{}.bin", a.0.tag).cmp(&format!("{}.bin", b.0.tag)));
    }
    let cl: Vec<((i64, i64), u64)> = by_cell.iter().map(|(k, v)| (*k, v.iter().map(|x| x.1.ntris as u64).sum())).collect();
    log.line(&format!(
        "tiles: {} cells, {} threads, simplify {}, compression {}",
        cl.len(),
        rayon::current_num_threads(),
        if opts.simplify { "on" } else { "off" },
        match opts.compress {
            0 => "none",
            4 => "xpress",
            _ => "lzms",
        }
    ));
    let mut sched: Vec<usize> = (0..cl.len()).collect();
    sched.sort_by_key(|&i| std::cmp::Reverse(cl[i].1)); // largest first
    let done = AtomicUsize::new(0);
    let tt0 = std::time::Instant::now();
    let results: Vec<Result<TileStats>> = sched
        .par_iter()
        .map(|&i| {
            let cell = cl[i].0;
            let r = build_tile(cell, &by_cell[&cell], &opts.out, masks.get(&cell), opts).with_context(|| format!("tile {}_{}", cell.0, cell.1));
            let d = done.fetch_add(1, Ordering::Relaxed) + 1;
            prog.report_n(d, cl.len(), 62.0, 100.0, &format!("tiles: {d} / {}", cl.len()));
            r
        })
        .collect();
    let mut res: Vec<TileStats> = Vec::with_capacity(results.len());
    for r in results {
        res.push(r?);
    }
    res.sort_by_key(|d| d.cell);
    let mut s = String::from("# cx\tcy\ttris\tverts\tbytes\tzmin_mm\tzmax_mm\tprop_squares\tparts\ttris_in\trepeats\n");
    for d in res.iter().filter(|d| d.tris > 0) {
        s.push_str(&format!(
            "{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n",
            d.cell.0, d.cell.1, d.tris, d.verts, d.bytes, d.zmin, d.zmax, d.props, d.parts, d.tris_in, d.repeats
        ));
    }
    std::fs::write(opts.out.join("index.tsv"), s)?;
    let sum = |f: fn(&TileStats) -> u64| res.iter().map(f).sum::<u64>();
    let mut tr: Vec<u64> = res.iter().filter(|d| d.tris > 0).map(|d| d.tris).collect();
    tr.sort();
    if tr.is_empty() {
        tr.push(0);
    }
    let tiles = res.iter().filter(|d| d.tris > 0).count();
    let summary = serde_json::json!({
        "generator": "vise-skate-gen world-cache",
        "tiles": tiles, "empty_tiles": res.len() - tiles,
        "underwater": sum(|d| d.underwater), "raw": sum(|d| d.raw), "tris_in": sum(|d| d.tris_in),
        "degenerate": sum(|d| d.degenerate), "repeats": sum(|d| d.repeats), "clean": sum(|d| d.clean),
        "tris": sum(|d| d.tris), "verts": sum(|d| d.verts), "bytes": sum(|d| d.bytes), "props": nprops,
        "tris_per_tile_median": tr[tr.len() / 2], "tris_per_tile_p95": tr[(tr.len() as f64 * 0.95) as usize],
        "tris_per_tile_max": tr[tr.len() - 1],
        "geom": { "files": geom_total.files, "base_files": geom_total.base_files, "errors": geom_total.errors,
                  "tris": geom_total.tris, "out_tris": geom_total.out_tris, "split": geom_total.split },
        "secs": (t0.elapsed().as_secs_f64() * 10.0).round() / 10.0,
        "region": opts.region, "only": opts.only.join(","), "simplify": opts.simplify,
        "compress": match opts.compress { 0 => "none", 4 => "xpress", _ => "lzms" }, "zcut": opts.zcut,
    });
    std::fs::write(opts.out.join("summary.json"), serde_json::to_string_pretty(&summary)?)?;
    log.line(&format!(
        "tiles: {} tiles (+{} left empty), {} triangles in, {} degenerate, {} repeats, {} clean, {} under z -> {} triangles, {} verts, {:.1} MB on disk ({:.1} MB raw); per tile median {}, p95 {}, max {}; tiles {:.1} s, total {:.1} s",
        tiles,
        res.len() - tiles,
        sum(|d| d.tris_in),
        sum(|d| d.degenerate),
        sum(|d| d.repeats),
        sum(|d| d.clean),
        sum(|d| d.underwater),
        sum(|d| d.tris),
        sum(|d| d.verts),
        sum(|d| d.bytes) as f64 / 1e6,
        sum(|d| d.raw) as f64 / 1e6,
        tr[tr.len() / 2],
        tr[(tr.len() as f64 * 0.95) as usize],
        tr[tr.len() - 1],
        tt0.elapsed().as_secs_f64(),
        t0.elapsed().as_secs_f64()
    ));
    if !opts.keep_parts && !opts.tiles_only {
        for c in &parts {
            let _ = std::fs::remove_file(&c.file);
        }
        let _ = std::fs::remove_file(&index_path);
    }
    let _ = std::fs::copy(log.path(), opts.out.join("gen.log"));
    prog.report(100.0, "world cache done");
    Ok(())
}

// =====================================================================================================================
// compare-tiles: two tile folders, payloads decompressed
// =====================================================================================================================
pub fn compare_tiles(a: &Path, b: &Path, log: &Log) -> Result<bool> {
    let list = |d: &Path| -> Result<BTreeMap<String, PathBuf>> {
        let mut m = BTreeMap::new();
        for e in std::fs::read_dir(d.join("tiles")).with_context(|| format!("reading {}", d.join("tiles").display()))? {
            let p = e?.path();
            if p.extension().is_some_and(|x| x == "skwc") {
                m.insert(p.file_name().unwrap().to_string_lossy().into_owned(), p);
            }
        }
        Ok(m)
    };
    let (la, lb) = (list(a)?, list(b)?);
    let only_a: Vec<&String> = la.keys().filter(|k| !lb.contains_key(*k)).collect();
    let only_b: Vec<&String> = lb.keys().filter(|k| !la.contains_key(*k)).collect();
    let common: Vec<(&String, &PathBuf, &PathBuf)> = la.iter().filter_map(|(k, p)| lb.get(k).map(|q| (k, p, q))).collect();
    let same_payload = AtomicUsize::new(0);
    let same_file = AtomicUsize::new(0);
    let bad: Mutex<Vec<String>> = Mutex::new(Vec::new());
    common.par_iter().for_each(|(k, p, q)| {
        let r = (|| -> Result<(bool, bool)> {
            let (x, y) = (std::fs::read(p)?, std::fs::read(q)?);
            let px = payload(&x)?;
            let py = payload(&y)?;
            // header without the compression / stored-size words (+0x34 .. +0x40 hold algo, raw, stored)
            let hdr_same = x[..0x34] == y[..0x34] && x[0x38..0x3C] == y[0x38..0x3C];
            Ok((hdr_same && px == py, x == y))
        })();
        match r {
            Ok((pl, fi)) => {
                if pl {
                    same_payload.fetch_add(1, Ordering::Relaxed);
                } else {
                    bad.lock().unwrap().push(k.to_string());
                }
                if fi {
                    same_file.fetch_add(1, Ordering::Relaxed);
                }
            }
            Err(e) => bad.lock().unwrap().push(format!("{k}: {e:#}")),
        }
    });
    let mut bad = bad.into_inner().unwrap();
    bad.sort();
    log.line(&format!(
        "compare-tiles: {} tiles in {}, {} in {}; {} in both: {} with identical header + decompressed payload, {} identical files; {} differ; {} only in the first, {} only in the second",
        la.len(),
        a.display(),
        lb.len(),
        b.display(),
        common.len(),
        same_payload.load(Ordering::Relaxed),
        same_file.load(Ordering::Relaxed),
        bad.len(),
        only_a.len(),
        only_b.len()
    ));
    for k in bad.iter().take(20) {
        log.line(&format!("  differs: {k}"));
    }
    for k in only_a.iter().take(10) {
        log.line(&format!("  only in the first: {k}"));
    }
    for k in only_b.iter().take(10) {
        log.line(&format!("  only in the second: {k}"));
    }
    Ok(bad.is_empty() && only_a.is_empty() && only_b.is_empty())
}

fn payload(b: &[u8]) -> Result<Vec<u8>> {
    if b.len() < 64 || &b[..4] != b"SKWC" {
        bail!("not a SKWC tile");
    }
    let w = |o: usize| u32::from_le_bytes(b[o..o + 4].try_into().unwrap());
    let (algo, raw, stored) = (w(0x34), w(0x38) as usize, w(0x3C) as usize);
    if stored != b.len() - 64 {
        bail!("stored size {stored} != {}", b.len() - 64);
    }
    if algo == 0 {
        Ok(b[64..].to_vec())
    } else {
        compress::decompress(&b[64..], algo, raw)
    }
}
