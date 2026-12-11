# vise-skate: settings and logs

Settings are in `vise-skate.ini` (larp's `bin\plugins\` folder). Every key is documented in the file itself; the
plugin reads it at game start, so restart the game after a change. The keys most players change are listed in
[CONTROLS.md](../CONTROLS.md#settings-vise-skateini).

In game: VISE Menu > Skate, or hold LB for the skate card.

## Collision switches

`body_coll_skating=cars` (default) lets the skater's body hit only cars while riding (fixes catching in bowls and
floor clipping at speed) and `body_coll_walking=1` the map on foot and in bails. The card's Debug page has one row
each for Skater body, GTA ped and Board deck: A draws its collision shapes, X switches its skating collision (body:
Off / Cars / On), B its walking collision.

Where the collision comes from (world cache, live sampling, cars and people): [port-overview.md](port-overview.md);
building the world data: [setup.md](setup.md#setup-manual).

## Logs

`bin\vise.log` (lines `[skate]`) and `bin\plugins\skate\skatev-runtime.log`, both in larp's folder. The setup log is
under `build\setup-logs\`.
