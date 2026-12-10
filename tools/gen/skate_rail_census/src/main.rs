//! skate_rail_census <tris.bin> [--area]
//!
//! tris.bin: packed records of 9 f32 (a, b, c: GTA metres, Z up) + u32 material (vise-skate SvHostTri layout, 40
//! bytes). Prints the SkateV runtime's rail census and every rail as `RAIL x,y,z x,y,z ...` (GTA metres), exactly as
//! `rails::find_metres` (the runtime's host-world path) finds them. `--area` also runs the full area build
//! (`world::build_area_materials`: ply filters, bevels) and lists the material-55 triangles (vise-skate rail boxes)
//! it drops as `DROPPED i (x, y, z)`.
use bevy_math::Vec3;
use std::io::Read;

fn main() {
    let mut args = std::env::args().skip(1);
    let path = args.next().expect("usage: skate_rail_census <tris.bin> [--area]");
    let area = args.any(|a| a == "--area");
    let mut b = Vec::new();
    std::fs::File::open(&path).expect("open").read_to_end(&mut b).expect("read");
    let n = b.len() / 40;
    let f = |o: usize| f32::from_le_bytes(b[o..o + 4].try_into().unwrap());
    let mut tris = Vec::with_capacity(n);
    let mut mats = Vec::with_capacity(n);
    for i in 0..n {
        let o = i * 40;
        tris.push([
            Vec3::new(f(o), f(o + 4), f(o + 8)),
            Vec3::new(f(o + 12), f(o + 16), f(o + 20)),
            Vec3::new(f(o + 24), f(o + 28), f(o + 32)),
        ]);
        mats.push(u32::from_le_bytes(b[o + 36..o + 40].try_into().unwrap()));
    }
    let (rails, census) = SkateVRuntime::rails::find_metres(&tris);
    println!("census {} triangles: {:?}", n, census);
    for r in &rails {
        let s: Vec<String> = r.iter().map(|p| format!("{:.4},{:.4},{:.4}", p.x, p.y, p.z)).collect();
        println!("RAIL {}", s.join(" "));
    }
    if !area {
        return;
    }
    let c = tris.iter().fold(Vec3::ZERO, |a, t| a + t[0]) / n.max(1) as f32;
    let built = SkateVRuntime::world::build_area_materials(
        c,
        tris.iter().zip(&mats).map(|(t, &m)| (t.map(|v| v.to_array()), m as u8)),
    );
    let key = |v: Vec3| ((v.x * 200.).round() as i64, (v.y * 200.).round() as i64, (v.z * 200.).round() as i64);
    let kept: std::collections::HashSet<_> = built
        .triangles
        .iter()
        .map(|t| {
            let g: Vec<Vec3> = t.iter().map(|v| SkateVRuntime::coords::from_skate(Vec3::from_array(*v))).collect();
            key((g[0] + g[1] + g[2]) / 3.0)
        })
        .collect();
    for (i, t) in tris.iter().enumerate() {
        let cen = (t[0] + t[1] + t[2]) / 3.0;
        if mats[i] == 55 && !kept.contains(&key(cen)) {
            println!("DROPPED {} ({:.2}, {:.2}, {:.2})", i, cen.x, cen.y, cen.z);
        }
    }
    println!("area: {} triangles in, {} out, {} rails", n, built.triangles.len(), built.rails.len());
}
