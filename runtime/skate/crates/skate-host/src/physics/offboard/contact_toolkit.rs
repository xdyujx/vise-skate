//! Static canonical-world adapter for OffboardGroundAnalyzer.
//! The runtime must supply actual mesh metadata; neither a board contact nor
//! a synthetic ground ray can provide it.
mod world;
pub use skate_core::player::offboard::contact_toolkit::Owner;
pub use world::StaticScene;
/// HOST-only diagnostic invoked by the project collision acceptance harness.
pub(crate) fn verify_dynamic_queries() {
    world::skatev_dynamic_tests::moving_entity_is_visible_to_biped_ground_air_and_support_queries();
}
