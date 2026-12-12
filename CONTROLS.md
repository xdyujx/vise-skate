# vise-skate controls

How to ride, find your way around and build with vise-skate (Skate 3 skating in GTA VI). Everything here works with a
controller. Button names are the ones printed on an Xbox pad: **LB / RB** (bumpers), **LT / RT** (triggers),
**A B X Y**, **D-pad**, **L3 / R3** (click a stick), **Back** (the View button). Skating itself has no keyboard
controls; keyboard keys are listed only where they exist.

Almost everything starts from **LB**. Hold it and a card with buttons and pages appears at the bottom of the screen.

## Contents

- [Cheat sheet](#cheat-sheet)
- [Your first ride (1 minute)](#your-first-ride-1-minute)
- [The LB card](#the-lb-card)
- [The skate menu](#the-skate-menu)
- [Riding](#riding)
- [I want to...](#i-want-to)
  - [get somewhere fast](#get-somewhere-fast)
  - [change how forgiving falls are](#change-how-forgiving-falls-are)
  - [use a gun while skating](#use-a-gun-while-skating)
  - [go faster or jump higher](#go-faster-or-jump-higher)
  - [change the camera or my stance](#change-the-camera-or-my-stance)
  - [pick a different board](#pick-a-different-board)
  - [build a skate park](#build-a-skate-park)
  - [label things in the world (and add them to the park editor)](#label-things-in-the-world-and-add-them-to-the-park-editor)
- [VISE Menu pages](#vise-menu-pages)
- [Traps and fixes](#traps-and-fixes)
- [Settings (vise-skate.ini)](#settings-vise-skateini)

## Cheat sheet

| Press | Does |
|---|---|
| **LB** + **D-pad left** | Start skating / stop skating |
| **Y** | Get on / off the board |
| **A** (or **X**) | Push |
| **Right stick** flick | Ollie and flip tricks (Skate 3's flick-it) |
| **LT / RT** in the air | Grab |
| **B** | Brake |
| Hold **LB** | Show the skate card |
| **LB** + **Back** | Open / close the skate menu (boards, teleports, ramps, park editor, settings, ...) |
| **LB** + **A** / **LB** + **X** | Speed boost / jump boost |
| **LB** + **B** | Gun mode on / off |

## Your first ride (1 minute)

1. Stand somewhere flat, on foot, out of a car.
2. Hold **LB** and press **D-pad left**. You now stand with the board in your hand.
3. Press **Y** to step on the board.
4. Press **A** to push. Push a few times to pick up speed. Steer with the **left stick**.
5. Pull the **right stick** down, then flick it up: an ollie.
6. Press **B** to slow down.
7. To finish, hold **LB** and press **D-pad left** again. The board is put away.

## The LB card

Hold **LB** to show the card; let go to hide it. It has one page: the quick actions.

| Press (while holding LB) | Does |
|---|---|
| **D-pad left** | Start or stop skating |
| **D-pad down** | Place a marker (riding) |
| **D-pad up** (tap) | Go back to the marker (riding) |
| **A** / **X** | Speed boost / jump boost |
| **B** | Gun mode on / off |
| **L3** / **R3** | Camera high / low; stance regular / goofy |
| **Back**, or **D-pad right** | Open the skate menu (below) |

Good to know:

- On foot, before you start skating, LB shows only a small slot, not the full card. The full card appears once the
  board is out.
- The card needs the game in **borderless or windowed** mode. In exclusive fullscreen it is invisible.

## The skate menu

**LB** + **Back** opens the skate menu. It stays open: you can let go of LB. It works on foot and while riding.

| Press | Does |
|---|---|
| **D-pad up / down** | Move through the list (hold to scroll) |
| **A** | Open / choose / toggle the highlighted row |
| **B** | Back one list. On the first list: close the menu |
| **LB** + **Back** again | Close the menu |

While the menu is open your D-pad and face buttons go to the menu, not to the skater. On foot, the game's own
controls pause while it is open. It also closes when you pause, and after a pick that takes you somewhere (teleport,
park editor, free camera).

| List | What it is for | Buttons |
|---|---|---|
| **Board** | Pick the board model | **A** opens a group (Boards, Jokes, Weapons), **A** picks a board (saved for next time) |
| **Teleport** | Jump to saved spots | **A**: go there. **X**: save where you stand. **Y**: delete a saved spot (built-in spots can't be deleted) |
| **Ramps** | Drop ramps in front of you | See [build a skate park](#build-a-skate-park) |
| **Park editor (free camera)** | Opens the park editor | See [build a skate park](#build-a-skate-park) |
| **Free camera (World Labels)** | Starts / stops the world label camera | Needs the `world_labels.luau` script, see [label things](#label-things-in-the-world-and-add-them-to-the-park-editor) |
| **Settings** | Fall mode, Skate 3 sounds, world collision, hit reactions, hide hat / props, **Card position** (move the LB card, save to the ini) | **A** toggles |
| **Rails editor** | Add your own rails, hide park rails | **A** runs the row |
| **Debug** | Collision checks and logs | See below |

**Debug** has: three collision rows (Skater body, GTA ped, Board deck: **A** shows it, **X** / **B** / **Y** change
whether it collides while skating / walking / falling; on these three rows **B** does not go back), "Show Skate
collision" and layer checkboxes (world, static objects, dynamic objects, rails, cars and NPCs), "Mark aimed" (aim at
an object; **A** = solid, right shape, **X** = solid, wrong shape, **Y** = not solid; the verdict is saved as a note
and A/X make that model solid), "Show directions", "World cache: exact map collision", and two more lists:
**A/B switches** (legend window, wall rays, fine ground probes, rails, rail prop scan, cars / peds bodies, ped body
shapes, skating pose, use baked cells) and **Logs and tools** (perf profile, runtime verbose log, log panel, status,
world stats, character report, rail logs, test board). You can ignore all of these for normal riding.

In exclusive fullscreen the card can't draw; **LB** + **Back** then opens the game's own small list menu instead
(Board, Teleport: skate park, Ramps, Mark aimed object, Start skating).

## Riding

Riding uses Skate 3's own controls; vise-skate passes your pad straight to Skate 3.

| Press | Does |
|---|---|
| **A** | Push (right foot) |
| **X** | Push (left foot) |
| **Left stick** | Steer and turn. Push it all the way to the side to powerslide |
| **Right stick** | Flick-it tricks (pull down, flick up = ollie), manuals, board adjust in the air |
| **LT / RT** | Crouch; in the air, grab the board |
| **RB** | Grab the world (coping, hand plants) |
| **B** | Brake. In the air: bail out of a trick |
| **Y** | Step off / back on the board |
| **D-pad** (without LB) | Skate 3 gestures (one per direction) |
| Hold **L3 + R3 + LT + RT** | Bail on purpose |
| **A** or **X** after a fall | Get back up |
| Off the board: **LT** / **RT** | Drop / throw the board |

If you fall through the map, vise-skate puts you back at the last safe spot you rode and restarts skating by itself.

## I want to...

### get somewhere fast

| Do this | Result |
|---|---|
| Skate menu > **Teleport**, highlight a spot, **A** | Teleport there. "Skate park" is always first |
| Skate menu > **Teleport**, **X** | Save where you stand ("Saved 1", "Saved 2", ...) |
| Skate menu > **Teleport**, highlight a saved spot, **Y** | Delete it |
| **LB** + **D-pad down** while riding | Place a marker (refused if you are in the air or the ground isn't flat enough) |
| **LB** + tap **D-pad up** | Go back to the marker |

Saved spots live in `teleports_user.txt` in the plugin's `skate` folder.

### change how forgiving falls are

Three fall modes, switched live:

| Mode | Falls |
|---|---|
| **normal** | Like Skate 3 |
| **forgiving** | No falls from: board twisted off your feet, bad landing angle, hard landing, landing a grind too fast, losing balance at low speed, leaning into a wall |
| **off** | None of Skate 3's fall reasons knock you down (a fall the engine forces can still happen) |

Switch with the skate menu > **Settings**, first row **Fall mode**, press **A**. The mode you start with is set in
the ini (`wipeouts`).

### use a gun while skating

1. On foot, before you start skating, equip a gun.
2. Start skating.
3. **LB** + **B**: gun mode on (the card shows "Gun: On (LT aim, RT fire)").
4. Hold **LT** to aim (the game's camera and crosshair take over; the right stick aims, so no tricks while aiming).
5. Pull **RT** to fire. An empty clip reloads by itself; **B** while holding LT reloads early.
6. **LB** + **B** again: gun mode off.

Aiming while standing with the board in hand drops the board.

### go faster or jump higher

While riding, on the board, with wheels on the ground:

| Press | Does |
|---|---|
| **LB** + **A** | Speed boost (adds speed in the direction you're rolling) |
| **LB** + **X** | Jump boost (pops you upward) |

Both are refused in the air, while grinding, or off the board; the card says why.

### change the camera or my stance

| Press | Does |
|---|---|
| **LB** + **L3** | Camera high / low |
| **LB** + **R3** | Stance regular / goofy |

Both reset to the ini values the next time the game starts.

### pick a different board

Skate menu > **Board**: **A** opens a group (Boards, Jokes, Weapons), **A** on a board picks it. It is applied at
once and remembered.

### build a skate park

Two ways: quick placement from the skate menu, or the park editor (a free camera).

**Quick placement** (skate menu > **Ramps**):

| Row | Does |
|---|---|
| **Edit park (free camera) >** | Opens the park editor (below) |
| **Model: ... >** | Pick what to place. First row "Category" (**A** = next category: Ramps, Rails, Ledges & blocks, Bowls / pipes, Park pieces, Misc) |
| **Place in front of me** | Places the model 2 m in front of you, facing the way you face |
| **Rotate nearest** | Turns the nearest placed piece by 45 degrees |
| **Remove nearest** | Removes the nearest placed piece |
| **Clear all** | Removes every placed piece |

If the page says "Ramp models not generated: run Setup", run Setup again.

**Park editor.** Open it from the skate menu (**Park editor (free camera)**, also under **Ramps**). If you were
skating, skating stops first and starts again when you leave. You are frozen and can't
be hurt while editing. The card at the bottom always shows the buttons for what you're doing.

Flying and choosing:

| Press | Does |
|---|---|
| **Left stick** | Fly |
| **Right stick** | Look |
| **RT / LT** | Up / down |
| Hold **L3** | Fly faster |
| **D-pad left / right** | Palette category |
| **D-pad up / down** | Palette item |
| **R3** | Grid: off / 0.25 / 0.5 / 1 m |
| **Back** | Editor menu (see below) |
| Hold **B** | Leave the editor |

Nothing held:

| Press | Does |
|---|---|
| **A** | Spawn the selected piece where you aim (you then hold it) |
| **X** | Grab the piece you aim at |
| **Y** | Delete the piece you aim at |
| **LB / RB** | Turn the aimed piece by one step (15 degrees by default) |

Holding a piece (it follows your aim):

| Press | Does |
|---|---|
| **Left stick** | Nudge it |
| **RT / LT** | Lift / lower it |
| **LB / RB** | Turn it by one step |
| **L3** | Switch which way LB / RB turn: yaw, pitch, roll |
| **X** | Let go (place it) |
| **A** | Place a copy and keep holding |
| **B** | Put it back where you picked it up |
| **Y** | Delete it |

Editor menu (**Back**; **D-pad up / down** to pick, **A** to use, **B** to close): Snap to ground, Grid, Rotate
step (5 / 15 / 45 / 90 degrees), Layout slot (1-4), Save layout to slot, Load layout slot, Clear all pieces (press A
twice), Exit editor.

Your pieces are saved automatically and come back next time. The 4 layout slots are separate saved parks you can
switch between.

### label things in the world (and add them to the park editor)

The world label editor is a separate free-camera tool (a VISE Luau script, `tools/luau/world_labels.luau`). Copy it
into `<VISE folder>\scripts\` by hand (the folder holding `vise_core.dll`); Setup doesn't install it. Labels are notes only: they don't change
collision or skating. One use is to add real objects from the city (benches, barriers, ...) to the park editor's
palette. *(Park picks: not yet tested in game.)*

| Press | Does |
|---|---|
| **F8**, or **RB** + **D-pad up** | Free camera on / off |
| **Left stick** / **Right stick** | Fly / look |
| **RT / LT** | Up / down |
| Hold **L3** | Fly faster |
| **A** | Label what you aim at (opens the label menu) |
| Hold **B** | Leave |

It is also in the skate menu: **LB** + **Back** > **Free camera (World Labels)** (vise-skate presses the script's F8
for you). The script no longer adds a Mods page (F10 / LB + RB) or a VISE Menu entry.

The label menu (**A**):

| Row | Does |
|---|---|
| **Type** | What it is: Static map, Entity (object), Mover, Fixed prop, Rail / grind edge, Floor / deck, Wall, Ignore, Other |
| **Descriptor** | **D-pad left / right** through presets: deck, rail, ledge, fence, barrier, bridge, ramp, stairs, curb, bench, pole, sign |
| **Type Descriptor...** | Type your own on the on-screen keyboard |
| **Park editor** | Add this object to a park editor section (No, Ramps, Rails, Ledges & blocks, Bowls / pipes, Park pieces, Misc). Greyed out for map geometry and things that aren't objects |
| **Save Label** / **Delete Label** | Save, or delete an existing label |

To put your park picks into the palette, close the game and run this in the vise-skate folder:

```
.\setup.ps1 -From gen-ramps -Force -Install
```

Then start the game. Each section holds at most 12 pieces (64 in all); **Ledges & blocks** already has 11, so only one
more pick fits there. Picks that don't fit are skipped with a "section is full" message.

## VISE Menu pages

Open VISE Menu with **F4** or **Insert**, or **RB** + **D-pad left** on the pad (VISE's default; changeable in VISE
Menu settings). D-pad moves, **A** picks, **B** goes back. vise-skate adds one small page, **Skate**, as a fallback;
everything else is in the [skate menu](#the-skate-menu):

| Row | Does |
|---|---|
| Start skating / Stop skating | Same as **LB** + **D-pad left** |
| Open skate menu | Same as **LB** + **Back** (close VISE Menu to use it) |
| Status (logged) | Writes the status to the log |

## Traps and fixes

| Problem | Fix |
|---|---|
| Stuck frozen, or walking through things, after you stop skating | Start skating and stop again (**LB** + **D-pad left** twice) |
| The phone won't open | It is blocked while **LB** is held, while the card is up, and for 2 seconds after you stop skating. Let go of LB and of **D-pad up**, wait, try again |
| Can't find the Boards / Teleport / Ramps lists | They are in the skate menu: **LB** + **Back** |
| The LB card doesn't show | Switch the game to borderless or windowed (exclusive fullscreen hides it). On foot it shows only once the board is out |
| LB + D-pad left does nothing | Get out of the car, finish the cutscene, or wait until you can move freely |
| Pressing A/X/B with LB held doesn't push/brake | With LB held, face buttons are boosts and gun mode. Let go of LB |
| Gun mode: LT does nothing | Equip a gun on foot before you start skating |
| Boost refused | Be on the board with wheels down, not grinding |
| Park editor won't open | Get out of the car / cutscene; if you were skating, it waits for skating to stop |
| Park pick missing from the palette | Run the `setup.ps1 -From gen-ramps` step above and restart the game; check that its section wasn't full |
| Changed `vise-skate.ini`, nothing happened | The plugin reads it at game start: restart the game. Luau scripts (like the label editor) reload by themselves |

## Settings (vise-skate.ini)

`vise-skate.ini` sits in `<VISE folder>\plugins\` (the folder holding `vise_core.dll`). Changes take effect the next time the game starts. Reinstalling keeps
your edits; to get a newer version's keys and defaults, delete it (or run `install.ps1 -All`) and install again. The ones
worth changing:

| Key | Default | What it does |
|---|---|---|
| `wipeouts` | `forgiving` | Fall mode at start: `normal`, `forgiving` or `off` |
| `wipeouts_forgiving` | `3,5,6,8,11,19` | Which fall reasons `forgiving` ignores |
| `lifecycle` | `1` | `1`: start on foot with the board in hand (press Y). `0`: start on the board |
| `camera_type` | `high` | Start camera: `high` or `low` |
| `presentation_flags` | `1` | Add `8` (so `9`) to start in goofy stance |
| `camera` | `1` | `0` uses GTA's camera instead of Skate 3's |
| `board_model` | `skateboard` | Start board (the Boards page choice overrides it) |
| `board_on_stop` | `ground` | When skating ends by itself, leave the board on the ground or `delete` it |
| `pad_menu_start_dpad` | `left` | `right` swaps the start/stop and next-page D-pad directions |
| `audio`, `audio_volume` | `1`, `1.0` | Skate 3 sounds on / off, volume |
| `react_peds`, `react_cars`, `react_rumble` | `1` | Hit reactions for people, cars, controller rumble |
| `boost_speed_mps`, `boost_jump_mps` | `6`, `25` | Strength of the speed and jump boosts |
| `boost_speed_cooldown_ms`, `boost_jump_cooldown_ms` | `0` | Wait between boosts |
| `gun_damage`, `gun_interval_ms`, `gun_reload_ms` | `40`, `160`, `1500` | Gun mode damage, time between shots, reload time |
| `gun_drop_board` | `1` | Aiming while standing drops the board |
| `tricks` | `on` | Skate 3 trick names on screen |
| `gesture_up` / `_down` / `_left` / `_right` | `23` / `7` / `24` / `22` | Which Skate 3 gesture each D-pad direction plays (37 or more = off) |
| `deck_coll_skating` | `0` | Board deck collision while skating |
| `live_static_bounds` | `on` | Use the game's own loaded map collision (experimental) |
| `live_prop_shapes` | `off` | Read prop and moving-object collision from the game (experimental; `on` covers things like drawbridges and broken objects, not yet tested in game) |
| `ramps`, `forge` | `1` | Ramps page and park editor on / off |
| `forge_invert_y` | `0` | Invert look up/down in the park editor |
| `legend` | `overlay` | The LB card; `hint` uses the game's hint box, `off` hides it |
| `fall_guard` | `1` | Put you back on a safe spot if you fall through the map |
