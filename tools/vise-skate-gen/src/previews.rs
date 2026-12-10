//! `previews`: the card thumbnails of every board / ramp model (generated/data/skate_previews.bin), a port of
//! tools/gen/gen_skate_previews.py: same glTF (vicerpf convert, same cache), same raster, same PNG bytes. Method: the
//! Python docstring. Not written (the Python does): previews/*.png, the reference header, the contact sheet.

use crate::datafile::{write_file, Writer};
use crate::game::Game;
use crate::glb::{convert, Glb};
use crate::pymath::{py_max, NeumaierSum};
use crate::Progress;
use anyhow::{Context, Result};
use serde_json::Value;
use std::collections::HashMap;
use std::hint::black_box;
use std::io::Read;
use std::path::Path;

const SIZE: usize = 128;
const SS: usize = 3;
const MARGIN: f64 = 0.06;
const SAT: f64 = 0.62;
const LIFT: f64 = 0.10;
const TEX_MAX: usize = 64;
const EXPOSE: f64 = 0.56;

fn view(group: &str) -> (f64, f64) {
    match group {
        "boards" => (58.0, 38.0),
        "jokes" => (40.0, 30.0),
        "weapons" => (8.0, 26.0),
        "ramps" => (28.0, 55.0),
        "ledges" | "rails" => (30.0, 20.0),
        "bowls" => (30.0, 30.0),
        "park" | "misc" => (30.0, 25.0),
        _ => (35.0, 30.0),
    }
}

/// (id, material) -> plain colour for faces whose texture vicerpf could not resolve.
fn plain(cid: &str, mat: usize) -> Option<[f64; 3]> {
    ((cid == "stop_plate" || cid == "stop_pole") && mat == 1).then_some([196.0, 38.0, 38.0])
}

// ---- PNG (the Python's own stdlib decoder / encoder) ----
struct Img {
    w: usize,
    h: usize,
    px: Vec<u8>,
}

/// png_decode: 8-bit colour types 0, 2, 3, 4, 6, non-interlaced; None where the Python raises.
fn png_decode(data: &[u8]) -> Option<Img> {
    if data.get(..8)? != b"\x89PNG\r\n\x1a\n" {
        return None;
    }
    let (mut p, mut idat, mut pal, mut trns) = (8, Vec::new(), None, None);
    let (mut w, mut h, mut ct) = (0, 0, 0u8);
    while p < data.len() {
        let n = u32::from_be_bytes(data.get(p..p + 4)?.try_into().unwrap()) as usize;
        let typ = data.get(p + 4..p + 8)?;
        let body = &data[(p + 8).min(data.len())..(p + 8 + n).min(data.len())];
        match typ {
            b"IHDR" => {
                w = u32::from_be_bytes(body.get(0..4)?.try_into().unwrap()) as usize;
                h = u32::from_be_bytes(body.get(4..8)?.try_into().unwrap()) as usize;
                let (bd, il) = (body[8], body[12]);
                ct = body[9];
                if bd != 8 || il != 0 {
                    return None;
                }
            }
            b"PLTE" => pal = Some(body),
            b"tRNS" => trns = Some(body),
            b"IDAT" => idat.extend_from_slice(body),
            _ => {}
        }
        p += 12 + n;
    }
    let ch = match ct {
        0 | 3 => 1,
        2 => 3,
        4 => 2,
        6 => 4,
        _ => return None,
    };
    let mut raw = Vec::new();
    flate2::read::ZlibDecoder::new(&idat[..]).read_to_end(&mut raw).ok()?;
    let stride = w * ch;
    let mut out = vec![0u8; h * stride];
    let mut prev = vec![0u8; stride];
    let mut i = 0;
    for y in 0..h {
        let f = *raw.get(i)?;
        let mut line = raw.get(i + 1..i + 1 + stride)?.to_vec(); // truncated image data: no texture (the Python fails on most of those too)
        i += 1 + stride;
        for x in 0..stride {
            let a = if x >= ch { line[x - ch] as i32 } else { 0 };
            let b = prev[x] as i32;
            let c = if x >= ch { prev[x - ch] as i32 } else { 0 };
            let add = match f {
                1 if x >= ch => a,
                2 => b,
                3 => (a + b) >> 1,
                4 => {
                    let (pa, pb, pc) = ((b - c).abs(), (a - c).abs(), (a + b - 2 * c).abs());
                    if pa <= pb && pa <= pc {
                        a
                    } else if pb <= pc {
                        b
                    } else {
                        c
                    }
                }
                _ => 0,
            };
            line[x] = (line[x] as i32 + add) as u8;
        }
        out[y * stride..(y + 1) * stride].copy_from_slice(&line);
        prev = line;
    }
    let mut px = vec![0u8; w * h * 4];
    for k in 0..w * h {
        let o = &mut px[k * 4..k * 4 + 4];
        match ct {
            6 => o.copy_from_slice(&out[k * 4..k * 4 + 4]),
            2 => o.copy_from_slice(&[out[k * 3], out[k * 3 + 1], out[k * 3 + 2], 255]),
            0 => o.copy_from_slice(&[out[k], out[k], out[k], 255]),
            4 => o.copy_from_slice(&[out[k * 2], out[k * 2], out[k * 2], out[k * 2 + 1]]),
            _ => {
                let j = out[k] as usize;
                let pal = pal?;
                o[..3].copy_from_slice(pal.get(j * 3..j * 3 + 3)?);
                o[3] = trns.and_then(|t| t.get(j).copied()).unwrap_or(255);
            }
        }
    }
    Some(Img { w, h, px })
}

/// png_encode: filter none / sub / up per row (smallest sum of |signed bytes|, the first wins ties), zlib level 9.
fn png_encode(w: usize, h: usize, rgba: &[u8]) -> Vec<u8> {
    fn chunk(out: &mut Vec<u8>, t: &[u8], b: &[u8]) {
        out.extend((b.len() as u32).to_be_bytes());
        let tb: Vec<u8> = [t, b].concat();
        out.extend(&tb);
        out.extend(crate::datafile::crc32(&tb).to_be_bytes());
    }
    let stride = w * 4;
    let mut raw = Vec::with_capacity(h * (stride + 1));
    let zero = vec![0u8; stride];
    for y in 0..h {
        let line = &rgba[y * stride..(y + 1) * stride];
        let prev = if y > 0 { &rgba[(y - 1) * stride..y * stride] } else { &zero[..] };
        let sub: Vec<u8> = (0..stride).map(|x| line[x].wrapping_sub(if x >= 4 { line[x - 4] } else { 0 })).collect();
        let up: Vec<u8> = (0..stride).map(|x| line[x].wrapping_sub(prev[x])).collect();
        let cost = |c: &[u8]| c.iter().map(|&v| if v < 128 { v as u32 } else { 256 - v as u32 }).sum::<u32>();
        let mut best = (0u8, line);
        for (f, c) in [(1u8, &sub[..]), (2, &up[..])] {
            if cost(c) < cost(best.1) {
                best = (f, c);
            }
        }
        raw.push(best.0);
        raw.extend_from_slice(best.1);
    }
    let mut out = b"\x89PNG\r\n\x1a\n".to_vec();
    let mut ihdr = Vec::new();
    ihdr.extend((w as u32).to_be_bytes());
    ihdr.extend((h as u32).to_be_bytes());
    ihdr.extend([8, 6, 0, 0, 0]);
    chunk(&mut out, b"IHDR", &ihdr);
    chunk(&mut out, b"IDAT", &zlib9(&raw));
    chunk(&mut out, b"IEND", b"");
    out
}

/// zlib.compress(data, 9) of CPython (zlib 1.3.1).
fn zlib9(data: &[u8]) -> Vec<u8> {
    use std::io::Write;
    let mut e = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::new(9));
    e.write_all(data).unwrap();
    e.finish().unwrap()
}

/// box_down: box-filter by a power of two until both sides are <= cap (integer means).
fn box_down(t: Img, cap: usize) -> Img {
    let mut f = 1;
    while t.w / f > cap || t.h / f > cap {
        f *= 2;
    }
    if f == 1 {
        return t;
    }
    let (nw, nh) = ((t.w / f).max(1), (t.h / f).max(1));
    let mut px = vec![0u8; nw * nh * 4];
    let n = (f * f) as u32;
    for y in 0..nh {
        for x in 0..nw {
            let mut acc = [0u32; 4];
            for yy in y * f..y * f + f {
                let base = (yy * t.w + x * f) * 4;
                for xx in 0..f {
                    let q = base + xx * 4;
                    for c in 0..4 {
                        acc[c] += t.px[q + c] as u32;
                    }
                }
            }
            for c in 0..4 {
                px[(y * nw + x) * 4 + c] = (acc[c] / n) as u8;
            }
        }
    }
    Img { w: nw, h: nh, px }
}

// ---- glb ----
enum Tex {
    None,
    Plain([f64; 3]),
    Img(Img),
}
struct MeshTri {
    p: [[f64; 3]; 3],
    uv: [[f64; 2]; 3],
    tex: usize, // index into the texture list
}

fn texture(g: &Glb, mat: usize, cid: &str) -> Tex {
    if let Some(c) = plain(cid, mat) {
        return Tex::Plain(c);
    }
    let img = (|| {
        let ti = g.j["materials"][mat]["pbrMetallicRoughness"]["baseColorTexture"]["index"].as_u64()? as usize;
        let src = g.j["textures"][ti]["source"].as_u64()? as usize;
        let bv = g.j["images"][src]["bufferView"].as_u64()? as usize;
        png_decode(g.view(bv)?.0)
    })();
    // tiny placeholders (the weapons' 4 x 4 black: their real textures live in other dictionaries) = none
    match img {
        Some(t) if t.w > 8 && t.h > 8 => Tex::Img(box_down(t, TEX_MAX)),
        _ => Tex::None,
    }
}

fn glb_mesh(path: &Path, cid: &str) -> Result<(Vec<MeshTri>, Vec<Tex>)> {
    let g = Glb::load(path)?;
    let mut texs = vec![Tex::None]; // 0 = no material
    let mut by_mat: HashMap<usize, usize> = HashMap::new();
    let mut tris = Vec::new();
    let bad = || anyhow::anyhow!("{}: unreadable glTF accessor", path.display());
    for node in g.j["nodes"].as_array().context("glTF nodes")? {
        let Some(mi) = node["mesh"].as_u64() else { continue };
        for pr in g.j["meshes"][mi as usize]["primitives"].as_array().context("glTF primitives")? {
            if pr["mode"].as_u64().unwrap_or(4) != 4 {
                continue;
            }
            let at = &pr["attributes"];
            let pos: Vec<[f64; 3]> = g.acc(at["POSITION"].as_u64().context("POSITION")? as usize).ok_or_else(bad)?.iter().map(|v| [v[0], -v[2], v[1]]).collect();
            let uv: Vec<[f64; 2]> = match at["TEXCOORD_0"].as_u64() {
                Some(i) => g.acc(i as usize).ok_or_else(bad)?.iter().map(|v| [v[0], v[1]]).collect(),
                None => vec![[0.0, 0.0]; pos.len()],
            };
            let idx: Vec<usize> = match pr["indices"].as_u64() {
                Some(i) => g.acc(i as usize).ok_or_else(bad)?.iter().map(|v| v[0] as usize).collect(),
                None => (0..pos.len()).collect(),
            };
            let tex = match pr["material"].as_u64() {
                None => 0,
                Some(m) => *by_mat.entry(m as usize).or_insert_with(|| {
                    texs.push(texture(&g, m as usize, cid));
                    texs.len() - 1
                }),
            };
            for k in (0..idx.len().saturating_sub(2)).step_by(3) {
                let (a, b, c) = (idx[k], idx[k + 1], idx[k + 2]);
                tris.push(MeshTri { p: [pos[a], pos[b], pos[c]], uv: [uv[a], uv[b], uv[c]], tex });
            }
        }
    }
    Ok((tris, texs))
}

// ---- render ----
type V = [f64; 3];
fn cross(a: V, b: V) -> V {
    [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}
fn dot(a: V, b: V) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
fn norm(a: V) -> V {
    let n = dot(a, a).sqrt();
    if n > 1e-12 {
        [a[0] / n, a[1] / n, a[2] / n]
    } else {
        [0.0; 3]
    }
}
fn radians(x: f64) -> f64 {
    x * (std::f64::consts::PI / 180.0)
}
fn axis(s: &str) -> V {
    let mut v = [0.0; 3];
    v[match &s[1..2] {
        "x" => 0,
        "y" => 1,
        _ => 2,
    }] = if s.starts_with('-') { -1.0 } else { 1.0 };
    v
}

/// (right, screen-up, toward-viewer) in model axes (the Python's view_basis).
fn view_basis(up: V, fwd: V, elev: f64, yaw: f64) -> [V; 3] {
    let side = cross(fwd, up);
    let psi = black_box(radians(90.0 - yaw));
    let (cp, sp) = (black_box(psi).cos(), black_box(psi).sin());
    let gr: V = [0, 1, 2].map(|k| side[k] * cp + fwd[k] * sp);
    let ga: V = [0, 1, 2].map(|k| -side[k] * sp + fwd[k] * cp);
    let e = black_box(radians(elev));
    let (ce, se) = (black_box(e).cos(), black_box(e).sin());
    let s_up: V = [0, 1, 2].map(|k| ga[k] * se + up[k] * ce);
    let toward: V = [0, 1, 2].map(|k| -ga[k] * ce + up[k] * se);
    [gr, s_up, toward]
}

fn sample(tex: &Tex, u: f64, v: f64) -> [f64; 3] {
    match tex {
        Tex::None => [178.0, 178.0, 180.0],
        Tex::Plain(c) => *c,
        Tex::Img(t) => {
            let x = (((u - u.floor()) * t.w as f64) as i64).rem_euclid(t.w as i64) as usize;
            let y = (((v - v.floor()) * t.h as f64) as i64).rem_euclid(t.h as i64) as usize;
            let q = (y * t.w + x) * 4;
            [t.px[q] as f64, t.px[q + 1] as f64, t.px[q + 2] as f64]
        }
    }
}

fn min3(a: [f64; 3]) -> f64 {
    let m = if a[1] < a[0] { a[1] } else { a[0] };
    if a[2] < m {
        a[2]
    } else {
        m
    }
}
fn max3(a: [f64; 3]) -> f64 {
    py_max(py_max(a[0], a[1]), a[2])
}

fn render(tris: &[MeshTri], texs: &[Tex], basis: [V; 3], size: usize) -> Option<Vec<u8>> {
    let [gr, su, tw] = basis;
    if tris.is_empty() {
        return None;
    }
    let proj: Vec<[V; 3]> = tris.iter().map(|t| t.p.map(|v| [dot(v, gr), dot(v, su), dot(v, tw)])).collect();
    let (mut x0, mut x1, mut y0, mut y1) = (proj[0][0][0], proj[0][0][0], proj[0][0][1], proj[0][0][1]);
    for q in proj.iter().flatten() {
        if q[0] < x0 {
            x0 = q[0];
        }
        if q[0] > x1 {
            x1 = q[0];
        }
        if q[1] < y0 {
            y0 = q[1];
        }
        if q[1] > y1 {
            y1 = q[1];
        }
    }
    let n = size * SS;
    let nf = n as f64;
    let span = py_max(py_max(x1 - x0, y1 - y0), 1e-6);
    let k = nf * (1.0 - 2.0 * MARGIN) / span;
    let (cx, cy) = ((x0 + x1) * 0.5, (y0 + y1) * 0.5);
    let mut zb = vec![-1e30f64; n * n];
    let mut col: Vec<Option<V>> = vec![None; n * n];
    let light = norm([-0.45, 0.65, 0.62]);
    for (q, t) in proj.iter().zip(tris) {
        let sx = q.map(|v| nf * 0.5 + (v[0] - cx) * k);
        let sy = q.map(|v| nf * 0.5 - (v[1] - cy) * k);
        let sz = q.map(|v| v[2]);
        let e1: V = [0, 1, 2].map(|i| q[1][i] - q[0][i]);
        let e2: V = [0, 1, 2].map(|i| q[2][i] - q[0][i]);
        let mut nn = norm(cross(e1, e2));
        if nn[2] < 0.0 {
            nn = [-nn[0], -nn[1], -nn[2]];
        }
        let lam = py_max(0.0, dot(nn, light));
        let shade = 0.42 + 0.58 * lam;
        let area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
        if area.abs() < 1e-9 {
            continue;
        }
        let ix0 = (min3(sx).floor() as i64).max(0);
        let ix1 = (max3(sx).ceil() as i64).min(n as i64 - 1);
        let iy0 = (min3(sy).floor() as i64).max(0);
        let iy1 = (max3(sy).ceil() as i64).min(n as i64 - 1);
        let inv = 1.0 / area;
        let tex = &texs[t.tex];
        for y in iy0..=iy1 {
            let py = y as f64 + 0.5;
            for x in ix0..=ix1 {
                let px = x as f64 + 0.5;
                let w0 = ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) * inv;
                let w1 = ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) * inv;
                let w2 = 1.0 - w0 - w1;
                if w0 < 0.0 || w1 < 0.0 || w2 < 0.0 {
                    continue;
                }
                let z = w0 * sz[0] + w1 * sz[1] + w2 * sz[2];
                let i = y as usize * n + x as usize;
                if z <= zb[i] {
                    continue;
                }
                zb[i] = z;
                let u = w0 * t.uv[0][0] + w1 * t.uv[1][0] + w2 * t.uv[2][0];
                let v = w0 * t.uv[0][1] + w1 * t.uv[1][1] + w2 * t.uv[2][1];
                let c = sample(tex, u, v);
                col[i] = Some([c[0] * shade, c[1] * shade, c[2] * shade]);
            }
        }
    }
    // exposure: the covered pixels' mean luminance toward EXPOSE
    let mut lums = NeumaierSum::new();
    let mut nl = 0usize;
    for c in col.iter().flatten() {
        lums.add(0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]);
        nl += 1;
    }
    let gain = if nl > 0 {
        let g = py_max(0.8, EXPOSE * 255.0 / (lums.value() / nl as f64));
        if g < 3.0 {
            g
        } else {
            3.0
        }
    } else {
        1.0
    };
    let mut out = vec![0u8; size * size * 4];
    let mut cov = vec![0.0f64; size * size];
    let byte = |c: f64| ((if c < 1.0 { c } else { 1.0 }) * 255.0 + 0.5) as u8;
    for y in 0..size {
        for x in 0..size {
            let (mut acc, mut hit) = ([0.0f64; 3], 0usize);
            for yy in y * SS..y * SS + SS {
                for xx in x * SS..x * SS + SS {
                    if let Some(c) = col[yy * n + xx] {
                        for j in 0..3 {
                            acc[j] += c[j];
                        }
                        hit += 1;
                    }
                }
            }
            if hit == 0 {
                continue;
            }
            let c = acc.map(|a| {
                let v = a / hit as f64 / 255.0 * gain;
                if v < 1.0 {
                    v
                } else {
                    1.0
                }
            });
            let lum = 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2];
            let c = c.map(|v| lum + (v - lum) * SAT).map(|v| LIFT + v * (1.0 - LIFT));
            let a = hit as f64 / (SS * SS) as f64;
            cov[y * size + x] = a;
            let o = (y * size + x) * 4;
            out[o..o + 4].copy_from_slice(&[byte(c[0]), byte(c[1]), byte(c[2]), (a * 255.0 + 0.5) as u8]);
        }
    }
    // rim: a soft dark edge just outside the silhouette (max coverage of the 8 neighbours, minus own)
    let mut rim = out.clone();
    for y in 0..size as i64 {
        for x in 0..size as i64 {
            let i = (y * size as i64 + x) as usize;
            let mut m = 0.0f64;
            for dy in [-1i64, 0, 1] {
                for dx in [-1i64, 0, 1] {
                    let (xx, yy) = (x + dx, y + dy);
                    if 0 <= xx && xx < size as i64 && 0 <= yy && yy < size as i64 {
                        m = py_max(m, cov[(yy * size as i64 + xx) as usize] * if dx != 0 && dy != 0 { 0.7 } else { 1.0 });
                    }
                }
            }
            let ra = py_max(0.0, m - cov[i]) * 0.55;
            if ra <= 0.0 {
                continue;
            }
            let o = i * 4;
            let a0 = out[o + 3] as f64 / 255.0;
            let a = a0 + ra * (1.0 - a0);
            for c in 0..3 {
                // straight alpha: blend the rim colour (0.08) under the pixel
                rim[o + c] = if a > 0.0 { ((out[o + c] as f64 * a0 + 20.0 * ra * (1.0 - a0)) / a + 0.5) as u8 } else { 0 };
            }
            rim[o + 3] = (a * 255.0 + 0.5) as u8;
        }
    }
    Some(rim)
}

pub fn run(game: &Game, gen: &Path, prog: &Progress) -> Result<()> {
    let t0 = std::time::Instant::now();
    let data = gen.join("data");
    let work = gen.join("work").join("extracted").join("_analysis").join("board_models"); // the board generator's glb cache
    let load = |f: &str| -> Result<Value> {
        let p = data.join(f);
        serde_json::from_slice(&std::fs::read(&p).with_context(|| format!("reading {} (run the generator that writes it first)", p.display()))?).with_context(|| p.display().to_string())
    };
    let mut items: Vec<(&str, String, String, String, V, V)> = Vec::new(); // kind, id, group, entry, up, fwd
    let (boards, ramps) = (load("board_models.json")?, load("ramp_models.json")?);
    let st = |v: &Value| v.as_str().unwrap_or_default().to_string();
    for r in boards["accepted"].as_array().context("board_models.json: accepted")? {
        items.push(("board", st(&r["id"]), st(&r["group"]), st(&r["entry"]), axis(&st(&r["up"])), axis(&st(&r["nose"]))));
    }
    for r in ramps["accepted"].as_array().context("ramp_models.json: accepted")? {
        let mut fwd = [0.0; 3];
        fwd[r["fwd_axis"].as_u64().context("fwd_axis")? as usize] = r["fwd_sign"].as_i64().context("fwd_sign")? as f64;
        items.push(("ramp", st(&r["id"]), st(&r["group"]), st(&r["entry"]), [0.0, 0.0, 1.0], fwd));
    }
    let mut w = Writer::default();
    let (mut count, mut total) = (0u32, 0usize);
    for (n, (kind, cid, group, entry, up, fwd)) in items.iter().enumerate() {
        prog.report_n(n, items.len(), 0.0, 95.0, &format!("{kind} {cid} ({} / {})", n + 1, items.len()));
        let t1 = std::time::Instant::now();
        let Some(p) = convert(&game.dir, gen, entry, &work, true)? else {
            println!("{kind:<5} {cid:<14} NO GLB ({entry})");
            continue;
        };
        let (tris, texs) = glb_mesh(&p, cid)?;
        let (elev, yaw) = view(group);
        let rgba = render(&tris, &texs, view_basis(*up, *fwd, elev, yaw), SIZE).with_context(|| format!("{kind} {cid}: no triangles in {}", p.display()))?;
        let png = png_encode(SIZE, SIZE, &rgba);
        w.str(&format!("{kind}:{cid}"));
        w.u32(png.len() as u32);
        w.raw(&png);
        count += 1;
        total += png.len();
        println!("{kind:<5} {cid:<14} {group:<8} {:6} tris  view {elev:4.0}/{yaw:4.0}  png {:5} B  {:.1} s", tris.len(), png.len(), t1.elapsed().as_secs_f64());
    }
    let bin = data.join("skate_previews.bin");
    let nb = write_file(&bin, b"SKPV", count, &w.b)?;
    println!("wrote {count} images ({total} PNG bytes) -> {} ({nb} bytes); {:.1} s", bin.display(), t0.elapsed().as_secs_f64());
    prog.report(100.0, "card previews done");
    Ok(())
}
