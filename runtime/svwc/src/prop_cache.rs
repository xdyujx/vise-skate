//! The prop model cache (`SVPM`): `PropModel`s by model hash in one little-endian file, looked up by binary search on
//! its index (spec 2026-12-13 prop physics revamp, decisions 14 and 15). Two files use it: the Setup bake
//! `props.svpm` (written only by the generator) and the runtime's own `props-runtime.svpm` (written only by the
//! runtime). Both are written whole, to a temp file that is then renamed over the old one.
//!
//! Two readers:
//! - `PropFile::open` reads the header and the index only and keeps the file open (shared for reading and deleting,
//!   not mapped, so a new bake can be renamed over it); `PropFile::fetch` reads, validates and decodes one model's
//!   blob with a positioned read. The runtime reads the 168 MB bake this way, on its IO thread.
//! - `read_cache` takes a whole file's bytes and validates every blob (the small runtime cache, tests).
//!
//! ```text
//! 4 bytes  magic "SVPM"
//! u32      format_version = 2
//! u32      generator_version
//! u32      count
//! repeat count (strictly ascending by model):
//!   u32 model, u64 offset (from the file start), u32 len, u32 triangles
//! per-model blobs
//! ```
//!
//! `triangles` is the model's `PropModel::triangle_count` (its mesh triangles and each primitive's probe triangles):
//! what the plugin's triangle budgets count before the model is read. Format 1 had no `triangles`. The header's first
//! 12 bytes are the same in every format (Setup reads `format_version` and `generator_version` from them).
//!
//! A blob:
//!
//! ```text
//! 4 × 3 f32  lo, hi, com, inertia_unit
//! 3 × 3 f32  principal_axes
//! u32        primitive count, u32 mesh triangle count
//! repeat primitive count:
//!   u8 kind (0 sphere, 1 capsule, 2 box), u8 material, 2 bytes zero
//!   sphere c, r (4 f32) | capsule a, b, r (7 f32) | box c, basis[3], half, r (16 f32)
//! repeat mesh triangle count:
//!   9 f32 v, u8 material, u8 zero, u16 flags, 3 f32 edge_cos
//! ```
//!
//! A blob is valid when it parses, fills its index range exactly, holds only finite floats and its model's triangle
//! count is its index entry's. `read_cache` rejects a file with an invalid blob whole; `PropFile::fetch` rejects that
//! one blob (`FetchError::BadBlob`). A header or index that does not parse rejects the file in both.

use std::collections::BTreeMap;
use std::fs::File;
use std::io::{self, Write};
use std::path::{Path, PathBuf};

use crate::bounds::V3;
use crate::prop_model::{MeshTri, Primitive, PropModel};

pub const MAGIC: [u8; 4] = *b"SVPM";
pub const FORMAT_VERSION: u32 = 2;
/// The exit code of a `vise-skate-gen prop-bake` that failed on its inputs or data (a wrong game build, a missing
/// archive, a bad names list, a bad argument): the same inputs fail the same way, so the runtime does not run it again
/// until they change. Every other failure (a crash, a kill, out of memory, a transient IO error) exits otherwise and is
/// run again at the next start. 65: EX_DATAERR.
pub const BAKE_INPUT_ERROR_EXIT: i32 = 65;
const HEADER: usize = 16;
const INDEX_ENTRY: usize = 20;
const PRIM_HEAD: usize = 4;
const SPHERE_FLOATS: usize = 4;
const MESH_TRI: usize = 36 + 4 + 12;

/// Why a cache file was rejected.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum CacheError {
    /// The file ends inside its header or index, or an index range lies outside the file.
    Truncated,
    BadMagic,
    /// A `format_version` this build does not read, with the file's `generator_version`.
    Version { format: u32, generator: u32 },
    /// The index is not strictly ascending by model.
    BadIndex,
    /// A model's blob is not valid (see the module doc).
    BadBlob(u32),
}

impl std::fmt::Display for CacheError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            CacheError::Truncated => write!(f, "truncated"),
            CacheError::BadMagic => write!(f, "not an SVPM file"),
            CacheError::Version { format, generator } => {
                write!(f, "format version {format}, translation {generator} (this build reads format {FORMAT_VERSION})")
            }
            CacheError::BadIndex => write!(f, "index not sorted by model"),
            CacheError::BadBlob(m) => write!(f, "model {m:08x}: bad record"),
        }
    }
}

impl std::error::Error for CacheError {}

/// One index entry: where a model's blob lies and how many triangles the model holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct IndexEntry {
    pub model: u32,
    pub offset: u64,
    pub len: u32,
    pub triangles: u32,
}

/// A file's header and index (validated: ascending by model, every range after the index and inside the file).
#[derive(Clone, Debug, Default)]
pub struct PropIndex {
    generator_version: u32,
    entries: Vec<IndexEntry>,
}

impl PropIndex {
    pub fn entry(&self, model: u32) -> Option<&IndexEntry> {
        self.entries.binary_search_by_key(&model, |e| e.model).ok().map(|i| &self.entries[i])
    }

    pub fn contains(&self, model: u32) -> bool {
        self.entry(model).is_some()
    }

    /// The model's triangle count (`PropModel::triangle_count`), if the file has it.
    pub fn triangles(&self, model: u32) -> Option<u32> {
        self.entry(model).map(|e| e.triangles)
    }

    /// Every model in the file, ascending.
    pub fn models(&self) -> impl Iterator<Item = u32> + '_ {
        self.entries.iter().map(|e| e.model)
    }

    pub fn len(&self) -> usize {
        self.entries.len()
    }

    pub fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }

    pub fn generator_version(&self) -> u32 {
        self.generator_version
    }

    /// The bytes the index holds in memory.
    pub fn resident_bytes(&self) -> usize {
        self.entries.capacity() * std::mem::size_of::<IndexEntry>()
    }
}

/// A parsed, fully validated cache file held in memory.
#[derive(Clone, Debug, Default)]
pub struct PropCache {
    bytes: Vec<u8>,
    index: PropIndex,
}

impl PropCache {
    /// The model's entry, if the cache has it.
    pub fn get(&self, model: u32) -> Option<PropModel> {
        let e = self.index.entry(model)?;
        decode_blob(&self.bytes[e.offset as usize..e.offset as usize + e.len as usize])
    }

    pub fn contains(&self, model: u32) -> bool {
        self.index.contains(model)
    }

    pub fn triangles(&self, model: u32) -> Option<u32> {
        self.index.triangles(model)
    }

    /// Every model in the cache, ascending.
    pub fn models(&self) -> impl Iterator<Item = u32> + '_ {
        self.index.models()
    }

    pub fn len(&self) -> usize {
        self.index.len()
    }

    pub fn is_empty(&self) -> bool {
        self.index.is_empty()
    }

    pub fn generator_version(&self) -> u32 {
        self.index.generator_version
    }
}

/// Why `PropFile::open` failed.
#[derive(Debug)]
pub enum OpenError {
    Io(io::Error),
    Cache(CacheError),
}

impl std::fmt::Display for OpenError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            OpenError::Io(e) => write!(f, "{e}"),
            OpenError::Cache(e) => write!(f, "{e}"),
        }
    }
}

/// Why `PropFile::fetch` gave no model.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum FetchError {
    /// The index has no such model.
    Missing,
    /// The read failed (the error's text).
    Io(String),
    /// The blob is not valid (see the module doc).
    BadBlob,
}

impl std::fmt::Display for FetchError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            FetchError::Missing => write!(f, "not in the index"),
            FetchError::Io(e) => write!(f, "read failed ({e})"),
            FetchError::BadBlob => write!(f, "bad record"),
        }
    }
}

/// A cache file read lazily: its index in memory, its blobs read one at a time (`fetch`). The file stays open, shared
/// for reading and deleting (Windows), so a new file can be renamed over it; the open handle keeps reading the old one.
#[derive(Debug, Default)]
pub struct PropFile {
    index: PropIndex,
    /// None: the empty file (`PropFile::default`).
    file: Option<File>,
}

impl PropFile {
    /// Opens `path` and reads its header and index (nothing else).
    pub fn open(path: &Path) -> Result<PropFile, OpenError> {
        let file = open_shared(path).map_err(OpenError::Io)?;
        let file_len = file.metadata().map_err(OpenError::Io)?.len();
        let mut head = [0u8; HEADER];
        let got = read_at(&file, &mut head, 0).map_err(OpenError::Io)?;
        let (_, generator, count) = parse_header(&head[..got]).map_err(OpenError::Cache)?;
        let index_len = (count as u64).checked_mul(INDEX_ENTRY as u64).filter(|&n| HEADER as u64 + n <= file_len).ok_or(OpenError::Cache(CacheError::Truncated))?;
        let mut raw = vec![0u8; index_len as usize];
        if read_at(&file, &mut raw, HEADER as u64).map_err(OpenError::Io)? != raw.len() {
            return Err(OpenError::Cache(CacheError::Truncated));
        }
        let entries = parse_index(&raw, count, file_len).map_err(OpenError::Cache)?;
        Ok(PropFile { index: PropIndex { generator_version: generator, entries }, file: Some(file) })
    }

    pub fn index(&self) -> &PropIndex {
        &self.index
    }

    /// One model: its blob read at its offset, validated and decoded.
    pub fn fetch(&self, model: u32) -> Result<PropModel, FetchError> {
        let e = *self.index.entry(model).ok_or(FetchError::Missing)?;
        let file = self.file.as_ref().ok_or(FetchError::Missing)?;
        let mut blob = vec![0u8; e.len as usize];
        match read_at(file, &mut blob, e.offset) {
            Ok(n) if n == blob.len() => {}
            Ok(n) => return Err(FetchError::Io(format!("{n} of {} bytes", blob.len()))),
            Err(err) => return Err(FetchError::Io(err.to_string())),
        }
        valid_blob(&blob, e.triangles).ok_or(FetchError::BadBlob)
    }

    /// The bytes this holds in memory: its index (a blob is read, decoded and handed over by `fetch`).
    pub fn resident_bytes(&self) -> usize {
        self.index.resident_bytes()
    }
}

/// `path` opened for reading, shared for reading and deleting (a writer is refused; a rename over it is allowed).
fn open_shared(path: &Path) -> io::Result<File> {
    let mut options = std::fs::OpenOptions::new();
    options.read(true);
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        const FILE_SHARE_READ: u32 = 0x1;
        const FILE_SHARE_DELETE: u32 = 0x4;
        options.share_mode(FILE_SHARE_READ | FILE_SHARE_DELETE);
    }
    options.open(path)
}

/// Reads up to `buf.len()` bytes at `offset` without moving a shared file position (several readers may share the
/// handle); fewer only at the end of the file.
fn read_at(file: &File, buf: &mut [u8], offset: u64) -> io::Result<usize> {
    let mut done = 0;
    while done < buf.len() {
        #[cfg(windows)]
        let n = std::os::windows::fs::FileExt::seek_read(file, &mut buf[done..], offset + done as u64);
        #[cfg(unix)]
        let n = std::os::unix::fs::FileExt::read_at(file, &mut buf[done..], offset + done as u64);
        match n {
            Ok(0) => break,
            Ok(n) => done += n,
            Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
            Err(e) => return Err(e),
        }
    }
    Ok(done)
}

/// Little-endian reads that stop at the end of the slice.
struct Cursor<'a> {
    bytes: &'a [u8],
    at: usize,
}

impl<'a> Cursor<'a> {
    fn take(&mut self, n: usize) -> Option<&'a [u8]> {
        let end = self.at.checked_add(n)?;
        let out = self.bytes.get(self.at..end)?;
        self.at = end;
        Some(out)
    }
    fn u8(&mut self) -> Option<u8> {
        Some(self.take(1)?[0])
    }
    fn u16(&mut self) -> Option<u16> {
        Some(u16::from_le_bytes(self.take(2)?.try_into().ok()?))
    }
    fn u32(&mut self) -> Option<u32> {
        Some(u32::from_le_bytes(self.take(4)?.try_into().ok()?))
    }
    fn u64(&mut self) -> Option<u64> {
        Some(u64::from_le_bytes(self.take(8)?.try_into().ok()?))
    }
    /// A finite f32 (None for NaN or infinity).
    fn f32(&mut self) -> Option<f32> {
        Some(f32::from_le_bytes(self.take(4)?.try_into().ok()?)).filter(|v| v.is_finite())
    }
    fn v3(&mut self) -> Option<V3> {
        Some([self.f32()?, self.f32()?, self.f32()?])
    }
    fn left(&self) -> usize {
        self.bytes.len() - self.at
    }
}

/// One blob, which must be consumed exactly.
fn decode_blob(bytes: &[u8]) -> Option<PropModel> {
    let mut c = Cursor { bytes, at: 0 };
    let (lo, hi, com, inertia_unit) = (c.v3()?, c.v3()?, c.v3()?, c.v3()?);
    let principal_axes = [c.v3()?, c.v3()?, c.v3()?];
    let (prim_count, mesh_count) = (c.u32()? as usize, c.u32()? as usize);
    // Each record takes at least this many bytes, so the counts are bounded by what is left.
    if prim_count > c.left() / (PRIM_HEAD + 4 * SPHERE_FLOATS) || mesh_count > c.left() / MESH_TRI {
        return None;
    }
    let mut prims = Vec::with_capacity(prim_count);
    for _ in 0..prim_count {
        let (kind, material) = (c.u8()?, c.u8()?);
        if c.u16()? != 0 {
            return None;
        }
        let p = match kind {
            0 => Primitive::Sphere { c: c.v3()?, r: c.f32()? },
            1 => Primitive::Capsule { a: c.v3()?, b: c.v3()?, r: c.f32()? },
            2 => Primitive::Box { c: c.v3()?, basis: [c.v3()?, c.v3()?, c.v3()?], half: c.v3()?, r: c.f32()? },
            _ => return None,
        };
        prims.push((p, material));
    }
    if mesh_count > c.left() / MESH_TRI {
        return None;
    }
    let mut mesh = Vec::with_capacity(mesh_count);
    for _ in 0..mesh_count {
        let v = [c.v3()?, c.v3()?, c.v3()?];
        let material = c.u8()?;
        if c.u8()? != 0 {
            return None;
        }
        let flags = c.u16()?;
        let edge_cos = c.v3()?;
        mesh.push(MeshTri { v, material, edge_cos, flags });
    }
    (c.left() == 0).then_some(PropModel { prims, mesh, lo, hi, com, inertia_unit, principal_axes })
}

/// A blob that decodes and whose model holds `triangles` triangles.
fn valid_blob(bytes: &[u8], triangles: u32) -> Option<PropModel> {
    decode_blob(bytes).filter(|m| u32::try_from(m.triangle_count()).is_ok_and(|n| n == triangles))
}

/// Parses and validates a whole cache file (every blob is decoded once here). The cache keeps `bytes` (no copy).
pub fn read_cache(bytes: Vec<u8>) -> Result<PropCache, CacheError> {
    let (_, generator_version, count) = parse_header(&bytes)?;
    let raw = bytes.get(HEADER..).ok_or(CacheError::Truncated)?;
    if count as usize > raw.len() / INDEX_ENTRY {
        return Err(CacheError::Truncated);
    }
    let entries = parse_index(&raw[..count as usize * INDEX_ENTRY], count, bytes.len() as u64)?;
    for e in &entries {
        if valid_blob(&bytes[e.offset as usize..e.offset as usize + e.len as usize], e.triangles).is_none() {
            return Err(CacheError::BadBlob(e.model));
        }
    }
    Ok(PropCache { bytes, index: PropIndex { generator_version, entries } })
}

/// The header's format version, generator version and model count; a format other than `FORMAT_VERSION` is
/// `CacheError::Version` (the generator version is read from the same place in every format).
fn parse_header(bytes: &[u8]) -> Result<(u32, u32, u32), CacheError> {
    let mut c = Cursor { bytes, at: 0 };
    let magic = c.take(4).ok_or(CacheError::Truncated)?;
    if magic != MAGIC {
        return Err(CacheError::BadMagic);
    }
    let (format, generator) = (c.u32(), c.u32());
    let (Some(format), Some(generator)) = (format, generator) else { return Err(CacheError::Truncated) };
    if format != FORMAT_VERSION {
        return Err(CacheError::Version { format, generator });
    }
    let count = c.u32().ok_or(CacheError::Truncated)?;
    Ok((format, generator, count))
}

/// `count` index entries from `raw` (the bytes after the header) of a file `file_len` bytes long: ascending by model,
/// every blob range after the index and inside the file.
fn parse_index(raw: &[u8], count: u32, file_len: u64) -> Result<Vec<IndexEntry>, CacheError> {
    let count = count as usize;
    if raw.len() < count.checked_mul(INDEX_ENTRY).ok_or(CacheError::Truncated)? {
        return Err(CacheError::Truncated);
    }
    let blobs_start = (HEADER + count * INDEX_ENTRY) as u64;
    let mut c = Cursor { bytes: raw, at: 0 };
    let mut entries: Vec<IndexEntry> = Vec::with_capacity(count);
    for _ in 0..count {
        let (model, offset, len, triangles) = (c.u32(), c.u64(), c.u32(), c.u32());
        let (Some(model), Some(offset), Some(len), Some(triangles)) = (model, offset, len, triangles) else { return Err(CacheError::Truncated) };
        if offset < blobs_start || offset.checked_add(len as u64).is_none_or(|end| end > file_len) || usize::try_from(offset + len as u64).is_err() {
            return Err(CacheError::Truncated);
        }
        if entries.last().is_some_and(|last| last.model >= model) {
            return Err(CacheError::BadIndex);
        }
        entries.push(IndexEntry { model, offset, len, triangles });
    }
    Ok(entries)
}

/// Whether a model can be stored (every value finite).
pub fn storable(model: &PropModel) -> bool {
    let fin = |v: &V3| v.iter().all(|x| x.is_finite());
    let prim = |p: &Primitive| match p {
        Primitive::Sphere { c, r } => fin(c) && r.is_finite(),
        Primitive::Capsule { a, b, r } => fin(a) && fin(b) && r.is_finite(),
        Primitive::Box { c, basis, half, r } => fin(c) && basis.iter().all(fin) && fin(half) && r.is_finite(),
    };
    [model.lo, model.hi, model.com, model.inertia_unit].iter().all(fin)
        && model.principal_axes.iter().all(fin)
        && model.prims.iter().all(|(p, _)| prim(p))
        && model.mesh.iter().all(|t| t.v.iter().all(fin) && fin(&t.edge_cos))
}

fn put_v3(out: &mut Vec<u8>, v: V3) {
    for x in v {
        out.extend_from_slice(&x.to_le_bytes());
    }
}

fn encode_blob(m: &PropModel, out: &mut Vec<u8>) {
    for v in [m.lo, m.hi, m.com, m.inertia_unit] {
        put_v3(out, v);
    }
    for v in m.principal_axes {
        put_v3(out, v);
    }
    out.extend_from_slice(&(m.prims.len() as u32).to_le_bytes());
    out.extend_from_slice(&(m.mesh.len() as u32).to_le_bytes());
    for &(p, material) in &m.prims {
        let (kind, floats): (u8, Vec<f32>) = match p {
            Primitive::Sphere { c, r } => (0, [c.as_slice(), &[r]].concat()),
            Primitive::Capsule { a, b, r } => (1, [a.as_slice(), &b, &[r]].concat()),
            Primitive::Box { c, basis, half, r } => (2, [c.as_slice(), &basis[0], &basis[1], &basis[2], &half, &[r]].concat()),
        };
        out.extend_from_slice(&[kind, material, 0, 0]);
        for x in floats {
            out.extend_from_slice(&x.to_le_bytes());
        }
    }
    for t in &m.mesh {
        for v in t.v {
            put_v3(out, v);
        }
        out.extend_from_slice(&[t.material, 0]);
        out.extend_from_slice(&t.flags.to_le_bytes());
        put_v3(out, t.edge_cos);
    }
}

/// The file `write_cache` writes, in memory. Models with a non-finite value are left out (the reader would reject them).
pub fn encode_cache(models: &BTreeMap<u32, PropModel>, generator_version: u32) -> Vec<u8> {
    let kept: Vec<(u32, &PropModel)> = models.iter().filter(|(_, m)| storable(m)).map(|(&k, m)| (k, m)).collect();
    let mut blobs = Vec::new();
    let mut index = Vec::with_capacity(kept.len());
    let blobs_start = HEADER + kept.len() * INDEX_ENTRY;
    for (model, m) in kept {
        let at = blobs.len();
        encode_blob(m, &mut blobs);
        let triangles = u32::try_from(m.triangle_count()).unwrap_or(u32::MAX);
        index.push((model, (blobs_start + at) as u64, (blobs.len() - at) as u32, triangles));
    }
    let mut out = Vec::with_capacity(blobs_start + blobs.len());
    out.extend_from_slice(&MAGIC);
    out.extend_from_slice(&FORMAT_VERSION.to_le_bytes());
    out.extend_from_slice(&generator_version.to_le_bytes());
    out.extend_from_slice(&(index.len() as u32).to_le_bytes());
    for (model, offset, len, triangles) in index {
        out.extend_from_slice(&model.to_le_bytes());
        out.extend_from_slice(&offset.to_le_bytes());
        out.extend_from_slice(&len.to_le_bytes());
        out.extend_from_slice(&triangles.to_le_bytes());
    }
    out.extend_from_slice(&blobs);
    out
}

/// `path` with `.tmp` appended: where `write_cache` writes before the rename.
pub fn temp_path(path: &Path) -> PathBuf {
    let mut name = path.as_os_str().to_owned();
    name.push(".tmp");
    PathBuf::from(name)
}

/// Writes the whole cache to `<path>.tmp`, then renames it over `path` (a reader sees the old file or the new one).
pub fn write_cache(path: &Path, models: &BTreeMap<u32, PropModel>, generator_version: u32) -> io::Result<()> {
    let temp = temp_path(path);
    let result = (|| {
        let mut f = std::fs::File::create(&temp)?;
        f.write_all(&encode_cache(models, generator_version))?;
        f.sync_all()?;
        drop(f);
        std::fs::rename(&temp, path)
    })();
    if result.is_err() {
        let _ = std::fs::remove_file(&temp);
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    const AXES: [V3; 3] = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]];

    fn tri(z: f32, material: u8) -> MeshTri {
        MeshTri { v: [[0.0, 0.0, z], [1.0, 0.0, z], [0.0, 1.0, z]], material, edge_cos: [1.0, -0.5, 0.25], flags: 0x3f0 }
    }

    /// Three models covering every primitive kind, a mesh with edge data and non-identity principal axes.
    fn three() -> BTreeMap<u32, PropModel> {
        let mut out = BTreeMap::new();
        out.insert(
            0x0000_0007,
            PropModel {
                prims: vec![(Primitive::Sphere { c: [1.0, 2.0, 3.0], r: 0.5 }, 4)],
                mesh: vec![],
                lo: [0.5, 1.5, 2.5],
                hi: [1.5, 2.5, 3.5],
                com: [1.0, 2.0, 3.0],
                inertia_unit: [0.1; 3],
                principal_axes: AXES,
            },
        );
        out.insert(
            0x8000_0001,
            PropModel {
                prims: vec![
                    (Primitive::Capsule { a: [0.0, -1.0, 0.0], b: [0.0, 1.0, 0.0], r: 0.25 }, 9),
                    (Primitive::Box { c: [0.0; 3], basis: [[0.0, 1.0, 0.0], [-1.0, 0.0, 0.0], [0.0, 0.0, 1.0]], half: [0.5, 1.0, 1.5], r: 0.05 }, 1),
                ],
                mesh: vec![tri(0.0, 3), tri(1.0, 5)],
                lo: [-1.0, -1.25, -1.5],
                hi: [1.0, 1.25, 1.5],
                com: [0.0, 0.1, -0.2],
                inertia_unit: [1.0, 2.0, 3.0],
                principal_axes: [[0.8, 0.6, 0.0], [-0.6, 0.8, 0.0], [0.0, 0.0, 1.0]],
            },
        );
        out.insert(
            0xffff_fffe,
            PropModel { prims: vec![], mesh: vec![tri(2.0, 0)], lo: [0.0; 3], hi: [1.0, 1.0, 2.0], com: [0.3, 0.3, 2.0], inertia_unit: [0.0; 3], principal_axes: AXES },
        );
        out
    }

    fn put_u32(bytes: &mut [u8], at: usize, v: u32) {
        bytes[at..at + 4].copy_from_slice(&v.to_le_bytes());
    }

    #[test]
    fn roundtrip_cache() {
        let models = three();

        let cache = read_cache(encode_cache(&models, 42)).expect("a written cache parses");

        assert_eq!(cache.len(), 3);
        assert_eq!(cache.generator_version(), 42);
        for (&model, want) in &models {
            assert_eq!(cache.get(model).as_ref(), Some(want), "model {model:08x}");
        }
    }

    #[test]
    fn the_cache_keeps_the_bytes_it_was_given() {
        // a 160 MB bake is held once, not copied
        let bytes = encode_cache(&three(), 1);
        let at = bytes.as_ptr();

        let cache = read_cache(bytes).unwrap();

        assert_eq!(cache.bytes.as_ptr(), at);
    }

    #[test]
    fn unknown_model_is_none() {
        let cache = read_cache(encode_cache(&three(), 1)).unwrap();

        let got = (cache.get(8), cache.contains(8), cache.contains(7));

        assert_eq!(got, (None, false, true));
    }

    #[test]
    fn empty_cache_round_trips() {
        let cache = read_cache(encode_cache(&BTreeMap::new(), 3)).unwrap();

        assert!(cache.is_empty());
        assert_eq!(cache.generator_version(), 3);
    }

    #[test]
    fn every_prefix_of_a_valid_file_is_an_error() {
        let bytes = encode_cache(&three(), 1);

        // no prefix panics or parses (the full file does).
        for n in 0..bytes.len() {
            assert!(read_cache(bytes[..n].to_vec()).is_err(), "prefix of {n} bytes parsed");
        }
        assert!(read_cache(bytes).is_ok());
    }

    #[test]
    fn garbage_never_panics() {
        // Arrange: a valid file with each byte in turn overwritten by several values, and pseudo-random buffers.
        let bytes = encode_cache(&three(), 1);
        let mut seed = 0x2545_f491_4f6c_dd1du64;
        let mut next = || {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed
        };

        // Act + Assert: whatever comes back, nothing panics and a parsed cache answers every lookup.
        for i in 0..bytes.len() {
            for v in [0x00, 0xff, 0x7f, 0x80, (next() & 0xff) as u8] {
                let mut b = bytes.clone();
                b[i] = v;
                if let Ok(c) = read_cache(b) {
                    for m in c.models().collect::<Vec<_>>() {
                        assert!(c.get(m).is_some());
                    }
                }
            }
        }
        for len in [0usize, 3, 16, 17, 64, 1000] {
            let mut b: Vec<u8> = (0..len).map(|_| next() as u8).collect();
            if len >= 4 {
                b[..4].copy_from_slice(&MAGIC);
            }
            let _ = read_cache(b);
        }
    }

    #[test]
    fn version_mismatch_is_an_error() {
        let mut bytes = encode_cache(&three(), 1);
        put_u32(&mut bytes, 4, 0);

        let got = read_cache(bytes);

        assert_eq!(got.err(), Some(CacheError::Version { format: 0, generator: 1 }));
    }

    #[test]
    fn bad_magic_is_an_error() {
        let mut bytes = encode_cache(&three(), 1);
        bytes[0] = b'X';

        assert_eq!(read_cache(bytes).err(), Some(CacheError::BadMagic));
    }

    #[test]
    fn huge_count_is_rejected_without_allocating() {
        // a header that claims u32::MAX models in a 16-byte file.
        let mut bytes = encode_cache(&BTreeMap::new(), 1);
        put_u32(&mut bytes, 12, u32::MAX);

        assert_eq!(read_cache(bytes).err(), Some(CacheError::Truncated));
    }

    #[test]
    fn huge_primitive_count_is_rejected() {
        // model 7's primitive count (after its 84 bytes of vectors) set to u32::MAX.
        let mut bytes = encode_cache(&three(), 1);
        let offset = u64::from_le_bytes(bytes[HEADER + 4..HEADER + 12].try_into().unwrap()) as usize;
        put_u32(&mut bytes, offset + 84, u32::MAX);

        assert_eq!(read_cache(bytes).err(), Some(CacheError::BadBlob(7)));
    }

    #[test]
    fn unsorted_index_is_rejected() {
        // the first two index models swapped.
        let mut bytes = encode_cache(&three(), 1);
        let (a, b) = (HEADER, HEADER + INDEX_ENTRY);
        let first: Vec<u8> = bytes[a..a + 4].to_vec();
        let second: Vec<u8> = bytes[b..b + 4].to_vec();
        bytes[a..a + 4].copy_from_slice(&second);
        bytes[b..b + 4].copy_from_slice(&first);

        assert_eq!(read_cache(bytes).err(), Some(CacheError::BadIndex));
    }

    #[test]
    fn non_finite_float_makes_the_file_invalid() {
        // model 7's lo.x set to NaN.
        let mut bytes = encode_cache(&three(), 1);
        let offset = u64::from_le_bytes(bytes[HEADER + 4..HEADER + 12].try_into().unwrap()) as usize;
        bytes[offset..offset + 4].copy_from_slice(&f32::NAN.to_le_bytes());

        assert_eq!(read_cache(bytes).err(), Some(CacheError::BadBlob(7)));
    }

    #[test]
    fn blob_with_trailing_bytes_is_invalid() {
        // model 7's range one byte longer than its record (the next blob's first byte).
        let mut bytes = encode_cache(&three(), 1);
        let len = u32::from_le_bytes(bytes[HEADER + 12..HEADER + 16].try_into().unwrap());
        put_u32(&mut bytes, HEADER + 12, len + 1);

        assert_eq!(read_cache(bytes).err(), Some(CacheError::BadBlob(7)));
    }

    #[test]
    fn non_finite_model_is_not_stored() {
        let mut models = three();
        models.get_mut(&7).unwrap().com[1] = f32::INFINITY;

        let cache = read_cache(encode_cache(&models, 1)).unwrap();

        assert!(!storable(&models[&7]));
        assert_eq!((cache.len(), cache.contains(7)), (2, false));
    }

    fn scratch(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!(
            "svpm-test-{name}-{}-{}",
            std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()
        ));
        std::fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn write_cache_replaces_the_file_through_a_temp_file() {
        let dir = scratch("write");
        let path = dir.join("props-runtime.svpm");
        std::fs::write(&path, b"old").unwrap();

        write_cache(&path, &three(), 5).unwrap();

        let cache = read_cache(std::fs::read(&path).unwrap()).unwrap();
        assert_eq!((cache.len(), cache.generator_version()), (3, 5));
        assert!(!temp_path(&path).exists(), "the temp file is renamed, not left behind");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn the_index_carries_each_models_triangle_count() {
        // a sphere (32); a capsule (40), a box (12) and 2 mesh triangles; 1 mesh triangle
        let cache = read_cache(encode_cache(&three(), 1)).unwrap();

        let got = [7, 0x8000_0001, 0xffff_fffe, 8].map(|m| cache.triangles(m));

        assert_eq!(got, [Some(32), Some(54), Some(1), None]);
        for (m, model) in three() {
            assert_eq!(cache.triangles(m), Some(model.triangle_count() as u32));
        }
    }

    #[test]
    fn a_lazy_fetch_returns_what_a_full_load_does() {
        let dir = scratch("lazy");
        let path = dir.join("props.svpm");
        write_cache(&path, &three(), 9).unwrap();
        let full = read_cache(std::fs::read(&path).unwrap()).unwrap();

        let file = PropFile::open(&path).unwrap();

        assert_eq!((file.index().len(), file.index().generator_version()), (3, 9));
        for m in full.models() {
            assert_eq!(file.fetch(m).ok(), full.get(m), "model {m:08x}");
            assert_eq!(file.index().triangles(m), full.triangles(m));
        }
        assert_eq!(file.fetch(8).err(), Some(FetchError::Missing));
        drop(file);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_corrupt_blob_is_a_fetch_error_and_the_others_still_fetch() {
        // model 7's lo.x set to NaN (the index stays valid: the file opens)
        let dir = scratch("corrupt-blob");
        let path = dir.join("props.svpm");
        let mut bytes = encode_cache(&three(), 1);
        let offset = u64::from_le_bytes(bytes[HEADER + 4..HEADER + 12].try_into().unwrap()) as usize;
        bytes[offset..offset + 4].copy_from_slice(&f32::NAN.to_le_bytes());
        std::fs::write(&path, &bytes).unwrap();

        let file = PropFile::open(&path).unwrap();

        assert_eq!(file.fetch(7).err(), Some(FetchError::BadBlob));
        assert_eq!(file.fetch(0xffff_fffe).ok(), three().remove(&0xffff_fffe));
        drop(file);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_blob_that_does_not_match_its_index_count_is_bad() {
        // model 7's index count raised by one
        let dir = scratch("bad-count");
        let path = dir.join("props.svpm");
        let mut bytes = encode_cache(&three(), 1);
        put_u32(&mut bytes, HEADER + 16, 33);
        std::fs::write(&path, &bytes).unwrap();

        let fetched = PropFile::open(&path).unwrap().fetch(7);

        assert_eq!(fetched.err(), Some(FetchError::BadBlob));
        assert_eq!(read_cache(bytes).err(), Some(CacheError::BadBlob(7)));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_damaged_file_never_panics_when_opened_and_fetched() {
        // Arrange: every byte of a valid file in turn overwritten
        let dir = scratch("damaged");
        let path = dir.join("props.svpm");
        let bytes = encode_cache(&three(), 1);

        // Act + Assert: whatever opens answers every fetch without a panic
        for i in 0..bytes.len() {
            for v in [0x00, 0xff, 0x80] {
                let mut b = bytes.clone();
                b[i] = v;
                std::fs::write(&path, &b).unwrap();
                if let Ok(f) = PropFile::open(&path) {
                    for m in f.index().models().collect::<Vec<_>>() {
                        let _ = f.fetch(m);
                    }
                }
            }
        }
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn opening_a_file_keeps_only_its_index() {
        // 40 models of 1000 mesh triangles each (about 2 MB of blobs)
        let dir = scratch("resident");
        let path = dir.join("props.svpm");
        let big: BTreeMap<u32, PropModel> = (0..40u32)
            .map(|k| (k * 3 + 1, PropModel { mesh: (0..1000).map(|i| tri(i as f32, 1)).collect(), ..three().remove(&0xffff_fffe).unwrap() }))
            .collect();
        write_cache(&path, &big, 1).unwrap();
        let file_len = std::fs::metadata(&path).unwrap().len() as usize;

        let file = PropFile::open(&path).unwrap();

        // what stays in memory is the index, not the blobs
        assert!(file_len > 2_000_000, "{file_len}");
        assert!(file.resident_bytes() <= 40 * std::mem::size_of::<IndexEntry>() + 64, "{} resident", file.resident_bytes());
        assert_eq!(file.fetch(1).ok().map(|m| m.mesh.len()), Some(1000));
        drop(file);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_file_of_another_format_names_its_format_and_translation() {
        // format 1 (the index had no counts), translation 3
        let dir = scratch("old-format");
        let path = dir.join("props.svpm");
        let mut bytes = encode_cache(&three(), 3);
        put_u32(&mut bytes, 4, 1);
        std::fs::write(&path, &bytes).unwrap();

        let opened = PropFile::open(&path).err();

        let want = CacheError::Version { format: 1, generator: 3 };
        assert!(matches!(opened, Some(OpenError::Cache(ref e)) if *e == want), "{opened:?}");
        assert_eq!(read_cache(bytes).err(), Some(want));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn a_missing_file_is_an_io_not_found() {
        let opened = PropFile::open(Path::new("Z:/no/such/dir/props.svpm")).err();

        assert!(matches!(opened, Some(OpenError::Io(ref e)) if e.kind() == io::ErrorKind::NotFound), "{opened:?}");
    }

    #[test]
    fn a_new_file_can_be_renamed_over_an_open_one() {
        // the bake open (as the runtime holds it), a new bake written beside it (the runtime's bake swap)
        let dir = scratch("rename-over");
        let path = dir.join("props.svpm");
        write_cache(&path, &three(), 1).unwrap();
        let old = PropFile::open(&path).unwrap();
        let newer: BTreeMap<u32, PropModel> = [(7, three().remove(&0xffff_fffe).unwrap())].into();

        let written = write_cache(&path, &newer, 2);

        // the rename succeeds, the open file still reads the old blobs, a new open the new ones
        assert!(written.is_ok(), "{written:?}");
        assert_eq!(old.fetch(7).ok(), three().remove(&7));
        let new = PropFile::open(&path).unwrap();
        assert_eq!((new.index().generator_version(), new.fetch(7).ok()), (2, newer.get(&7).cloned()));
        drop((old, new));
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
