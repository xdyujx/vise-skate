# Speed camera

This optional profile changes the Low follow camera on the board. The camera rises as the rider accelerates and lowers under braking. A sustained turn uses the same lift curve as a straight run, with the original steering, yaw and roll settings. Speed shake peaks at one fifth of its stock amplitude. The higher camera tracking limit keeps the view close during a boost. It does not change board speed.

## Apply

Run from the repository root with the game closed, after converting your own Skate 3 data. Use the same Python interpreter as setup. Replace the example path with your SkateDataDir.

```powershell
python -B tools/skate3/speed_camera.py --skate-data 'D:\Games\skate-data' --check
python -B tools/skate3/speed_camera.py --skate-data 'D:\Games\skate-data'
```

Select Low in the Skate camera menu. Ride straight, accelerate and hold a hard turn in either direction. On level ground, the settled view points about 21.5 degrees down. The road grade, camera collision and the transition into a turn can change the instantaneous angle. The stock fast arm stays at 2.5 m before rider scaling.

## Undo

```powershell
python -B tools/skate3/speed_camera.py --skate-data 'D:\Games\skate-data' --restore
```

The script backs up the previous collection beside the original. Undo profiles in reverse order. A restore refuses to overwrite a file that has changed since application. If you regenerate the Skate data, reapply the profile. Keep the converted files and backups local.
