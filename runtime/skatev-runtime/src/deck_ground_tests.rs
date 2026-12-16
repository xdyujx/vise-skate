// Written by worthlessnorms for GTA VI (vise-skate): board deck vs flat ground and moving plates (Apache-2.0, see NOTICE).
//! Sudden stops on flat ground with the deck on the world (WORLD_COLLISION 6, deck_coll_skating=1), offline
//! with the real Skate engine on the diag OBJs the stops wrote. Ignored: they need the converted Skate data
//! (SKATEV_DATA_ROOT):
//!   SKATEV_DATA_ROOT=<dir>\assets cargo test --release -p skatev-runtime --lib deck_ground -- --ignored --nocapture
//! deck_ground_explore: DOBJ=<diag obj> DR="x0,y0,x1,y1,speed,up,ticks;..." (GTA space: ride from (x0,y0) toward
//! (x1,y1) at `speed` m/s with an `up` m/s hop at tick 0), DWC=<mask> (default 6), DRV=1 prints every tick.
use bevy_math::Vec3;
use skate_host::bridge::{Controls, Session};


pub(crate) struct Ride {
    pub rows: Vec<String>,
    /// per tick: (state, horizontal deck speed m/s, deck position, Skate space)
    pub trace: Vec<(String, f32, Vec3)>,
    /// per tick: the solve's contacts (a board part's, normal B toward A, surface tag), Skate space
    pub contacts: Vec<Vec<(bool, [f32; 3], u32)>>,
}

/// Spawn on the ground at GTA (x0, y0) facing (x1, y1), settle, then one velocity change: `speed` toward (x1, y1) and
/// `up` upward (a hop), and ride `ticks` ticks without input.
pub(crate) fn ride(root: &std::path::Path, w: &crate::grind_rail_tests::World, dynamic: &[skate_host::bridge::DynTri], from: [f32; 2], to: [f32; 2], speed: f32, up: f32, ticks: u32, trick: u32, trick_at: u32, push: Option<(u32, f32)>) -> Ride {
    let ground = |x: f32, y: f32| -> f32 {
        // the highest triangle over (x, y), GTA space
        let mut best = f32::MIN;
        for t in &w.triangles {
            let g: Vec<Vec3> = t.iter().map(|p| crate::coords::from_skate(Vec3::from_array(*p))).collect();
            let (a, b, c) = (g[0], g[1], g[2]);
            let d = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
            if d.abs() < 1e-9 {
                continue;
            }
            let l0 = ((b.y - c.y) * (x - c.x) + (c.x - b.x) * (y - c.y)) / d;
            let l1 = ((c.y - a.y) * (x - c.x) + (a.x - c.x) * (y - c.y)) / d;
            let l2 = 1.0 - l0 - l1;
            if l0 >= -1e-4 && l1 >= -1e-4 && l2 >= -1e-4 {
                best = best.max(l0 * a.z + l1 * b.z + l2 * c.z);
            }
        }
        best
    };
    let start = Vec3::new(from[0], from[1], ground(from[0], from[1]) + 0.1);
    let dir_g = Vec3::new(to[0] - from[0], to[1] - from[1], 0.0).normalize();
    let dir = crate::coords::to_skate(dir_g);
    let heading = dir.x.atan2(dir.z);
    let spawn = crate::coords::to_skate(start).to_array();
    let mut s = Session::new_tagged(root, w.triangles.clone(), w.tags.clone(), w.rails.clone(), spawn, heading).unwrap();
    s.activate(spawn, heading).unwrap();
    if !dynamic.is_empty() {
        s.set_dynamic_surfaces(dynamic);
    }
    for _ in 0..30 {
        s.tick(Controls::default()).unwrap();
    }
    let mut r = Ride { rows: Vec::new(), trace: Vec::new(), contacts: Vec::new() };
    for t in 0..ticks {
        if t == 0 {
            s.queue_velocity_boost((dir * speed + Vec3::Y * up).to_array(), false);
        }
        if let Some((at, dy)) = push
            && at == t
        {
            s.queue_velocity_boost((Vec3::Y * dy).to_array(), false);
        }
        // right stick flick: down, then up (ollie), up-left (kickflip) or up-right (heelflip)
        let k = t.wrapping_sub(trick_at);
        let right = match (trick, k) {
            (1.., 0..6) => [0, -32767],
            (1, 6..10) => [0, 32767],
            (2, 6..10) => [-23000, 23000],
            (3, 6..10) => [23000, 23000],
            (4, 6..10) => [-32767, 0],
            (5, 6..10) => [32767, 0],
            (6, 6..10) => [-32767, 12000],
            _ => [0, 0],
        };
        if std::env::var_os("SKATEV_CONTACT_TRACE").is_some() {
            eprintln!("TICK {t}");
        }
        s.tick(Controls { right, ..Default::default() }).unwrap();
        let (dp, dq) = s.deck();
        let p = Vec3::from_array(dp);
        let q = bevy_math::Quat::from_array(dq);
        let v = s.pose().velocity;
        let h = v.x.hypot(v.z);
        let st = s.quirk_state().state;
        let g = crate::coords::from_skate(p);
        let (fwd, upv) = (q * Vec3::Z, q * Vec3::Y);
        r.rows.push(format!(
            "{t:3} {st:<22} deck gta ({:.2},{:.2},{:.3}) over ground {:+.3} v ({:+.2},{:+.2},{:+.2}) |h| {h:.2} pitch {:+.3} up.y {:+.3} {}",
            g.x, g.y, g.z, g.z - ground(g.x, g.y), v.x, v.y, v.z, fwd.y, upv.y, s.score().trick_id
        ));
        r.trace.push((st, h, p));
        r.contacts.push(s.solve_contacts());
    }
    r
}

/// The largest one-tick loss of horizontal deck speed while on the ground (m/s), and its tick.
pub(crate) fn worst_loss(r: &Ride) -> (f32, usize) {
    let mut worst = (0.0f32, 0usize);
    for i in 1..r.trace.len() {
        let loss = r.trace[i - 1].1 - r.trace[i].1;
        if r.trace[i].0.contains("Ground") && loss > worst.0 {
            worst = (loss, i);
        }
    }
    worst
}

#[test]
#[ignore = "needs SKATEV_DATA_ROOT and DOBJ"]
fn deck_ground_explore() {
    let root = crate::skate_data_root();
    let w = match std::env::var("DOBJ") {
        Ok(obj) => crate::grind_rail_tests::world_from_obj(&obj),
        Err(_) => {
            // the world-cache tiles around DAT="x,y" (GTA)
            let Some(tiles) = std::env::var_os("SKATEV_TILES") else { return eprintln!("DOBJ and SKATEV_TILES unset") };
            let at: Vec<f32> = std::env::var("DAT").unwrap().split(',').map(|x| x.parse().unwrap()).collect();
            let input = crate::bake_tests::area_input(std::path::Path::new(&tiles), [at[0], at[1]]);
            let mut cache = crate::reuse::AreaCache::default();
            let a = crate::world::build_area_reusing(Vec3::new(at[0], at[1], 5.0), input.iter().copied(), &mut cache);
            crate::grind_rail_tests::World { triangles: a.triangles, tags: a.tags, rails: a.rails }
        }
    };
    let mask: u32 = std::env::var("DWC").map_or(6, |m| m.parse().unwrap());
    let before = skate_host::bridge::WORLD_COLLISION.swap(mask, std::sync::atomic::Ordering::Relaxed);
    let verbose = std::env::var("DRV").is_ok();
    // DMAT="x,y,size,height,cells": a square host (dynamic) plate centred at GTA (x, y) on the ground there, its top
    // `height` m up, split into cells x cells quads, with four sides (Skate space, counterclockwise from outside)
    let dynamic = std::env::var("DMAT").map_or(Vec::new(), |m| {
        let f: Vec<f32> = m.split(',').map(|x| x.parse().unwrap()).collect();
        plate(&w, [f[0], f[1]], f[2], f[3], f[4] as usize)
    });
    for one in std::env::var("DR").unwrap().split(';') {
        let f: Vec<f32> = one.split(',').map(|x| x.parse().unwrap()).collect();
        let r = ride(&root, &w, &dynamic, [f[0], f[1]], [f[2], f[3]], f[4], f[5], f[6] as u32, f.get(7).map_or(0, |v| *v as u32), f.get(8).map_or(10, |v| *v as u32), f.get(10).map(|dy| (f[9] as u32, *dy)));
        let (loss, at) = worst_loss(&r);
        let end = r.trace.last().map_or(0.0, |t| t.1);
        println!("== mask {mask} {one}: worst ground loss {loss:.2} m/s at tick {at}, end speed {end:.2}");
        if verbose {
            for row in &r.rows {
                println!("{row}");
            }
        }
    }
    skate_host::bridge::WORLD_COLLISION.store(before, std::sync::atomic::Ordering::Relaxed);
}

/// The highest triangle of `w` over GTA (x, y) (GTA z), or f32::MIN.
pub(crate) fn ground_at(w: &crate::grind_rail_tests::World, x: f32, y: f32) -> f32 {
    let mut best = f32::MIN;
    for t in &w.triangles {
        let g: Vec<Vec3> = t.iter().map(|p| crate::coords::from_skate(Vec3::from_array(*p))).collect();
        let (a, b, c) = (g[0], g[1], g[2]);
        let d = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
        if d.abs() < 1e-9 {
            continue;
        }
        let l0 = ((b.y - c.y) * (x - c.x) + (c.x - b.x) * (y - c.y)) / d;
        let l1 = ((c.y - a.y) * (x - c.x) + (a.x - c.x) * (y - c.y)) / d;
        let l2 = 1.0 - l0 - l1;
        if l0 >= -1e-4 && l1 >= -1e-4 && l2 >= -1e-4 {
            best = best.max(l0 * a.z + l1 * b.z + l2 * c.z);
        }
    }
    best
}

/// A square box (GTA axis-aligned) as Skate-space triangles: top split into `cells` x `cells` quads, four sides down
/// to `base`. Outward winding (counterclockwise seen from outside).
pub(crate) fn plate_box(c: [f32; 2], size: f32, base: f32, top: f32, cells: usize) -> Vec<[[f32; 3]; 3]> {
    let s = |x: f32, y: f32, z: f32| crate::coords::to_skate(Vec3::new(x, y, z)).to_array();
    let (x0, y0, d) = (c[0] - size / 2.0, c[1] - size / 2.0, size / cells as f32);
    let mut out = Vec::new();
    for i in 0..cells {
        for j in 0..cells {
            let (xa, xb, ya, yb) = (x0 + i as f32 * d, x0 + (i + 1) as f32 * d, y0 + j as f32 * d, y0 + (j + 1) as f32 * d);
            // GTA z up, counterclockwise seen from above in GTA (x, y)
            out.push([s(xa, ya, top), s(xb, ya, top), s(xb, yb, top)]);
            out.push([s(xa, ya, top), s(xb, yb, top), s(xa, yb, top)]);
        }
    }
    let (x1, y1) = (x0 + size, y0 + size);
    let corners = [(x0, y0), (x1, y0), (x1, y1), (x0, y1)];
    for k in 0..4 {
        let (a, b) = (corners[k], corners[(k + 1) % 4]);
        out.push([s(a.0, a.1, base), s(b.0, b.1, base), s(b.0, b.1, top)]);
        out.push([s(a.0, a.1, base), s(b.0, b.1, top), s(a.0, a.1, top)]);
    }
    // the winding check: to_skate keeps handedness (x, z, -y), so GTA counterclockwise stays outward
    out
}

fn plate(w: &crate::grind_rail_tests::World, c: [f32; 2], size: f32, height: f32, cells: usize) -> Vec<skate_host::bridge::DynTri> {
    let g = ground_at(w, c[0], c[1]);
    let tris: Vec<_> = plate_box(c, size, g - 0.05, g + height, cells).into_iter().map(|t| (t, 7, 0)).collect();
    crate::dynamic::edged(&tris)
}

/// Packed surface of the moving plate in `flat_mesh_plate_has_no_lateral_contacts`: audio 1 (the static floor's is 0),
/// same physics, so the plate's contacts are told apart by their tag alone.
const PLATE_SURFACE: u32 = 1;

/// The flat_mesh_plate ride: a flat static floor (GTA z = 0) and a 2 m (along GTA y) x 1 m moving mesh plate of two
/// triangles, its top `top` m above the floor, centred at the origin, wound up, with the edge data the runtime gives a
/// model's mesh; the board rolls at 6 m/s along +y over it, with the deck on the world (mask 6).
fn plate_ride(root: &std::path::Path, top: f32) -> Ride {
    let s = |x: f32, y: f32, z: f32| crate::coords::to_skate(Vec3::new(x, y, z)).to_array();
    let l = 30.0;
    let w = crate::grind_rail_tests::World {
        triangles: vec![[s(-l, -l, 0.), s(l, -l, 0.), s(l, l, 0.)], [s(-l, -l, 0.), s(l, l, 0.), s(-l, l, 0.)]],
        tags: vec![0, 0],
        rails: Vec::new(),
    };
    let tag = 2 << 28 | 9 | crate::dynamic::DYNAMIC_TAG;
    let plate = crate::dynamic::edged(&[
        ([s(-0.5, -1., top), s(0.5, -1., top), s(0.5, 1., top)], tag, PLATE_SURFACE),
        ([s(-0.5, -1., top), s(0.5, 1., top), s(-0.5, 1., top)], tag, PLATE_SURFACE),
    ]);
    let before = skate_host::bridge::WORLD_COLLISION.swap(6, std::sync::atomic::Ordering::Relaxed);
    let r = ride(root, &w, &plate, [0.0, -4.0], [0.0, 4.0], 6.0, 0.0, 90, 0, u32::MAX, None);
    skate_host::bridge::WORLD_COLLISION.store(before, std::sync::atomic::Ordering::Relaxed);
    r
}

/// The deck's horizontal speed (m/s) at the last tick before the board reached the plate (its centre 1.5 m short of
/// the plate's near edge) and at the first tick after it left (1.5 m past the far edge), GTA y.
/// The second is 0 when the board never got past.
fn speed_across_plate(r: &Ride) -> (f32, f32) {
    speed_between(r, -2.5, 2.5)
}

/// The deck's horizontal speed (m/s) at the last tick with its GTA y under `from` and at the first one over `to` (0
/// when it never got there).
fn speed_between(r: &Ride, from: f32, to: f32) -> (f32, f32) {
    let y = |p: Vec3| crate::coords::from_skate(p).y;
    let before = r.trace.iter().rev().find(|t| y(t.2) < from).expect("the ride started before the plate").1;
    let after = r.trace.iter().find(|t| y(t.2) > to).map_or(0.0, |t| t.1);
    (before, after)
}

/// A mat on the ground: a flat static floor (GTA z = 0) with a 2 x 2 m opening (x -1..1,
/// y 0..2) that a moving mesh plate of two triangles fills, with the edge data the runtime gives a model's mesh: it
/// stands `crack` m short of the opening's edges along y, its top `rise` m above the floor. The board rolls at 6 m/s
/// along +y from the floor over the plate and back onto the floor, with the deck on the world (mask 6).
fn join_ride(root: &std::path::Path, crack: f32, rise: f32) -> Ride {
    let s = |x: f32, y: f32| crate::coords::to_skate(Vec3::new(x, y, 0.)).to_array();
    let rect = |x0: f32, y0: f32, x1: f32, y1: f32| [[s(x0, y0), s(x1, y0), s(x1, y1)], [s(x0, y0), s(x1, y1), s(x0, y1)]];
    let up = |t: [[f32; 3]; 3]| t.map(|v| [v[0], v[1] + rise, v[2]]);
    let l = 30.0;
    let triangles: Vec<_> = [rect(-l, -l, l, 0.), rect(-l, 2., l, l), rect(-l, 0., -1., 2.), rect(1., 0., l, 2.)].concat();
    let n = triangles.len();
    let w = crate::grind_rail_tests::World { triangles, tags: vec![0; n], rails: Vec::new() };
    let tag = 2 << 28 | 9 | crate::dynamic::DYNAMIC_TAG;
    let plate: Vec<_> = rect(-1., crack, 1., 2. - crack).into_iter().map(|t| (up(t), tag, PLATE_SURFACE)).collect();
    let before = skate_host::bridge::WORLD_COLLISION.swap(6, std::sync::atomic::Ordering::Relaxed);
    let r = ride(root, &w, &crate::dynamic::edged(&plate), [0.0, -4.0], [0.0, 6.0], 6.0, 0.0, 100, 0, u32::MAX, None);
    skate_host::bridge::WORLD_COLLISION.store(before, std::sync::atomic::Ordering::Relaxed);
    r
}

/// A moving mesh plate lying in an opening of the static floor (its edges on the floor's
/// edges: flush, 1.5 cm short of them, 5 mm proud) is no obstacle either way across: no board contact (with the plate
/// or the floor) leans sideways (a horizontal normal component above 0.3), and the board keeps its speed (less than 0.3
/// m/s lost) from 1.5 m before the plate to 1.5 m past it. Needs the converted Skate data (SKATEV_DATA_ROOT; fails
/// without it).
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn flush_plate_join_has_no_lateral_contacts() {
    let root = crate::skate_data_root();
    let _turn = crate::dynamic_exchange_tests::riding_mask_turn();
    for (crack, rise) in [(0.0, 0.0), (0.015, 0.0), (0.0, 0.005)] {
        let r = join_ride(&root, crack, rise);

        let touched_plate = r.contacts.iter().flatten().any(|c| c.0 && c.2 == PLATE_SURFACE);
        let lateral: Vec<(usize, u32, [f32; 3])> = r
            .contacts
            .iter()
            .enumerate()
            .flat_map(|(t, c)| c.iter().filter(|c| c.0 && c.1[0].hypot(c.1[2]) > 0.3).map(move |c| (t, c.2, c.1)))
            .collect();
        let (before, after) = speed_between(&r, -1.5, 3.5);
        assert!(touched_plate, "crack {crack} rise {rise}: the board never touched the plate");
        assert!(lateral.is_empty(), "crack {crack} rise {rise}: lateral board contacts (tick, surface, normal): {lateral:?}");
        assert!(before - after < 0.3, "crack {crack} rise {rise}: speed {before:.2} m/s before the plate, {after:.2} after");
    }
}

/// No "invisible obstacles on flat ground with the deck on": a moving mesh plate flush (within 1 cm) with flat static
/// ground is no obstacle. With its edge data (the seam between its two triangles internal, its open outer edges bent to
/// its face normal), no board contact with it leans sideways (a horizontal normal component above 0.3) and the board
/// keeps its speed across it (less than 0.3 m/s lost). Needs the converted Skate data (SKATEV_DATA_ROOT; fails
/// without it).
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn flat_mesh_plate_has_no_lateral_contacts() {
    let root = crate::skate_data_root();
    let _turn = crate::dynamic_exchange_tests::riding_mask_turn();
    // the plate's top 1 cm above the floor
    let r = plate_ride(&root, 0.01);

    let plate: Vec<(usize, [f32; 3])> = r
        .contacts
        .iter()
        .enumerate()
        .flat_map(|(t, c)| c.iter().filter(|c| c.0 && c.2 == PLATE_SURFACE).map(move |c| (t, c.1)))
        .collect();
    assert!(!plate.is_empty(), "the board never touched the plate");
    let lateral: Vec<_> = plate.iter().filter(|(_, n)| n[0].hypot(n[2]) > 0.3).collect();
    let (before, after) = speed_across_plate(&r);
    for (row, contacts) in r.rows.iter().zip(&r.contacts) {
        let on_plate: Vec<_> = contacts.iter().filter(|c| c.2 == PLATE_SURFACE).map(|c| (c.0, c.1.map(|x| (x * 100.0).round() / 100.0))).collect();
        println!("{row} plate contacts {on_plate:?}");
    }
    assert!(lateral.is_empty(), "lateral board contacts with the plate (tick, normal): {lateral:?}");
    assert!(before - after < 0.3, "speed {before:.2} m/s before the plate, {after:.2} after");
}
