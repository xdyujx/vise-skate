//! GTA VI (1.0.2.1) static collision bounds (.zbn, phBound tree in the decoded resource's virtual block), a port of
//! tools/gen/zbn.py + the `walk` / `prism_tris` of gen_skate_world_cache.py. Layout: zbn.py's docstring and
//! code/brain/world/notes/2026-12-08-zbn-bounds-format.md. Every float operation keeps the Python evaluation order so the
//! triangles come out bit-identical.

pub type V3 = [f64; 3];
/// 4 columns (x axis, y axis, z axis, translation); None = identity.
pub type Mat = Option<[V3; 4]>;

pub const BASE: u64 = 0x5000_0000;
pub const T_COMPOSITE: u8 = 6;
pub const T_BVH: u8 = 5;
pub const T_GEOM: u8 = 4;
pub const T_BOX: u8 = 3;
pub const P_TRI: u8 = 0;
pub const P_SPHERE: u8 = 1;
pub const P_CAPSULE: u8 = 2;
pub const P_BOX: u8 = 3;
pub const P_CYLINDER: u8 = 4;
pub const ROUND: [u8; 6] = [0, 1, 2, 9, 13, 14];

/// A read past the buffer or a pointer outside the virtual block (Python: struct.error / IndexError / ValueError).
#[derive(Debug)]
pub struct Bad;
pub type R<T> = Result<T, Bad>;

#[inline]
pub fn u8_at(b: &[u8], o: usize) -> R<u8> {
    b.get(o).copied().ok_or(Bad)
}
#[inline]
pub fn u16_at(b: &[u8], o: usize) -> R<u16> {
    Ok(u16::from_le_bytes(b.get(o..o + 2).ok_or(Bad)?.try_into().unwrap()))
}
#[inline]
pub fn u32_at(b: &[u8], o: usize) -> R<u32> {
    Ok(u32::from_le_bytes(b.get(o..o + 4).ok_or(Bad)?.try_into().unwrap()))
}
#[inline]
pub fn u64_at(b: &[u8], o: usize) -> R<u64> {
    Ok(u64::from_le_bytes(b.get(o..o + 8).ok_or(Bad)?.try_into().unwrap()))
}
#[inline]
pub fn f32_at(b: &[u8], o: usize) -> R<f64> {
    Ok(f32::from_le_bytes(b.get(o..o + 4).ok_or(Bad)?.try_into().unwrap()) as f64)
}
#[inline]
pub fn vec3_at(b: &[u8], o: usize) -> R<V3> {
    Ok([f32_at(b, o)?, f32_at(b, o + 4)?, f32_at(b, o + 8)?])
}
/// Pointer field: None for 0, an offset into b, or Bad outside [BASE, BASE + len).
#[inline]
pub fn ptr_at(b: &[u8], o: usize) -> R<Option<usize>> {
    let p = u64_at(b, o)?;
    if p == 0 {
        return Ok(None);
    }
    if !(BASE <= p && p < BASE + b.len() as u64) {
        return Err(Bad);
    }
    Ok(Some((p - BASE) as usize))
}

// ---- vector helpers (zbn.py) ----
#[inline]
pub fn sub(a: V3, b: V3) -> V3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
#[inline]
pub fn add(a: V3, b: V3) -> V3 {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}
#[inline]
pub fn mulv(a: V3, s: f64) -> V3 {
    [a[0] * s, a[1] * s, a[2] * s]
}
#[inline]
pub fn cross(a: V3, b: V3) -> V3 {
    [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}
#[inline]
pub fn dot(a: V3, b: V3) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
#[inline]
pub fn norm(a: V3) -> V3 {
    let l = dot(a, a).sqrt();
    if l > 1e-12 {
        [a[0] / l, a[1] / l, a[2] / l]
    } else {
        [0.0, 0.0, 1.0]
    }
}
#[inline]
pub fn xf(m: &Mat, p: V3) -> V3 {
    match m {
        None => p,
        Some(m) => [
            m[0][0] * p[0] + m[1][0] * p[1] + m[2][0] * p[2] + m[3][0],
            m[0][1] * p[0] + m[1][1] * p[1] + m[2][1] * p[2] + m[3][1],
            m[0][2] * p[0] + m[1][2] * p[1] + m[2][2] * p[2] + m[3][2],
        ],
    }
}
/// a after b (zbn._mul).
pub fn mul(a: &Mat, b: &Mat) -> Mat {
    let Some(am) = a else { return *b };
    let Some(bm) = b else { return *a };
    let mut cols = [[0.0; 3]; 4];
    for i in 0..3 {
        let c = xf(a, bm[i]);
        cols[i] = [c[0] - am[3][0], c[1] - am[3][1], c[2] - am[3][2]];
    }
    cols[3] = xf(a, bm[3]);
    Some(cols)
}

/// cos / sin of 2 pi i / sides, computed at run time with the C library (the same ucrt functions CPython calls).
fn ring_trig(sides: usize) -> Vec<(f64, f64)> {
    (0..sides)
        .map(|i| {
            let a = std::hint::black_box(2.0 * std::f64::consts::PI * (i as f64) / (sides as f64));
            (std::hint::black_box(a).cos(), std::hint::black_box(a).sin())
        })
        .collect()
}

thread_local! {
    static TRIG6: Vec<(f64, f64)> = ring_trig(6);
}

pub type Tri = [V3; 3];

fn out_tri(tris: &mut Vec<Tri>, t: Tri, mid: V3) {
    let n = cross(sub(t[1], t[0]), sub(t[2], t[0]));
    let m = mulv(add(add(t[0], t[1]), t[2]), 1.0 / 3.0);
    if dot(n, sub(m, mid)) >= 0.0 {
        tris.push(t);
    } else {
        tris.push([t[0], t[2], t[1]]);
    }
}

/// gen_skate_world_cache.prism_tris: a 6-gon prism p0 -> p1 of radius r, caps as fans, wound outward.
pub fn prism_tris(p0: V3, p1: V3, r: f64, tris: &mut Vec<Tri>) {
    const SIDES: usize = 6;
    let mut ax = sub(p1, p0);
    if dot(ax, ax).sqrt() < 1e-6 {
        ax = [0.0, 0.0, 1.0];
    }
    let w = norm(ax);
    let u = norm(cross(w, if w[2].abs() < 0.9 { [0.0, 0.0, 1.0] } else { [1.0, 0.0, 0.0] }));
    let v = cross(w, u);
    let ring: Vec<V3> = TRIG6.with(|t| t.iter().map(|&(c, s)| add(mulv(u, c * r), mulv(v, s * r))).collect());
    let a: Vec<V3> = ring.iter().map(|&q| add(p0, q)).collect();
    let b: Vec<V3> = ring.iter().map(|&q| add(p1, q)).collect();
    let mid = mulv(add(p0, p1), 0.5);
    for i in 0..SIDES {
        let j = (i + 1) % SIDES;
        out_tri(tris, [a[i], a[j], b[j]], mid);
        out_tri(tris, [a[i], b[j], b[i]], mid);
    }
    for i in 1..SIDES - 1 {
        out_tri(tris, [a[0], a[i], a[i + 1]], mid);
        out_tri(tris, [b[0], b[i], b[i + 1]], mid);
    }
}

/// zbn.box_tris: 12 triangles of a box given by four mutually non-adjacent corners.
pub fn box_tris(v: [V3; 4], tris: &mut Vec<Tri>) {
    let c = mulv(add(add(v[0], v[1]), add(v[2], v[3])), 0.25);
    let r: Vec<V3> = v.iter().map(|&x| sub(mulv(c, 2.0), x)).collect();
    for i in 0..4 {
        for j in i + 1..4 {
            let ks: Vec<usize> = (0..4).filter(|&k| k != i && k != j).collect();
            let q = [v[i], r[ks[0]], v[j], r[ks[1]]];
            out_tri(tris, [q[0], q[1], q[2]], c);
            out_tri(tris, [q[0], q[2], q[3]], c);
        }
    }
}

/// zbn.quat_matrix: world-from-local of a rotation quaternion (x, y, z, w), position and scale.
pub fn quat_matrix(q: [f64; 4], pos: V3, scale: V3) -> [V3; 4] {
    let [x, y, z, w] = q;
    let cols = [
        [1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y + z * w), 2.0 * (x * z - y * w)],
        [2.0 * (x * y - z * w), 1.0 - 2.0 * (x * x + z * z), 2.0 * (y * z + x * w)],
        [2.0 * (x * z + y * w), 2.0 * (y * z - x * w), 1.0 - 2.0 * (x * x + y * y)],
    ];
    let mut out = [[0.0; 3]; 4];
    for i in 0..3 {
        for k in 0..3 {
            out[i][k] = cols[i][k] * scale[i];
        }
    }
    out[3] = pos;
    out
}

/// zbn.find_embedded: offsets of phBound composites in a drawable / fragment (virtual block `virt` bytes). Err = a
/// read Python makes unguarded (IndexError: the caller treats the file as having no bound).
pub fn find_embedded(b: &[u8], virt: usize) -> R<Vec<usize>> {
    let mut roots = Vec::new();
    let end = virt.saturating_sub(0xB0);
    let mut o = 0usize;
    while o < end {
        let here = o;
        o += 16;
        if u8_at(b, here + 0x10)? != T_COMPOSITE || b.get(here + 0x12..here + 0x14) != Some(&[0u8, 0u8][..]) {
            continue;
        }
        // Python's try block: ValueError / struct.error (Err here) -> next candidate; an IndexError on a kid's type
        // byte is not caught there (Uncaught: the whole file has no bound)
        enum C {
            Root,
            Skip,
            Uncaught,
        }
        let r: Result<C, Bad> = (|| {
            let n = u16_at(b, here + 0x9A)? as usize;
            let mx = u16_at(b, here + 0x98)? as usize;
            if !(0 < n && n <= mx && mx <= 4096) {
                return Ok(C::Skip);
            }
            let Some(arr) = ptr_at(b, here + 0x70)? else { return Ok(C::Skip) };
            if arr + 8 * n > virt {
                return Ok(C::Skip);
            }
            let mut kids = Vec::with_capacity(n);
            for i in 0..n {
                kids.push(ptr_at(b, arr + 8 * i)?);
            }
            for k in kids.into_iter().flatten() {
                if k >= virt {
                    return Ok(C::Skip);
                }
                let Some(&t) = b.get(k + 0x10) else { return Ok(C::Uncaught) };
                if !(t == T_BOX || t == T_GEOM || t == T_BVH || t == T_COMPOSITE || ROUND.contains(&t)) {
                    return Ok(C::Skip);
                }
            }
            let bmn = vec3_at(b, here + 0x30)?;
            let bmx = vec3_at(b, here + 0x20)?;
            if !bmn.iter().chain(bmx.iter()).all(|v| v.abs() < 1e5) || (0..3).any(|k| bmx[k] < bmn[k]) {
                return Ok(C::Skip);
            }
            Ok(C::Root)
        })();
        match r {
            Ok(C::Root) => roots.push(here),
            Ok(C::Uncaught) => return Err(Bad),
            Ok(C::Skip) | Err(_) => {}
        }
    }
    Ok(roots)
}
