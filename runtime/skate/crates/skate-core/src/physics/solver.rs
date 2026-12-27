//! Shared TU3 constraint iteration (`0x82AE27D0`).
//!
//! Constraint families must exchange reactions on every pass. Solving each
//! family to completion independently changes the physical result.
use super::{
    contact_solver::RetailContactJacobian, drive_solver::RetailDriveRows,
    joint_solver::RetailJointJacobian, rigid_body::RetailReactionCorrections,
};
mod contact;
pub mod contact_build;
mod drive;
mod joint;
pub mod packed;
mod packing;

pub(crate) fn compile_contact(record: &mut [u32; 64], time_step: f32) {
    contact_build::build(record, time_step);
}

pub(crate) fn solve_joint_record(record: &mut [u32], a: &mut [u32], b: &mut [u32]) {
    joint::solve(record, a, b);
}

/// Host indices replace the two guest reaction pointers stored in a Jacobian.
#[derive(Clone, Debug)]
pub struct JointConstraint {
    pub jacobian: RetailJointJacobian,
    pub reaction_a: usize,
    pub reaction_b: usize,
}

/// Runs the retail contact â†’ joint â†’ drive ordering. The caller clears the
/// reaction workspace and builds fresh rows once per simulation step.
pub fn solve_constraints(
    contacts: &mut [RetailContactJacobian],
    joints: &mut [JointConstraint],
    drives: &mut [RetailDriveRows],
    reactions: &mut [RetailReactionCorrections],
    iterations: u32,
) {
    let mut c: Vec<_> = contacts.iter().map(packing::contact).collect();
    let mut j: Vec<_> = joints
        .iter()
        .map(|j| packed::Joint {
            words: j.jacobian.words,
            reaction_a: j.reaction_a,
            reaction_b: j.reaction_b,
        })
        .collect();
    let mut d: Vec<_> = drives.iter().map(packing::drive).collect();
    let mut r: Vec<_> = reactions.iter().copied().map(packing::reaction).collect();
    packed::solve(&mut c, &mut j, &mut d, &mut r, iterations);
    for (contact, native) in contacts.iter_mut().zip(c) {
        // Contact iteration writes only the accumulated impulse (row 5).
        // Keep the original arms, axes and their packed IDs on the caller.
        contact.words[20..24].copy_from_slice(&native.words[20..24]);
    }
    for (joint, native) in joints.iter_mut().zip(j) {
        joint.jacobian.words = native.words;
    }
    for (drive, native) in drives.iter_mut().zip(d) {
        drive.accumulated_linear_impulse = packing::read_xyz(&native.words, 2);
        drive.accumulated_angular_impulse = packing::read_xyz(&native.words, 3);
    }
    for (reaction, native) in reactions.iter_mut().zip(r) {
        *reaction = packing::unpack_reaction(native);
    }
}


#[cfg(test)]
#[test]
fn typed_contacts_preserve_ids_and_match_full_packed_reactions() {
    // Exercise shared reactions, all four impulse lanes and metadata
    // ranging from small entity indices to arbitrary material tags.
    let mut seed = 41_u32;
    let mut contacts: Vec<_> = (0..96).map(|i| {
        let mut words: [u32; 64] = core::array::from_fn(|_| {
            seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
            ((seed >> 8) as f32 * (0.25 / 16777216.) - 0.125).to_bits()
        });
        for k in [3, 7, 31, 43, 55] {
            words[k] = (i * 64 + k) as u32;
        }
        if i % 2 == 0 { words[55] = 0xb245_d592; }
        words[15] = 0.7f32.to_bits();
        words[19] = 0.4f32.to_bits();
        RetailContactJacobian { words, reaction_index_a: i % 4, reaction_index_b: 4 }
    }).collect();
    let mut reference: Vec<_> = contacts.iter().map(|c| packed::Contact {
        words: c.words,
        reaction_a: c.reaction_index_a,
        reaction_b: c.reaction_index_b,
    }).collect();
    let mut full = [[0; 16]; 5];
    packed::solve(&mut reference, &mut [], &mut [], &mut full, 25);
    let mut reactions = [RetailReactionCorrections::default(); 5];
    solve_constraints(&mut contacts, &mut [], &mut [], &mut reactions, 25);
    for (a, b) in contacts.iter().zip(reference) {
        assert_eq!(a.words, b.words);
    }
    for (r, original) in reactions.into_iter().zip(full) {
        let typed = packing::reaction(r);
        for row in (0..16).step_by(4) {
            assert_eq!(typed[row..row + 3], original[row..row + 3]);
        }
    }
}
