# vise-skate

Skate 3 skateboarding in **GTA VI** story mode. You ride with Skate 3's feel (pushing, flick tricks, grinds, falls)
on GTA VI's streets, and the city is solid: roads, curbs, stairs, walls, cars and people.

- Offline, single-player only. Nothing here touches online play.
- No game files are included. You need your own copies of both games; setup builds everything from them on your PC.
- Unofficial fan project, not connected to Rockstar Games, Take-Two Interactive or Electronic Arts.

## 1. Quick start

You need:

- GTA VI (Xbox Series version **1.0.2.1**) running on PC through a runtime (larp, vodka, ...), with
  [VISE](https://github.com/letilav0/VISE) installed
- **Skate 3 for Xbox 360** as an ISO file (`Skate3.iso`, a copy of your own disc)
- an Xbox-style controller (skating has no keyboard or mouse controls)
- about 5 GB of free disk space

Install:

1. Download the zip from the **[latest release](https://github.com/xdyujx/vise-skate/releases/latest)** and unzip it.
2. Double-click **Setup.cmd**.
3. Check the GTA VI folder, the Skate 3 ISO and your **VISE folder**, then press **Next**. The VISE folder is the
   folder of your runtime that holds `vise_core.dll` and `plugins\`. Setup finds it while the game runs (larp's also
   when it is closed); otherwise press **Browse** and pick it. More: [docs/setup.md](docs/setup.md).
4. Close the game. On the **Downloads** page, get what is listed, then press **Install**.
5. Wait for "All set" (15-25 minutes the first time).

Optional after setup — [use the original Skate 3 deck, trucks and wheels](docs/retail-board.md).

First ride:

1. Start the game from your runtime and load your save. Use borderless or windowed mode.
2. Stand somewhere flat, on foot.
3. Hold **LB** and press **D-pad left**. You now hold the board.
4. Press **Y** to step on the board.
5. Press **A** a few times to push. Steer with the **left stick**.
6. Pull the **right stick** down, then flick it up: an ollie.
7. Press **B** to slow down.
8. To finish, hold **LB** and press **D-pad left** again.

## 2. Menus

Button names are the ones on an Xbox controller. **L3 / R3** means pressing a stick in.

### The key list (hold LB)

With the board out, hold **LB** and the buttons you can use are listed as plain text at the bottom right of the screen (no card). Let go and
it hides. It is the same list on foot and riding: a line is white when it works right now, grey when it doesn't (for
example **Speed** is grey on foot). Without the board out, LB shows the game's usual weapon wheel with a small skate slot, as before.

| While holding LB | Does |
|---|---|
| **A** / **X** | Speed / jump boost |
| **B** | Aim gun: gun mode on / off |
| **L3** / **R3** | Camera high / low; stance regular / goofy |
| **D-pad up** (tap) | Go to the marker |
| **D-pad down** | Drop a marker where you ride |
| **D-pad left** | Start or stop skating |
| **D-pad right** | Open the skate menu (below) |

### The skate menu (LB + D-pad right)

**LB** + **D-pad right** opens the skate menu. It stays open after you let go of LB, on foot or riding. **D-pad up / down**
moves, **A** chooses, **B** goes back (on the first list: closes it), **LB** + **D-pad right** again closes it. While it is
open, the D-pad and face buttons go to the menu, not to the skater.

| List | What you do there |
|---|---|
| **Board** | Pick another board. It is remembered |
| **Teleport** | Jump to a spot ("Skate park" first); **X** saves where you stand, **Y** deletes a saved spot |
| **Settings** | Fall mode (normal, forgiving, off), Skate 3 sounds, world collision, hit reactions, hide hat / props, menu position |
| **Park editor (free camera)** | Build a park, ramps included (experimental) |
| **Debug** | Test tools you don't need for riding; also Free camera (World Labels, needs the `world_labels.luau` script) and the Rails editor |

In exclusive fullscreen the menu can't draw; **LB** + **D-pad right** then opens the game's own small list menu instead
(Board, Teleport: skate park, Ramps, Mark aimed object, Start skating).

### VISE Menu

VISE Menu is VISE's own menu. Open it with **F4** or **Insert**, or **RB** + **D-pad left** on the controller.
**D-pad** moves, **A** chooses, **B** goes back. vise-skate adds one small page, **Skate**, as a fallback: start / stop
skating, open the skate menu, status (logged). Everything else is in the skate menu.

## 3. Skate controls

Riding uses Skate 3's own controller layout.

| Press | Does |
|---|---|
| **LB** + **D-pad left** | Start / stop skating |
| **LB** + **D-pad right** | Open / close the skate menu |
| **Y** | Step on / off the board |
| **A** / **X** | Push (right foot / left foot) |
| **Left stick** | Steer. All the way to the side: powerslide |
| **Right stick** | Tricks: pull down and flick up for an ollie, other flicks for flips; also manuals |
| **LT / RT** | Crouch; in the air, grab the board |
| **RB** | Grab the edge of a ramp or bowl |
| **B** | Brake. In the air: bail out |
| **D-pad** (without LB) | Skate 3 gestures |
| **A** or **X** after a fall | Get back up |

You can also hold on to the back of a moving car, as in Skate 3.

**Experimental** (built, not fully tested in game yet; they may misbehave): speed and jump boosts (**LB** + **A** /
**X**), gun mode (**LB** + **B**), camera height and stance (**LB** + **L3** / **R3**), placing ramps and the park editor, and Skate 3's trick names on screen.

Every button, the park editor and the settings worth changing: **[CONTROLS.md](CONTROLS.md)**.

## 4. Known issues

| What you see | What to do |
|---|---|
| The key list or the skate menu never shows | The game is in exclusive fullscreen. Switch to borderless or windowed (Alt+Enter on larp) |
| **LB** + **D-pad left** does nothing | Get out of the car, let the cutscene finish, and try when you can walk freely |
| Clothes, hair or hats stay in the standing pose while the body skates | Not fixed yet. Skate menu (**LB** + **D-pad right**) > Settings > "Hide hat / props" may help with hats |
| After you stop skating you are frozen, or walk through things | Start skating and stop again (**LB** + **D-pad left** twice) |
| You fall through the ground | Rare. You are put back on the last safe spot by yourself |
| The phone won't open | It is blocked while **LB** is held, while the card is up, and for 2 seconds after you stop skating. Let go of LB and of **D-pad up**, wait, try again |
| Pushing or braking doesn't work | You are holding **LB** (with it, face buttons are boosts and gun mode), or the skate menu is open. Let go of LB / close the menu |
| Can't find Boards / Teleport | They are in the skate menu: **LB** + **D-pad right** |
| Some boards in the Jokes and Weapons groups don't appear | Pick one from the Boards group |
| Some rails and ledges can't be grinded | No fix yet |
| On the drawbridge the board may dip near the middle gap | No fix yet |
| Gun mode: the first time you aim, the camera may swing behind you | Gun mode is experimental; no fix confirmed yet |
| You changed a setting and nothing happened | Settings are read when the game starts. Restart the game. A reinstall keeps your `vise-skate.ini`: to get a new version's keys and defaults, delete it or run `install.ps1 -All` ([docs/configuration.md](docs/configuration.md)) |
| Setup stops with an error | Run Setup.cmd again: finished steps are kept, and the message names what is missing |

More fixes: [CONTROLS.md, "Traps and fixes"](CONTROLS.md#traps-and-fixes).

## 5. Technical docs

| Doc | What is in it |
|---|---|
| [CONTROLS.md](CONTROLS.md) | The full player guide: every button, park editor, world label editor, settings |
| [docs/setup.md](docs/setup.md) | Requirements, the setup wizard, what it downloads, setup by hand, world and Skate 3 data |
| [docs/building.md](docs/building.md) | Building from source: the Skate runtime, the generators, tests, release builds, repository layout |
| [docs/configuration.md](docs/configuration.md) | Settings file, collision switches, logs |
| [docs/port-overview.md](docs/port-overview.md) | How it works inside |
| [docs/testing.md](docs/testing.md) | Automated in-game tests (developers) |

## Licence

MIT, see [LICENSE](LICENSE), **except `runtime/` and `tools/skate3/`**: Apache License 2.0
([runtime/LICENSE](runtime/LICENSE), [runtime/NOTICE](runtime/NOTICE)).

Credits: the Skate runtime is [becaring/SK8V](https://github.com/becaring/SK8V)'s (Apache-2.0); the Skate engine is
chasmlol's, from the [2010 Rust Rewrite Mashup](https://github.com/chasmlol/2010-rust-rewrite-mashup) (a fork of
vladtrc's IW4L, Apache-2.0); the HUD modules and the Skate 3 asset pipeline are chasmlol's
[SK8-ENGINE/skate-3-rust-engine](https://github.com/SK8-ENGINE/skate-3-rust-engine) at `cb79689`, used under his
Apache-2.0 grant; VISE (MIT) by letilav0. Details: [NOTICE](NOTICE).
