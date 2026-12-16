// Written by worthlessnorms for GTA VI (vise-skate): prop edge data vs the static map's (Apache-2.0, see NOTICE).
//! `svwc::prop_model` ports the static map's edge convention (svwc must build
//! without the engine), so a prop's mesh gets the same edge cosines and triangle flags as the same triangles in the
//! static map. The static side runs Skate's own build (`skate_host::bridge::imported_edge_data`) on the triangles in
//! Skate space, as the area build feeds them (`world.rs`, `coords::to_skate`).
use bevy_math::Vec3;
use svwc::bounds::{shapes, V3};

/// Edge cosines and flags per triangle: (prop translation, static map).
fn both(tris: &[[V3; 3]]) -> (Vec<([f32; 3], u32)>, Vec<([f32; 3], u32)>) {
    let model = svwc::prop_model::build_prop_model(vec![], tris.iter().map(|&t| (t, 0)).collect());
    let prop = model.mesh.iter().map(|t| (t.edge_cos, u32::from(t.flags))).collect();
    let skate = tris.iter().map(|t| t.map(|p| crate::coords::to_skate(Vec3::from_array(p)).to_array())).collect();
    (prop, skate_host::bridge::imported_edge_data(skate).unwrap())
}

fn assert_same(tris: &[[V3; 3]]) {
    let (prop, skate) = both(tris);
    assert_eq!(prop.len(), skate.len());
    for (i, ((pc, pf), (sc, sf))) in prop.iter().zip(&skate).enumerate() {
        assert!((0..3).all(|e| (pc[e] - sc[e]).abs() <= 1e-6), "triangle {i}: cosines {pc:?} vs static {sc:?}");
        assert_eq!(pf, sf, "triangle {i}: flags {pf:#x} vs static {sf:#x}");
    }
}

#[test]
fn flat_quad_edges_match_the_static_map() {
    // Arrange: a 1 m square in two triangles.
    let tris = [
        [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [1.0, 1.0, 0.0]],
        [[0.0, 0.0, 0.0], [1.0, 1.0, 0.0], [0.0, 1.0, 0.0]],
    ];

    // Act + Assert
    assert_same(&tris);
}

#[test]
fn right_angle_ledge_edges_match_the_static_map() {
    // a top face meeting a front face at a 90° convex edge.
    let tris = [
        [[0.0, 0.0, 1.0], [1.0, 0.0, 1.0], [1.0, 1.0, 1.0]],
        [[0.0, 0.0, 1.0], [1.0, 1.0, 1.0], [0.0, 1.0, 1.0]],
        [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [1.0, 0.0, 1.0]],
        [[0.0, 0.0, 0.0], [1.0, 0.0, 1.0], [0.0, 0.0, 1.0]],
    ];

    assert_same(&tris);
}

#[test]
fn inside_corner_edges_match_the_static_map() {
    // a floor (z = 0, y >= 0) meeting a wall rising at y = 0 and facing +Y: a 90° concave edge.
    let tris = [
        [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [1.0, 1.0, 0.0]],
        [[0.0, 0.0, 0.0], [1.0, 1.0, 0.0], [0.0, 1.0, 0.0]],
        [[0.0, 0.0, 0.0], [0.0, 0.0, 1.0], [1.0, 0.0, 1.0]],
        [[0.0, 0.0, 0.0], [1.0, 0.0, 1.0], [1.0, 0.0, 0.0]],
    ];

    assert_same(&tris);
}

#[test]
fn fin_on_flat_quad_edges_match_the_static_map() {
    // a vertical fin standing on the quad's diagonal: three faces share that edge, and the quad's triangles
    // must pair with each other (the most coplanar neighbour), not with the fin.
    let tris = [
        [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [1.0, 1.0, 0.0]],
        [[0.0, 0.0, 0.0], [1.0, 1.0, 0.0], [0.0, 1.0, 0.0]],
        [[0.0, 0.0, 0.0], [1.0, 1.0, 0.0], [0.5, 0.5, 1.0]],
    ];

    assert_same(&tris);
}

#[test]
fn tied_fins_edges_match_the_static_map() {
    // one floor triangle whose diagonal carries a fin up and a fin down, both at exactly 90° to it: a tie
    // between equally coplanar neighbours, which the static map breaks towards the last face.
    let tris = [
        [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [1.0, 1.0, 0.0]],
        [[0.0, 0.0, 0.0], [1.0, 1.0, 0.0], [0.5, 0.5, 1.0]],
        [[0.0, 0.0, 0.0], [1.0, 1.0, 0.0], [0.5, 0.5, -1.0]],
    ];

    assert_same(&tris);
}

#[test]
fn vertices_inside_the_weld_edges_match_the_static_map() {
    // a folded quad whose second triangle's copy of the shared corner sits 0.4 mm off the first's, inside the
    // 1 mm weld, so the two still pair across the fold.
    let tris = [
        [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [1.0, 1.0, 0.0]],
        [[0.0, 0.0, 0.0], [1.0004, 1.0, 0.0], [0.0, 1.0, 0.3]],
    ];

    let (prop, _) = both(&tris);
    assert!(prop[0].0[2] < 0.99, "the fold pairs: {prop:?}");
    assert_same(&tris);
}

#[test]
fn closed_box_edges_match_the_static_map() {
    // an outward-wound 1×2×3 box (Skate's own shape helper, 12 triangles).
    let (lo, hi) = ([2.0, 3.0, 4.0], [3.0, 5.0, 7.0]);
    let mut tris = Vec::new();
    shapes::box_from_corners([lo, [hi[0], hi[1], lo[2]], [hi[0], lo[1], hi[2]], [lo[0], hi[1], hi[2]]], &mut tris);

    assert_same(&tris);
}
