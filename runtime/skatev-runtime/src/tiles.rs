// Written for vise-skate, 2026-12-13 (Stage 2 bake): SKWC world-cache tile reader for the runtime.
//! World-cache tiles (`<worldcache>\tiles\<cx>_<cy>.skwc`, written at Setup by `vise-skate-gen world-cache`) read the
//! way the plugin reads them (src/world_cache_core.hpp `parse`): the same checks and the same arithmetic, so a
//! triangle decoded here has the bits of the one the plugin pushes (`reuse::tri_key` must match for the bake).
use std::path::{Path, PathBuf};

/// Side of a tile cell (metres), the plugin's `wcache_core::kCell`.
pub const CELL: f64 = 64.0;
/// The game build the tiles were generated from (header check, as the plugin's).
const IMAGE_SIZE: u32 = 0x0B06_D000;
const TIMESTAMP: u32 = 1_794_606_036;

/// One decoded tile: world-space triangles (GTA metres, Z up) and the header bytes (identity for the bake).
pub struct Tile {
    pub cx: i32,
    pub cy: i32,
    pub tris: Vec<[[f32; 3]; 3]>,
    /// The file's size and its 64 header bytes: a regenerated tile differs here (sizes, counts, compression).
    pub identity: (u64, [u8; 64]),
}

pub fn path(dir: &Path, cx: i32, cy: i32) -> PathBuf {
    dir.join(format!("{cx}_{cy}.skwc"))
}

/// Reads tile (cx, cy) from `dir` (the `tiles` folder). Ok(None): no such file (an empty cell: the generator writes
/// no file for it).
pub fn read(dir: &Path, cx: i32, cy: i32) -> Result<Option<Tile>, String> {
    let p = path(dir, cx, cy);
    let bytes = match std::fs::read(&p) {
        Ok(b) => b,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(format!("{}: {e}", p.display())),
    };
    parse(&bytes, cx, cy).map(Some).map_err(|e| format!("{}: {e}", p.display()))
}

fn u32_at(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn i32_at(b: &[u8], o: usize) -> i32 {
    i32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}

/// world_cache_core.hpp `parse`, field for field. Header (64 bytes, little-endian): magic "SKWC", version 1, image
/// size, timestamp, cx, cy, nverts, ntris, nmat, flags (bit 0: u32 index codes), zmin_mm, zmax_mm, prop squares,
/// compression, raw size, stored size.
pub fn parse(b: &[u8], cx: i32, cy: i32) -> Result<Tile, String> {
    if b.len() < 64 {
        return Err("short header".into());
    }
    if &b[..4] != b"SKWC" {
        return Err("bad magic".into());
    }
    if u32_at(b, 4) != 1 {
        return Err(format!("version {} (want 1)", u32_at(b, 4)));
    }
    if u32_at(b, 8) != IMAGE_SIZE || u32_at(b, 12) != TIMESTAMP {
        return Err("other game build".into());
    }
    if i32_at(b, 16) != cx || i32_at(b, 20) != cy {
        return Err("cell coordinates differ from the name".into());
    }
    let (nverts, ntris, nmat, flags) = (u32_at(b, 24) as usize, u32_at(b, 28) as usize, u32_at(b, 32) as usize, u32_at(b, 36));
    if ntris > 4_000_000 || nverts > 12_000_000 || nmat > 255 {
        return Err("counts not sane".into());
    }
    let (compression, raw_size, stored_size) = (u32_at(b, 52), u32_at(b, 56) as usize, u32_at(b, 60) as usize);
    if stored_size != b.len() - 64 {
        return Err("payload size differs from the file".into());
    }
    let wide = flags & 1 != 0;
    let need = nmat * 8 + nverts * 8 + ntris * if wide { 12 } else { 6 } + ntris + 512;
    if raw_size != need {
        return Err("payload size differs from the counts".into());
    }
    let owned;
    let p: &[u8] = if compression != 0 {
        owned = decompress(compression, &b[64..], raw_size)?;
        &owned
    } else {
        if stored_size != raw_size {
            return Err("raw payload size mismatch".into());
        }
        &b[64..]
    };
    let mut o = nmat * 8; // material ids (not used: the plugin pushes material 0 for tile triangles)
    let (px, py, pz) = (o, o + nverts * 2, o + nverts * 4);
    o += nverts * 8;
    let pi = o;
    let (ox, oy) = (cx as f64 * CELL, cy as f64 * CELL);
    let (mut x, mut y, mut z) = (0u16, 0u16, 0i64);
    let mut verts = Vec::with_capacity(nverts);
    for i in 0..nverts {
        let ddx = u16::from_le_bytes(p[px + 2 * i..px + 2 * i + 2].try_into().unwrap());
        let ddy = u16::from_le_bytes(p[py + 2 * i..py + 2 * i + 2].try_into().unwrap());
        let ddz = i32::from_le_bytes(p[pz + 4 * i..pz + 4 * i + 4].try_into().unwrap());
        x = x.wrapping_add(ddx);
        y = y.wrapping_add(ddy);
        z += ddz as i64;
        if x > 64000 || y > 64000 || !(-2_000_000..=2_000_000).contains(&z) {
            return Err("vertex outside the cell".into());
        }
        // static_cast<float>(ox + x * 0.001): double arithmetic, one rounding to float
        verts.push([(ox + x as f64 * 0.001) as f32, (oy + y as f64 * 0.001) as f32, (z as f64 * 0.001) as f32]);
    }
    let mut tris = Vec::with_capacity(ntris);
    let mut next = 0usize; // the next new vertex
    for i in 0..ntris {
        let mut v = [0usize; 3];
        for (k, slot) in v.iter_mut().enumerate() {
            let code = if wide {
                u32_at(p, pi + 12 * i + 4 * k) as usize
            } else {
                u16::from_le_bytes(p[pi + 6 * i + 2 * k..pi + 6 * i + 2 * k + 2].try_into().unwrap()) as usize
            };
            *slot = if code == 0 {
                next += 1;
                next - 1
            } else {
                if code > next {
                    return Err("index code out of range".into());
                }
                next - code
            };
            if *slot >= nverts {
                return Err("vertex index out of range".into());
            }
        }
        tris.push([verts[v[0]], verts[v[1]], verts[v[2]]]);
    }
    if next != nverts {
        return Err("vertex count differs from the index codes".into());
    }
    let mut header = [0u8; 64];
    header.copy_from_slice(&b[..64]);
    Ok(Tile { cx, cy, tris, identity: (b.len() as u64, header) })
}

#[cfg(windows)]
fn decompress(algo: u32, data: &[u8], raw: usize) -> Result<Vec<u8>, String> {
    #[link(name = "cabinet")]
    unsafe extern "system" {
        fn CreateDecompressor(algorithm: u32, routines: *const core::ffi::c_void, handle: *mut isize) -> i32;
        fn Decompress(handle: isize, data: *const u8, size: usize, out: *mut u8, out_size: usize, got: *mut usize) -> i32;
        fn CloseDecompressor(handle: isize) -> i32;
    }
    // COMPRESS_ALGORITHM_MSZIP 2, XPRESS 3, XPRESS_HUFF 4, LZMS 5 (the plugin accepts these four)
    if !matches!(algo, 2..=5) {
        return Err(format!("unknown compression {algo}"));
    }
    let mut h = 0isize;
    if unsafe { CreateDecompressor(algo, std::ptr::null(), &mut h) } == 0 {
        return Err(format!("CreateDecompressor({algo}) failed"));
    }
    let mut out = vec![0u8; raw];
    let mut got = 0usize;
    let ok = unsafe { Decompress(h, data.as_ptr(), data.len(), out.as_mut_ptr(), raw, &mut got) } != 0;
    unsafe { CloseDecompressor(h) };
    if ok && got == raw { Ok(out) } else { Err("decompression failed".into()) }
}

#[cfg(not(windows))]
fn decompress(_algo: u32, _data: &[u8], _raw: usize) -> Result<Vec<u8>, String> {
    Err("compressed tile (Windows only)".into())
}

#[cfg(test)]
mod tests {
    use super::*;

    // a hand-made uncompressed tile: two triangles sharing an edge, one negative cell
    fn tile(cx: i32, cy: i32) -> Vec<u8> {
        let verts: [(u16, u16, i32); 4] = [(0, 0, 1000), (1500, 0, 1250), (1500, 2000, -500), (0, 2000, 1000)];
        let (nverts, ntris, nmat) = (4u32, 2u32, 1u32);
        let mut pay = Vec::new();
        pay.extend_from_slice(&7u64.to_le_bytes());
        let (mut px, mut py, mut pz) = (0u16, 0u16, 0i32);
        let mut xs = Vec::new();
        let mut ys = Vec::new();
        let mut zs = Vec::new();
        for &(x, y, z) in &verts {
            xs.extend_from_slice(&x.wrapping_sub(px).to_le_bytes());
            ys.extend_from_slice(&y.wrapping_sub(py).to_le_bytes());
            zs.extend_from_slice(&(z - pz).to_le_bytes());
            (px, py, pz) = (x, y, z);
        }
        pay.extend(xs);
        pay.extend(ys);
        pay.extend(zs);
        // codes: tri 0 = new, new, new (0,1,2); tri 1 = vertex 0 (next 3 - 3), 2 (3 - 1), new (3)
        for c in [0u16, 0, 0, 3, 1, 0] {
            pay.extend_from_slice(&c.to_le_bytes());
        }
        pay.extend_from_slice(&[0u8; 2]); // per-triangle material index
        pay.extend_from_slice(&[0u8; 512]); // prop squares
        let mut b = Vec::new();
        b.extend_from_slice(b"SKWC");
        for v in [1u32, IMAGE_SIZE, TIMESTAMP] {
            b.extend_from_slice(&v.to_le_bytes());
        }
        b.extend_from_slice(&cx.to_le_bytes());
        b.extend_from_slice(&cy.to_le_bytes());
        for v in [nverts, ntris, nmat, 0] {
            b.extend_from_slice(&v.to_le_bytes());
        }
        for v in [-500i32, 1250] {
            b.extend_from_slice(&v.to_le_bytes());
        }
        for v in [0u32, 0, pay.len() as u32, pay.len() as u32] {
            b.extend_from_slice(&v.to_le_bytes());
        }
        assert_eq!(b.len(), 64);
        b.extend(pay);
        b
    }

    /// SKATEV_TILES=<tiles dir> SKATEV_TILE_CELLS="cx_cy cx_cy ..." cargo test --release -p skatev-runtime --lib
    /// bits_match_the_plugin -- --ignored --nocapture; compare with `world_cache_test --bits <files>`.
    #[test]
    #[ignore]
    fn bits_match_the_plugin() {
        let dir = std::path::PathBuf::from(std::env::var("SKATEV_TILES").unwrap());
        for c in std::env::var("SKATEV_TILE_CELLS").unwrap().split_whitespace() {
            let (x, y) = c.split_once('_').unwrap();
            let t = read(&dir, x.parse().unwrap(), y.parse().unwrap()).unwrap().unwrap();
            let mut h = 0xCBF2_9CE4_8422_2325u64;
            for f in t.tris.iter().flatten().flatten() {
                h = (h ^ f.to_bits() as u64).wrapping_mul(0x100_0000_01B3);
            }
            println!("bits {}_{} {} {:016X}", t.cx, t.cy, t.tris.len(), h);
        }
    }

    #[test]
    fn decodes_the_plugins_way() {
        let t = parse(&tile(-3, 5), -3, 5).unwrap();
        assert_eq!(t.tris.len(), 2);
        let ox = -3.0f64 * 64.0;
        let oy = 5.0f64 * 64.0;
        let v = |x: f64, y: f64, z: f64| [(ox + x * 0.001) as f32, (oy + y * 0.001) as f32, (z * 0.001) as f32];
        assert_eq!(t.tris[0], [v(0., 0., 1000.), v(1500., 0., 1250.), v(1500., 2000., -500.)]);
        assert_eq!(t.tris[1], [v(0., 0., 1000.), v(1500., 2000., -500.), v(0., 2000., 1000.)]);
        assert!(parse(&tile(-3, 5), -3, 6).is_err(), "cell mismatch");
        let mut bad = tile(1, 1);
        bad[4] = 2;
        assert!(parse(&bad, 1, 1).is_err(), "version");
    }
}
