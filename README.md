# vise-skate

Skate 3 skateboarding in **GTA VI** story mode. You ride with Skate 3's feel (pushing, flick tricks, grinds, falls)
on GTA VI's streets, and the city is solid: roads, curbs, stairs, walls, cars and people.

- Offline, single-player only. Nothing here touches online play.
- No game files are included. You need your own copies of both games; setup builds everything from them on your PC.
- Unofficial fan project, not connected to Rockstar Games, Take-Two Interactive or Electronic Arts.

## 1. Quick start

You need:

- GTA VI (Xbox Series version **1.0.2.1**) running on PC through the **larp** launcher, with
  [VISE](https://github.com/letilav0/VISE) installed
- **Skate 3 for Xbox 360** as an ISO file (`Skate3.iso`, a copy of your own disc)
- an Xbox-style controller (skating has no keyboard or mouse controls)
- about 5 GB of free disk space

Install:

1. Download the zip from the **[latest release](https://github.com/xdyujx/vise-skate/releases/latest)** and unzip it.
2. Double-click **Setup.cmd**.
3. Check the GTA VI folder and the Skate 3 ISO (usually found for you) and press **Next**.
4. On the **Downloads** page, get what is listed, then press **Install**.
5. Wait for "All set" (15-25 minutes the first time).

First ride:

1. Start the game from larp and load your save. Use borderless or windowed mode.
2. Stand somewhere flat, on foot.
3. Hold **LB** and press **D-pad left**. You now hold the board.
4. Press **Y** to step on the board.
5. Press **A** a few times to push. Steer with the **left stick**.
6. Pull the **right stick** down, then flick it up: an ollie.
7. Press **B** to slow down.
8. To finish, hold **LB** and press **D-pad left** again.

## 2. Menus

Button names are the ones on an Xbox controller. **Back** is the View button; **L3 / R3** means pressing a stick in.

### The skate card (hold LB)

Hold **LB** and a card appears at the bottom of the screen. Let go and it hides. On foot it is only a small tile
until you take the board out.

| While holding LB | Does |
|---|---|
| **D-pad left** | Start or stop skating |
| **D-pad right** | Next page: Marker, Boards, Teleport, Ramps, Debug |
| **D-pad up / down** | Move through a list |
| **A** | Choose the highlighted row |
| **B** | Go back |

| Page | What you do there |
|---|---|
| **Marker** | **D-pad down** drops a marker where you ride, **D-pad up** takes you back to it |
| **Boards** | Pick another board. It is remembered |
| **Teleport** | Jump to a spot. "Skate park" is first in the list |
| **Ramps** | Place ramps and build a park (experimental, see below) |
| **Debug** | First row, **Fall mode**: **A** switches between normal, forgiving and off. The other rows are test tools |

There is also an older list menu on **Back** + **LB** (Board, Teleport, Start skating).

### VISE Menu

VISE Menu is VISE's own menu. Open it with **F4** or **Insert**, or **RB** + **D-pad left** on the controller.
**D-pad** moves, **A** chooses, **B** goes back. The **Skate** page has start / stop, the skate park teleport and
on / off switches. The other "Skate: ..." pages are test tools you don't need for riding.

## 3. Skate controls

Riding uses Skate 3's own controller layout.

| Press | Does |
|---|---|
| **LB** + **D-pad left** | Start / stop skating |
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
| The skate card never shows | The game is in exclusive fullscreen. Switch to borderless or windowed (Alt+Enter on larp) |
| **LB** + **D-pad left** does nothing | Get out of the car, let the cutscene finish, and try when you can walk freely |
| Clothes, hair or hats stay in the standing pose while the body skates | Not fixed yet. VISE Menu > Skate > "Hide hat / props while skating" may help with hats |
| After you stop skating you are frozen, or walk through things | Start skating and stop again (**LB** + **D-pad left** twice) |
| You fall through the ground | Rare. You are put back on the last safe spot by yourself |
| The phone won't open | It is blocked while **LB** is held and for 2 seconds after you stop skating. Let go and try again |
| Pushing or braking doesn't work | You are holding **LB**. Let go of it |
| Some boards in the Jokes and Weapons groups don't appear | Pick one from the Boards group |
| Some rails and ledges can't be grinded | No fix yet |
| On the drawbridge the board may dip near the middle gap | No fix yet |
| Gun mode: the first time you aim, the camera may swing behind you | Gun mode is experimental; no fix confirmed yet |
| You changed a setting and nothing happened | Settings are read when the game starts. Restart the game |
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
