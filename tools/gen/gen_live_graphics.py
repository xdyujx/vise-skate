"""Build eight local overlay variants for VISE's one-use blank texture slots."""

import argparse
from pathlib import Path
import sys


def generate(sdk, game, runner, out):
    sys.path.insert(0, str(sdk / "scripts/stream-texture"))
    import dgtex
    import map_types
    import ttpf
    import zdr_slots

    source = runner / "mods/stream/addon/vise_skate_graphic_overlay"
    model = source.with_suffix(".zdr").read_bytes()
    typ = source.with_suffix(".ztyp").read_bytes()
    base = dgtex.read_dgtex(runner / "mods/textures/vise_skate_graphic_test.dgtex")
    if base["key"] != 0xFFFF113743D6F8C7 or base["action"] != dgtex.ADD:
        raise ValueError("Expected the installed skateboard overlay template")
    pool = ttpf.read_pool_directory(game / base["pool_rel"])
    taken = {dgtex.read_dgtex(p)["key"] for p in (runner / "mods/textures").rglob("*.dgtex")}
    addon = out / "mods/stream/addon"
    blanks = out / "plugins/skate/graphics/slots"
    addon.mkdir(parents=True, exist_ok=True)
    blanks.mkdir(parents=True, exist_ok=True)
    for slot in range(1, 9):
        stem = f"vise_skate_graphic_live_{slot}"
        _, key, name_hash = dgtex.allocate_add_name(stem, pool, base["pool_rel"])
        if key in taken:
            raise ValueError(f"{stem}: texture key already in use")
        taken.add(key)
        # Each variant has its own drawable + archetype. Only DiffuseTex changes.
        drawable = zdr_slots.patch_slots(model, {0xC8E8C282: (key, name_hash)})
        archetype = typ[:16] + map_types.make(typ[16:], source.name, stem)
        if len(archetype) != len(typ):
            raise ValueError("Unexpected archetype size")
        (addon / f"{stem}.zdr").write_bytes(drawable)
        (addon / f"{stem}.ztyp").write_bytes(archetype)
        blank = {**base, "key": key, "data": bytes(len(base["data"]))}
        dgtex.write_dgtex(blanks / f"{stem}.blank", **blank)
        print(f"{stem}: model {dgtex.mm3_64(stem):016X}, texture {key:016X}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("sdk", "game", "runner", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    generate(**vars(parser.parse_args()))
