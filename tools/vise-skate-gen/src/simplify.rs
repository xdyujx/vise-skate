//! Coplanar merge: a port of gen_skate_park_prebake.simplify / retri / ear_clip (Python is the reference; the retri
//! start is canonical there since 2026-12-09: the smallest boundary vertex id). Edge-connected regions of triangles
//! whose normals agree within 0.26 deg and whose corners lie within 2 mm of the seed plane, and whose boundary is one
//! simple loop, are re-triangulated from the loop with collinear points dropped (ear clipping, area checked).

use crate::pymath::{py_hypot, py_max, py_round, NeumaierSum};
use crate::zbn::{cross, dot, norm, sub, V3};
use std::collections::{HashMap, HashSet};

type N4 = Option<[f64; 4]>;

fn tri_normal(a: V3, b: V3, c: V3) -> N4 {
    let n = cross(sub(b, a), sub(c, a));
    let l = dot(n, n).sqrt();
    if l > 1e-12 {
        Some([n[0] / l, n[1] / l, n[2] / l, l * 0.5])
    } else {
        None
    }
}

/// simplify(tris) -> the new triangle list (vertices are the first float seen for each millimetre key).
pub fn simplify(tris: &[[V3; 3]]) -> Vec<[V3; 3]> {
    let mut vid: HashMap<(i64, i64, i64), u32> = HashMap::with_capacity(tris.len());
    let mut verts: Vec<V3> = Vec::with_capacity(tris.len());
    let mut t_: Vec<[u32; 3]> = Vec::with_capacity(tris.len());
    for t in tris {
        let mut ids = [0u32; 3];
        for (k, p) in t.iter().enumerate() {
            let key = (
                py_round(p[0] * 1000.0).unwrap_or(i64::MIN),
                py_round(p[1] * 1000.0).unwrap_or(i64::MIN),
                py_round(p[2] * 1000.0).unwrap_or(i64::MIN),
            );
            let id = *vid.entry(key).or_insert_with(|| {
                verts.push(*p);
                (verts.len() - 1) as u32
            });
            ids[k] = id;
        }
        if ids[0] != ids[1] && ids[1] != ids[2] && ids[0] != ids[2] {
            t_.push(ids);
        }
    }
    let tt = t_;
    let nn: Vec<N4> = tt.iter().map(|t| tri_normal(verts[t[0] as usize], verts[t[1] as usize], verts[t[2] as usize])).collect();
    let mut edges: HashMap<(u32, u32), Vec<u32>> = HashMap::with_capacity(tt.len() * 2);
    for (i, t) in tt.iter().enumerate() {
        for k in 0..3 {
            let (a, b) = (t[k], t[(k + 1) % 3]);
            edges.entry((a.min(b), a.max(b))).or_default().push(i as u32);
        }
    }
    let mut region = vec![-1i64; tt.len()];
    let mut out: Vec<[u32; 3]> = Vec::with_capacity(tt.len());
    let mut stack: Vec<u32> = Vec::new();
    for s in 0..tt.len() {
        if region[s] != -1 || nn[s].is_none() {
            continue;
        }
        let n0 = nn[s].unwrap();
        let n03 = [n0[0], n0[1], n0[2]];
        let d0 = dot(n03, verts[tt[s][0] as usize]);
        let mut reg = vec![s as u32];
        stack.clear();
        stack.push(s as u32);
        region[s] = s as i64;
        while let Some(i) = stack.pop() {
            let t = tt[i as usize];
            for k in 0..3 {
                let (a, b) = (t[k], t[(k + 1) % 3]);
                for &j in &edges[&(a.min(b), a.max(b))] {
                    let ju = j as usize;
                    if region[ju] != -1 {
                        continue;
                    }
                    let Some(nj) = nn[ju] else { continue };
                    if dot([nj[0], nj[1], nj[2]], n03) < 0.99999 {
                        continue;
                    }
                    if tt[ju].iter().any(|&v| (dot(n03, verts[v as usize]) - d0).abs() > 0.002) {
                        continue;
                    }
                    region[ju] = s as i64;
                    reg.push(j);
                    stack.push(j);
                }
            }
        }
        if reg.len() < 3 {
            out.extend(reg.iter().map(|&i| tt[i as usize]));
            continue;
        }
        match retri(&reg, &tt, &verts, n03) {
            None => out.extend(reg.iter().map(|&i| tt[i as usize])),
            Some(new) => out.extend(new),
        }
    }
    out.iter().map(|t| [verts[t[0] as usize], verts[t[1] as usize], verts[t[2] as usize]]).collect()
}

fn retri(reg: &[u32], tt: &[[u32; 3]], verts: &[V3], n: V3) -> Option<Vec<[u32; 3]>> {
    let mut directed: HashSet<(u32, u32)> = HashSet::with_capacity(reg.len() * 3);
    for &i in reg {
        let t = tt[i as usize];
        for k in 0..3 {
            directed.insert((t[k], t[(k + 1) % 3]));
        }
    }
    let mut nxt: HashMap<u32, u32> = HashMap::new();
    for &(a, b) in &directed {
        if !directed.contains(&(b, a)) {
            if nxt.contains_key(&a) {
                return None; // non-manifold boundary vertex
            }
            nxt.insert(a, b);
        }
    }
    if nxt.is_empty() {
        return None;
    }
    let start = *nxt.keys().min().unwrap();
    let mut lp = vec![start];
    let mut v = nxt[&start];
    while v != start {
        lp.push(v);
        if lp.len() > nxt.len() || !nxt.contains_key(&v) {
            return None;
        }
        v = nxt[&v];
    }
    if lp.len() != nxt.len() {
        return None; // holes
    }
    let u = norm(cross(n, if n[2].abs() < 0.9 { [0.0, 0.0, 1.0] } else { [1.0, 0.0, 0.0] }));
    let w = cross(n, u);
    let p: HashMap<u32, (f64, f64)> = lp.iter().map(|&i| (i, (dot(verts[i as usize], u), dot(verts[i as usize], w)))).collect();
    // drop collinear points
    let mut changed = true;
    while changed && lp.len() > 3 {
        changed = false;
        let m = lp.len();
        for k in 0..m {
            let a = p[&lp[(k + m - 1) % m]];
            let b = p[&lp[k]];
            let c = p[&lp[(k + 1) % m]];
            let ab = (b.0 - a.0, b.1 - a.1);
            let bc = (c.0 - b.0, c.1 - b.1);
            let cr = ab.0 * bc.1 - ab.1 * bc.0;
            let (la, lb) = (py_hypot(ab.0, ab.1), py_hypot(bc.0, bc.1));
            if la < 1e-9 || lb < 1e-9 || (cr.abs() < 1e-5 * la * lb && ab.0 * bc.0 + ab.1 * bc.1 > 0.0) {
                lp.remove(k);
                changed = true;
                break;
            }
        }
    }
    let mut area_old = NeumaierSum::new();
    for &i in reg {
        let t = tt[i as usize];
        area_old.add(tri_normal(verts[t[0] as usize], verts[t[1] as usize], verts[t[2] as usize]).unwrap()[3]);
    }
    let area_old = area_old.value();
    let mut sa = 0.0f64;
    let m = lp.len();
    for k in 0..m {
        let (a, b) = (p[&lp[k]], p[&lp[(k + 1) % m]]);
        sa += a.0 * b.1 - b.0 * a.1;
    }
    if sa <= 0.0 || (sa * 0.5 - area_old).abs() > py_max(1e-4, 1e-3 * area_old) {
        return None;
    }
    let tris = ear_clip(&lp, &p)?;
    if tris.len() >= reg.len() {
        return None;
    }
    let mut area_new = NeumaierSum::new();
    for t in &tris {
        if let Some(nv) = tri_normal(verts[t[0] as usize], verts[t[1] as usize], verts[t[2] as usize]) {
            area_new.add(nv[3]);
        }
    }
    if (area_new.value() - area_old).abs() > py_max(1e-4, 1e-3 * area_old) {
        return None;
    }
    Some(tris)
}

#[inline]
fn cross2(o: (f64, f64), a: (f64, f64), b: (f64, f64)) -> f64 {
    (a.0 - o.0) * (b.1 - o.1) - (a.1 - o.1) * (b.0 - o.0)
}

fn ear_clip(lp: &[u32], p: &HashMap<u32, (f64, f64)>) -> Option<Vec<[u32; 3]>> {
    let mut idx: Vec<u32> = lp.to_vec();
    let pts: Vec<(f64, f64)> = idx.iter().map(|i| p[i]).collect();
    let mut pv: Vec<(f64, f64)> = pts;
    let mut out = Vec::with_capacity(idx.len());
    let mut guard = 0;
    while idx.len() > 3 {
        guard += 1;
        if guard > 20000 {
            return None;
        }
        let n = idx.len();
        let mut found = false;
        for k in 0..n {
            let (k0, k2) = ((k + n - 1) % n, (k + 1) % n);
            let (i0, i1, i2) = (idx[k0], idx[k], idx[k2]);
            let (a, b, c) = (pv[k0], pv[k], pv[k2]);
            if cross2(a, b, c) <= 1e-12 {
                continue;
            }
            let mut ok = true;
            for (jj, &j) in idx.iter().enumerate() {
                if j == i0 || j == i1 || j == i2 {
                    continue;
                }
                let q = pv[jj];
                if cross2(a, b, q) >= -1e-12 && cross2(b, c, q) >= -1e-12 && cross2(c, a, q) >= -1e-12 {
                    ok = false;
                    break;
                }
            }
            if ok {
                out.push([i0, i1, i2]);
                idx.remove(k);
                pv.remove(k);
                found = true;
                break;
            }
        }
        if !found {
            return None;
        }
    }
    if idx.len() < 3 {
        return None; // (Python would fail on this region; never seen)
    }
    out.push([idx[0], idx[1], idx[2]]);
    Some(out)
}
