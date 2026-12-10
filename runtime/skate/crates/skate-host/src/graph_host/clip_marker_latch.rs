//! Project-owned adapter for the owned TU3 clip-marker request contract.
//! Raw-image observations: Begin 82BB93E0, Update 82BB94C0, End 82B61BB8.
//! The multiplier at 822F860C has bits 426FFFFF; the lower bound at 8231A844
//! has bits 3F800000. See SkateV world-stability evidence for provenance.
#[derive(Default)]
pub(super) struct ClipMarkerLatch(i32);

impl ClipMarkerLatch {
    /// Begin samples the clip clock once. Updates publish that sample only
    /// while the collected animation tree reports the authored marker.
    pub(super) fn step(&mut self, phase: u8, clock: Option<(f32, f32)>, marker: bool)
        -> Result<Option<i32>, &'static str>
    {
        match phase {
            0 => {
                let (duration, elapsed) = clock.ok_or("clip clock unavailable at marker Begin")?;
                let frames = (duration - elapsed) * f32::from_bits(0x426f_ffff);
                if !frames.is_finite() || frames >= 2147483648.0 {
                    return Err("clip marker Begin cannot represent the frame interval");
                }
                self.0 = if frames < 1.0 { 1 } else { frames as i32 };
                Ok(None)
            }
            1 if marker => Ok(Some(self.0)),
            _ => Ok(None),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn owned_begin_arithmetic_and_update_latching() {
        for (duration, elapsed, expected) in [(1.,0.,59), (1.,0.25,44), (1.,0.5,29), (0.,0.,1), (0.,2.,1)] {
            let mut latch = ClipMarkerLatch::default();
            assert_eq!(latch.step(0,Some((duration,elapsed)),true),Ok(None));
            assert_eq!(latch.step(1,None,false),Ok(None));
            for _ in 0..120 { assert_eq!(latch.step(1,None,true),Ok(Some(expected))); }
            assert_eq!(latch.step(2,None,true),Ok(None));
        }
    }
    #[test]
    fn reentry_samples_again_and_bad_clock_is_reported() {
        let mut latch = ClipMarkerLatch::default();
        latch.step(0,Some((1.,0.)),false).unwrap();
        latch.step(0,Some((2.,0.)),false).unwrap();
        assert_eq!(latch.step(1,None,true),Ok(Some(119)));
        assert!(latch.step(0,None,false).is_err());
        assert!(latch.step(0,Some((f32::INFINITY,0.)),false).is_err());
    }
}
