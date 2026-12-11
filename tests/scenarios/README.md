# Game scenarios

JSON files run against the live game by `tools\test\vise-test-bridge.ps1 run <file>` (bridge setup and commands:
[docs/testing.md](../../docs/testing.md)). Each run first writes a unique mark to vise.log; log checks only read the
lines after it.

```json
{
  "name": "example",
  "about": "what it checks and what the player must set up",
  "steps": [ ... ],
  "cleanup": [ ... ],
  "log": [ {"pattern": "<regex>", "min": 1, "max": 0, "show": 3} ]
}
```

## Steps

| Step | Does |
|---|---|
| `{"send": {command}}` | sends a bridge command; fails only when the reply has `ok: false` |
| `{"pad": {"buttons": [..], "lx".., "ms": n}}` | holds the virtual pad for `ms`, then goes on |
| `{"wait_ms": n}` | sleeps |
| `{"expect": {"field": want, ...}, "within_ms": n}` | reads `state` until every field matches (polls every 100 ms up to `within_ms`) |
| `{"record": ["field", ...]}` | shows those fields in the table (no check); on an `expect` step it shows them after the check |
| `{"save": "s0"}` | keeps the current state as `s0` |
| `{"log_mark": "text"}` | writes `TEST MARK: text` to vise.log |
| `{"screenshot": "file.png"}` | captures the game window |

Any step can carry `"label"` (named in the table), `"if": {"field": want}` (runs only when the state matches, no
waiting) and `"required": true` (when it fails, the remaining steps are skipped; `cleanup` steps always run, then a
`pad_clear`).

`want` is a literal (equal) or an object of operators, all must hold: `eq ne gt ge lt le` (numbers), `match` (regex),
`near: [value, tolerance]`. A string `"$s0.field"` in place of a value is that field of saved state `s0`. Fields are
the `state` fields, plus `dist:s0` (flat metres from saved state `s0`).

## Scenarios

| File | Setup | Checks |
|---|---|---|
| `airport_ride.json` | on foot or skating, anywhere | teleport to Vice City Airport Central (coords from runtime places.tsv, not a teleports.txt entry), arrive on the board (Y when off it), push forward ~5 s: speed >= 2 m/s, grounded, no new bail, moved >= 5 m; stop: not frozen, collision on, not held, release read back |
| `stop_unfreezes.json` | on foot on open ground | regression for the 2026-12-11 stuck-player bug: start, ride 2 s, stop, released now and after the 1 s release check; a quick start / stop, released again; no `released again` log line |
| `drawbridge_hinge.json` | anywhere | teleport `Drawbridge`, arrive, stand 8 s, `rails_nearest`; reports the `mover # .. hinge bone` and mover lines and the nearest rails |
| `gun_aim.json` | on foot, pistol equipped (the bridge can't give weapons) | skate on, pushes, LB + B gun mode, aim + 5 shots, release, gun mode off, skate off |

"Can walk" after a stop is checked as frozen false + collision on + released: the virtual pad does not reach GTA's
walking.
