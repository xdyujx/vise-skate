use super::arithmetic::{dot, scale, vector};
use super::separating_axis_candidates;

/// Verified GP dispatch IDs from mapped TU3 table 82FD5870. Cylinder (5) and
/// invalid (0) are outside the board primitive set and have no fallback here.
#[derive(Clone, Copy, Debug)]
pub enum PrimitiveKind {
    Sphere,
    Capsule,
    Triangle,
    Box,
}

/// Full single-direction GP interval callbacks: sphere82ADD800,
/// capsule82AD99C8, triangle82ADE3B8, box82AD8508. Output is the native48-byte
/// interval; the last16bytes are untouched. Radius/padding is handled by caller.
pub fn project_direction(
    gp: &[u32; 48],
    kind: PrimitiveKind,
    direction: [u32; 4],
    output: &mut [u32; 12],
) {
    project(gp, kind, direction, output, false);
}

/// Full batch GP callbacks: sphere82ADD820, capsule82AD9A88,
/// triangle82ADE400, box82AD86B0. Box batch scales the axes *before* dot products;
/// its single callback scales the dot products instead. Preserve that difference.
pub fn project_directions(
    gp: &[u32; 48],
    kind: PrimitiveKind,
    directions: &[[u32; 4]],
    output: &mut [[u32; 12]],
) {
    assert!(output.len() >= directions.len());
    for (&direction, interval) in directions.iter().zip(output) {
        project(gp, kind, direction, interval, true);
    }
}

fn project(
    gp: &[u32; 48],
    kind: PrimitiveKind,
    direction: [u32; 4],
    output: &mut [u32; 12],
    batch: bool,
) {
    let direction = vector(&direction, 0);
    let center = dot(vector(gp, 0), direction);
    let (min, max) = match kind {
        PrimitiveKind::Sphere => (center, center),
        PrimitiveKind::Capsule => {
            let radius = dot(vector(gp, 16), direction).abs() * f32::from_bits(gp[28]);
            (center - radius, center + radius)
        }
        PrimitiveKind::Triangle => {
            let second = dot(vector(gp, 8), direction);
            let third = dot(vector(gp, 12), direction);
            // VMX min/max select the second operand on unordered or equal.
            let min = if center < second { center } else { second };
            let max = if center > second { center } else { second };
            (
                if min < third { min } else { third },
                if max > third { max } else { third },
            )
        }
        PrimitiveKind::Box => {
            let extent: [f32; 3] = std::array::from_fn(|i| {
                let axis = vector(gp, 4 + i * 4);
                let half = f32::from_bits(gp[28 + i]);
                if batch {
                    dot(scale(axis, half), direction).abs()
                } else {
                    (dot(axis, direction) * half).abs()
                }
            });
            let radius = (extent[0] + extent[1]) + extent[2];
            (center - radius, center + radius)
        }
    };
    output[..4].fill(min.to_bits());
    output[4..8].fill(max.to_bits());
}

/// Complete generic82ACF070 plus recovered GP batch callbacks for board shapes.
/// Specialized triangle/box82ACF950 and box/box82ACF448 dispatch entries must
/// still be selected by the caller; this function is only the generic entry.
/// Returns (broadcast separation, oriented four-lane axis).
pub fn best_separating_direction(
    a: &[u32; 48],
    a_kind: PrimitiveKind,
    b: &[u32; 48],
    b_kind: PrimitiveKind,
) -> ([u32; 4], [u32; 4]) {
    best_until(a, a_kind, b, b_kind, f32::INFINITY)
}

// Preserve the batch projection rules and strict tie-breaking. Once best
// exceeds the world contact limit the pair will unconditionally be rejected.
pub(super) fn best_until(
    a: &[u32; 48],
    a_kind: PrimitiveKind,
    b: &[u32; 48],
    b_kind: PrimitiveKind,
    limit: f32,
) -> ([u32; 4], [u32; 4]) {
    let mut directions = [[0; 4]; 16];
    let mut count = separating_axis_candidates(a, b, &mut directions);
    if count == 0 {
        directions[0] = [0, 0, 1.0f32.to_bits(), 0];
        count = 1;
    }
    let mut ai = [0; 12];
    let mut bi = [0; 12];
    let mut selected = 0;
    let mut best = 0.0;
    let mut flip = false;
    for (index, &axis) in directions[..count].iter().enumerate() {
        project(a, a_kind, axis, &mut ai, true);
        project(b, b_kind, axis, &mut bi, true);
        let forward = f32::from_bits(ai[0]) - f32::from_bits(bi[4]);
        let reverse = f32::from_bits(bi[0]) - f32::from_bits(ai[4]);
        // fcmpu followed by ble (!gt): unordered selects reverse without flip.
        let (separation, reversed) = if forward > reverse {
            (forward, true)
        } else {
            (reverse, false)
        };
        if index == 0 || separation > best {
            best = separation;
            selected = index;
            flip = reversed;
            if best > limit {
                break;
            }
        }
    }
    let mut normal = directions[selected];
    if flip {
        normal.iter_mut().for_each(|v| *v ^= 0x8000_0000);
    }
    ([best.to_bits(); 4], normal)
}
