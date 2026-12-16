# In-game testing: the test bridge (developers)

Drive the running game from a script: virtual pad input, natives, state reads, teleports, log marks, screenshots, and
scenario files that pass or fail. **Untested in game** (2026-12-11). You still start the game and load the save
yourself; nothing here launches it.

## Enable

1. `vise-skate.ini`: `test_bridge=1` (the installed copy next to the plugin; read at game start).
2. Start the game. `vise.log` shows `[skate] test bridge: ON ...`.
3. `powershell -File tools\test\vise-test-bridge.ps1 send '{"cmd":"ping"}'`

Security: off by default. The pipe `\\.\pipe\vise-skate-test` rejects remote clients, denies network logons and only
lets the game's own Windows user open it (explicit DACL; it fails instead of sharing the name if another process
created it first). Anything running as you can still drive the game while it is on. Never ship it enabled:
`tools/package-release.ps1` stops on an ini with `test_bridge` set to anything but 0.

## Protocol

One JSON object per line, one JSON reply per line (`"ok": true|false`, `"error"` on failure). Commands run in the
plugin tick (the script thread, so natives are legal), in order; the reply comes after the tick ran them (10 s
timeout: a paused or loading game doesn't tick). Every command except `state` is logged as `[skate] test bridge: <line>`.

| cmd | Arguments | Reply / effect |
|---|---|---|
| `ping` | | `version` |
| `mark` | `text` | writes `[skate] TEST MARK: text` to vise.log |
| `pad` | `buttons` (`A B X Y LB RB LT RT L3 R3 BACK START DPAD_UP/DOWN/LEFT/RIGHT`), `lt` `rt` 0..1, `lx` `ly` `rx` `ry` -1..1 (y up), `ms` (default 100, max 60000) | a virtual pad for `ms`, replacing the previous one; merged into the real pad (buttons OR, triggers max, a non-zero stick replaces) |
| `pad_clear` | | ends the virtual pad |
| `state` | | see below |
| `teleport` | `name` (teleports.txt / teleports_user.txt, case-insensitive) or `x y z` + `heading_deg` | the pad card's Teleport path: stops skating, preloads, places on the ground, arrives on the board. Asynchronous: poll `teleporting` |
| `skate` | `to`: `on` / `off` | the same request as LB + d-pad right / the menu (start = standing, board in hand: press `Y` to step on) |
| `rails_nearest` | | the World menu's "Log nearest rails": the 5 nearest rails with distances in vise.log (`nearest 5 to the player`) |
| `native` | `hash` ("0x..." string), `args`: `[{"i32":n}, {"u32":n}, {"u64":"0x.."}, {"f32":x}, {"bool":b}, {"vec3":[x,y,z]}, {"handle":"player_ped"}, {"handle":["0xlo","0xhi"]}]` | `status`, `cells` (hex), `f32`, `i32` per return cell |

`native` is for synchronous natives. It refuses CLAUDE.md rule 6's two natives, GIVE_WEAPON_TO_PED (async in 1.0.2.1)
and every `*_ASYNC` native of VISE's native DB (31, incl. the PERSCHAR force spawn of rule 7). The list goes by DB
name: an async native without `_ASYNC` in its name (a `TASK_*` with a token cell) is not caught, so don't call those.

It also refuses VEHICLE::GET_CLOSEST_VEHICLE (0xC9BAE7E4AD0BA2FC): even with correct arguments, a bare call can fault
inside the game's native (a null read), and the game dies soon after. To find a parked car, teleport to a known street.

OBJECT::GET_CLOSEST_OBJECT_OF_TYPE (0xB6C9BC961EBC05DD) is not refused. Observed: it returns no handle for map props,
even when called next to one with the prop's 64-bit model hash. Find map props from the runtime's
`props_all first load: <name> (<hash>) #id at (...)` lines (an empty name: resolve the hash through the generator's
names.txt).

**State fields**: `x y z`, `heading` (radians), `skate` (off / activating / active), `runtime_live`, `out_state` (Skate's
state text), `skate_state` (lifecycle state name), `life_phase`, `possession`, `off_board` (Skate sees the player off
the board), `grounded` (riding and a "...Ground" state, not a wipeout / bail), `speed` (m/s, flat; 0 when not riding),
`frozen`, `collision_disabled` (the player ped, read now), `held` (our hold on the ped), `release_bad` (the last
release did not read back yet), `teleporting`, `bail_active`, `bails_skate` / `bails_vehicle` / `bail_handoffs`
(counters), `last_bail_state` (Skate state at the last wipeout), gun mode (`gun_mode`, `aiming`, `weapon`, `clip`,
`clip_max`, `shots`, `reloading`, `camera_yield`, `ped_aiming`, `gun_task_0x152`), menus (`quick_page`, `card_page`
0 Marker .. 4 Debug), `frame`, `ticks`, `pad_ms_left`. -1 = a native read failed.

What the virtual pad reaches: everything that reads the plugin's pad (Skate riding, Y to step on, chords, LB card,
quick menu, gun mode). **Not GTA's own controls** (walking, GTA's weapon wheel, GTA's aim / fire): GTA reads the pad
itself. Use `native` (e.g. PAD::SET_CONTROL_VALUE_NEXT_FRAME 0x045C4FA1175DA798, one frame per call) for those.

## CLI: `tools/test/vise-test-bridge.ps1`

| Subcommand | Does |
|---|---|
| `run <scenario.json>` | runs a scenario, prints a per-step table, exit 1 on any failure |
| `state [field ...]` | prints the state (all fields or the named ones) |
| `native <hash> ['<args json>']` | e.g. `native 0x030EFF3E882056A7` (GET_FRAME_COUNT) |
| `pad <A,LB,..\|-> [ms] [lx] [ly]` | e.g. `pad A 250 0 1` (push); or `pad '{"buttons":["Y"],"ms":200}'` |
| `teleport <name>` / `teleport <x> <y> <z> [heading_deg]` | |
| `skate on\|off` | |
| `send '<json>'` | any command |
| `screenshot <file.png>` | copies the game window's screen area (no bridge needed; window visible, borderless / windowed) |

Options: `-Pipe`, `-ConnectMs`, `-Log` (default `vise.log` in your VISE folder, `VisePath` of `setup.config.ps1`). Exit 1 when a
reply has `ok: false`. Scenario format and the shipped scenarios: [tests/scenarios/README.md](../tests/scenarios/README.md).

A run looks like this (from a run against a mock pipe, so the log checks have no mark):

```
Step Check                                                                 Result Detail
---- -----                                                                 ------ ------
   0 mark                                                                  PASS   scenario airport_ride 20261211-105829-abbf89
   2 expect teleport finished {"teleporting":false}                        PASS   ok
   3 expect at the airport {"x":{"near":[-1563.5,60]},"y":{"near":[...]}}  PASS   ok
   3   state                                                                      x=-1562.5, y=-194.2, z=16.7
  18 expect rolling {"speed":{"ge":2},"grounded":true,"skate":"active"}    PASS   ok
  20 expect moved {"dist:s0":{"ge":5}}                                     FAIL   dist:s0=3 (want {"ge":5})
  23 expect stopped {"skate":"off"}                                        FAIL   skate=active (want "off")
  23 required step failed                                                  FAIL   remaining steps skipped; cleanup runs
 log /release check: .*released again/ max 0                              PASS   0 lines
airport_ride : 8 passed, 3 failed
```
