# Test bridge (developers)

Drive the running game from a script: virtual pad input, natives, state reads, log marks, screenshots, and scenario
files with pass/fail checks. Phase 1 (2026-12-10): **untested in game**. You still start the game and load the save.

## Enable

1. `vise-skate.ini`: `test_bridge=1` (installed copy in `bin\plugins\`; read at game start).
2. Start the game. `vise.log` shows `[skate] test bridge: ON ...`.
3. `powershell -File tools\test\vise-test-bridge.ps1 -Send '{"cmd":"ping"}'`

Security: off by default; `\\.\pipe\vise-skate-test` rejects remote clients, but any program on this PC can drive the
game while it is on. Never ship it enabled: `tools/package-release.ps1` stops on an ini with `test_bridge=1`.

## Protocol

One JSON object per line, one JSON reply per line (`"ok": true|false`, `"error"` on failure). Commands run in the
plugin tick, in order; the reply comes after the tick ran them (10 s timeout: paused or loading games don't tick).
Every command except `state` is logged as `[skate] test bridge: <line>`.

| cmd | Arguments | Reply / effect |
|---|---|---|
| `ping` | | `version` |
| `mark` | `text` | writes `[skate] TEST MARK: text` to vise.log |
| `pad` | `buttons` (`A B X Y LB RB LT RT L3 R3 BACK START DPAD_UP/DOWN/LEFT/RIGHT`), `lt` `rt` 0..1, `lx` `ly` `rx` `ry` -1..1 (y up), `ms` (default 100, max 60000) | a virtual pad for `ms`, replacing the previous one; merged into the real pad (buttons OR, triggers max, a non-zero stick replaces) |
| `pad_clear` | | ends the virtual pad |
| `state` | | `x y z heading` (radians), `skate` (off / activating / active), `runtime_live`, `out_state` (Skate's state text), `skate_state` (lifecycle), `speed` (m/s, flat), `gun_mode`, `aiming`, `weapon`, `clip`, `clip_max`, `shots`, `reloading`, `camera_yield`, `quick_page`, `card_page` (0 Marker .. 4 Debug), `ped_aiming` (_IS_PED_AIMING), `gun_task_0x152` (GET_IS_TASK_ACTIVE(ped, 0x152)), `frame` (GET_FRAME_COUNT), `ticks`, `pad_ms_left`; -1 = the native call failed |
| `native` | `hash` ("0x..." string), `args`: `[{"i32":n}, {"u32":n}, {"u64":"0x.."}, {"f32":x}, {"bool":b}, {"vec3":[x,y,z]}, {"handle":"player_ped"}, {"handle":["0xlo","0xhi"]}]` | `status`, `cells` (hex), `f32`, `i32` per return cell |
| `teleport` | `x y z`, optional `heading` (radians) | stops skating first; SET_ENTITY_COORDS_NO_OFFSET + SET_ENTITY_HEADING; reply = read-back position |
| `skate` | `to`: `on` / `off` | the same request as LB + d-pad left (start goes through the runtime's checks; poll `state`) |

`native` runs synchronous natives only. It refuses the crash / async natives of CLAUDE.md rules 5 and 6 (e.g.
GIVE_WEAPON_TO_PED 0xF6B90B9A3B4F8493 is async in 1.0.2.1); there is no `give_weapon`: equip the gun by hand.

What the virtual pad reaches: everything that reads the plugin's pad (Skate riding, chords, LB card, quick menu, gun
mode). **Not GTA's own controls** (walking, GTA's weapon wheel, GTA's aim / fire): GTA reads the pad itself. Use
`native` (e.g. PAD::SET_CONTROL_VALUE_NEXT_FRAME 0x045C4FA1175DA798) for those.

## CLI: `tools/test/vise-test-bridge.ps1`

- `-Send '<json>'`: one command, prints the reply, exit 1 if `ok` is false.
- `-Run <scenario.json>`: runs the steps, prints a table, exit 1 on any failure.
- `-Screenshot <file.png>`: copies the game window's screen area (`larp` / `game_scarlett_master` main window).
  Limits: the window must be visible and uncovered (borderless or windowed); exclusive fullscreen or a minimised
  window gives black or wrong pixels; the d-pad legend overlay is in the picture.

Scenario file: `{"name", "steps": [...], "log": [...]}`. The CLI first sends a unique `mark`; log checks look only at
vise.log lines after it. Steps:

| Step | Does |
|---|---|
| `{"send": {command}}` | sends it; fails only if the reply has `ok: false` |
| `{"wait_ms": n}` | sleeps |
| `{"expect": {"field": value or {"eq|ne|gt|ge|lt|le|match": v}}, "within_ms": n}` | reads `state` (polls up to `within_ms`) |
| `{"record": ["field", ...]}` | shows those `state` fields in the table |
| `{"screenshot": "path.png"}` | as `-Screenshot` |

`"label"` names a step in the table. Log checks: `{"pattern": "<regex>", "min": n, "max": n}`.

First scenario: `tests/scenarios/gun_aim.json` (on foot, pistol in hand, pad untouched): skate on, three pushes, LB + B
gun mode, LT held ~3 s with 5 RT taps, release, gun mode off, skate off; checks shots, aim / camera state, the
`gun aim over` camera line and no new `[WARN]` / `[ERROR]` lines.
