# Vehicle grab camera

Rebuild and install SkateVRuntime with this change. While the rider holds a moving vehicle, the camera follows the direction of travel, including when riding switch. The camera sweeps ignore the relevant bumper during the grab and the short transition out of it. Other vehicles, walls, drop queries and physical contacts retain their normal collision tests.

Each host sample of a grab line gets a timestamp in simulation time. Physics ticks interpolate or extrapolate from that sample even when the host sends two steps together. A stale line stops advancing after a quarter of a second.

## Optional approach and release settings

The companion profile adjusts the stock Low and High grab shots. Close the game and run the following from the repository root after converting your own Skate 3 data. Supply your actual SkateDataDir.

```powershell
python -B tools/skate3/skitch_camera.py --skate-data 'D:\Games\skate-data' --check
python -B tools/skate3/skitch_camera.py --skate-data 'D:\Games\skate-data'
```

Catch a moving vehicle, follow a bend, then release. Repeat with the board facing the other way. Check that the view stays behind the rider and that the transition back to normal riding clears the bumper.

To undo the shot settings, run the command below. To remove the runtime change as well, restore your previous runtime build.

```powershell
python -B tools/skate3/skitch_camera.py --skate-data 'D:\Games\skate-data' --restore
```

The profile keeps a backup next to the converted collection. Undo profiles in reverse order. Later edits prevent an automatic restore. Reapply the profile if setup regenerates the data. Keep converted data and backups local.
