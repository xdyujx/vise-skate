# Rider size and shoe contact

Build and install **both** the ASI and `SkateVRuntime.dll`. The plugin checks for the runtime's `sv_set_rider_size` export before passing a new size while the session is ready. Scale is fixed during a ride. When changing characters, the plugin waits for the old session to stop and refreshes the fit before resuming.

## Configuration

The following settings belong under `[skate]` in `vise-skate.ini`.

| Key | Default | Effect |
| --- | --- | --- |
| `board_auto_size` | `1` | Size the skateboard and stance from the current skeleton. Set to 0 for standard size. |
| `pose_contact_trim_mm` | `0` | Optional vertical trim in millimetres, limited to ±100. |

On the skateboard, the adapter scales positions and lengths around a local origin. Rotation axes stay unit length. The simulation clock stays at 60 ticks per second for all sizes. Camera offsets, collision geometry, world queries and hand placement use the same size convention. Other board types retain their stock size.

## Foot placement

A stationary ground sample helps estimate where the soles sit relative to the foot bones. The adapter starts from the rig when a standing sample is unavailable. It uses heel and forefoot markers to estimate foot support on the curved grip. These are estimates, so unusual footwear can still need adjustment. Lateral placement accounts for space behind the heel. A lifted foot can move away when pushing.

The asymmetric `cs_kyle_monster` rig has a dedicated sole estimate of IK height plus 13.1 mm. Its right boot also gets a bounded toe correction near the raised end of the deck. Both adjustments are confined to the pose adapter.

## Checks

1. Switch between short and tall riders and back to the original model. Check the stance, board in hand, wheel contact and follow camera.
2. Compare flat soles with raised shoes while standing, riding and pushing. Try both stances and check the right boot on the kick.
3. Jump and land. In `vise.log`, check the accepted scale, the reported physics rate and repeated pose count.

For a local camera check, setting `VISE_SKATE_TEST_STANCE=1` before launch opts into a one-shot automatic ride and alternate views once the rider is standing. Leave it unset for normal play.
