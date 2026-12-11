"""vise-skate placeable ramps: GTA VI prop models with their exact collision as static triangles (2026-12-09 ramps).

Game-derived data (GTA VI 1.0.2.1 archives): model names, name64 keys, archetype boxes and the collision triangles
decoded from each model's own bound. For the repo audit: data read from the game, not our content; it is written into
generated/ only: the runtime data file generated/data/ramp_models.bin (the plugin loads it at startup, 2026-12-09
runtime-data), generated/data/ramp_models.json and a reference header (tests / tools only; not compiled into the plugin).

For each curated model this script:
  1. finds its drawable (.zdr) or fragment (.zft) with vicerpf (gen_skate_board_models.find_entry) and extracts it
     into extracted/ (archive path kept);
  2. key = name64 (low 64 bits of MurmurHash3 x64_128 of the lowercase name; checked in gen_skate_board_models), and
     the archetype record (bbMin / bbMax) from the archive's `_metadata` sibling (gen_skate_board_models.archetype):
     a record in a props archive = an object archetype, requestable with REQUEST_MODEL + CREATE_OBJECT_NO_OFFSET;
  3. decodes the phBound composite embedded in the resource (zbn.find_embedded + the zbn.py child layouts; drawables
     carry one too, checked here on every model) into model-space triangles:
       - convex geometry children (type 4): triangles wound outward from the child's centroid;
       - BVH geometry children (type 5): a triangle with |n.z| > 0.2 faces up when a ray up from its centroid leaves
         the model and a ray down does not (and the reverse); others keep the stored winding;
       - boxes: outward (zbn.box_tris); capsules / cylinders: 6-sided tubes, capsule ends as flat caps pushed out by
         the radius (no sphere fans);
       - a horizontal capsule / cylinder whose top is within 5 cm of the model's top (a rail's top bar) becomes a
         square box of the same length and width: a flat top with a vertical drop on both sides, the profile the
         SK8V runtime's rail finder (rails.rs: up-facing face, >= 7.6 cm drop within 5 cm) accepts, as
         world_rails' strips;
  4. measures: bbox, top height, the "forward" model axis = the axis the plugin lines up with the player's facing:
     ramps = the direction the up-facing sloped triangles rise toward (area-weighted, snapped to +-x / +-y); ledges
     and rails = the longer horizontal axis.

Outputs (paths relative to the workspace root):
  generated/data/ramp_models.json                         one row per model (accepted + rejected, evidence)
  generated/data/ramp_models.bin          --bin (runtime data file, magic SKRM; installed to plugins/skate/data/)
  generated/include/ramp_models_data.hpp  --header (the same tables as C++: reference for tests/skate_data_test.cpp
                                          and tools/card_render; not compiled into the plugin)

World-label park picks (2026-12-11): objects the user marked "Park editor: <category>" in the world-label editor
(VISE_SKATE_BIN/scripts/.data/world_labels.json) are appended after CURATED (read_picks; key -> name via the bounds
cache names.tsv); a pick that cannot be found or decoded is skipped with a log line. No picks: output unchanged.

Usage:
  python -I tools/gen/gen_skate_ramp_models.py
      [--header PATH] [--bin PATH] [--json PATH] [--check]
--check re-reads the header it wrote and compares every model's triangle count and bbox (round trip).

ramp_models.bin payload (after the 32-byte header of skate_datafile.py; entry count = models):
  u32 category count, per category: str id, str display
  u32 triangle count, then 9 x f32 per triangle (model space, a b c), models' triangles back to back
  per model (entry count): str id, str display, str group, str name, u64 key, u8 kind, u8 material, u8 fwd_axis,
    i8 fwd_sign, f32 lo[3], f32 hi[3], f32 arch_lo[3], f32 arch_hi[3], u32 first, u32 count (triangles), u8 category,
    f32 z_lift
  Floats are the header's decimal text (f4) packed as binary32: bit-identical to the old compiled-in kTris / kModels.
"""
import argparse
import json
import math
import os
import re
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import zbn  # noqa: E402
import gen_skate_board_models as bm  # noqa: E402
import skate_paths as P  # noqa: E402  (game dump, vicerpf, generated/ paths: setup.ps1)
import skate_datafile as DF  # noqa: E402  (runtime data files: header, CRC, build)

ROOT = bm.ROOT
VICERPF = bm.VICERPF
EXTRACT = os.path.join(ROOT, 'extracted')
OUT_JSON = os.path.join(P.DATA, 'ramp_models.json')
OUT_HDR = os.path.join(P.INCLUDE, 'ramp_models_data.hpp')
OUT_BIN = os.path.join(P.DATA, 'ramp_models.bin')
SEG = 6

# Materials (SK8V materials::surface ids, see notes 2026-12-09-entity-bounds.md): 1 smooth mineral (concrete),
# 53 wood, 55 metal. Per model by what it is [guess: the GTA material ids in the bound are not mapped].
CONCRETE, WOOD, METAL = 1, 53, 55

# Park editor categories (2026-12-09 forge): id, display. A model's `group` names its category.
CATEGORIES = [
    ('ramps', 'Ramps'),
    ('rails', 'Rails'),
    ('ledges', 'Ledges & blocks'),
    ('bowls', 'Bowls / pipes'),
    ('park', 'Park pieces'),
    ('misc', 'Misc'),
]

# id, menu text, category, model, kind (ramp / ledge / rail), material, why[, z_lift]
# z_lift (m, default 0) = how far the origin goes above the probed ground on a placement (a model centred on its
# origin, like the concrete pipe, would otherwise sit half in the ground). Ids are saved in ramps.json: never rename.
# 2026-12-09 forge: 26 models added from extracted/_analysis/engine-decomp/2026-12-09-forge/profiles*.tsv
# (tools/gen/scan_skate_palette_candidates.py).
CURATED = [
    ('kicker', 'Kicker 10 deg (0.9 m)', 'ramps', 'prop_am_racing_ramp_papa_3x5_10deg_01a', 'ramp', WOOD,
     'car racing ramp 3 x 5 m rising to 0.87 m: a long low launch ramp'),
    ('ramp20', 'Ramp 20 deg (1.7 m)', 'ramps', 'prop_am_racing_ramp_papa_3x5_20deg_01a', 'ramp', WOOD,
     'racing ramp 3 x 4.9 m rising to 1.73 m'),
    ('ramp30', 'Ramp 30 deg (2.5 m)', 'ramps', 'prop_am_racing_ramp_papa_3x5_30deg_01a', 'ramp', WOOD,
     'racing ramp 3 x 4.5 m rising to 2.50 m'),
    ('mega', 'Mega ramp (7.5 m)', 'ramps', 'prop_am_racing_ramp_papa_vicecity_01a', 'ramp', WOOD,
     'curved launch ramp 3 x 13.7 m, 7.5 m high (transition: a quarter pipe profile)'),
    ('wedge', 'Small wedge (0.6 m)', 'ramps', 'prop_am_bowling_ramp_01a', 'ramp', WOOD,
     'bowling-alley ramp 0.62 x 1.5 m rising to 0.60 m, flat top: a small kicker / wedge'),
    ('rail_crowd', 'Crowd barrier rail (1.0 m)', 'rails', 'prop_am_barrier_metal_01a', 'rail', METAL,
     'pedestrian barrier 2.5 m, top bar at 1.04 m (capsules -> box bar)'),
    ('rail_long', 'Construction rail (6 m)', 'rails', 'prop_am_con_railings_01a', 'rail', METAL,
     'construction handrail 6 m, top at 0.99 m; posts reach 0.42 m into the ground'),
    ('rail_3m', 'Construction rail (3 m)', 'rails', 'prop_am_con_railings_01b', 'rail', METAL,
     'construction handrail 3 m, top at 0.99 m (posts into the ground as 01a)'),
    ('rail_1m5', 'Construction rail (1.5 m)', 'rails', 'prop_am_con_railings_01c', 'rail', METAL,
     'construction handrail 1.5 m, top at 0.99 m'),
    ('bench', 'Bench ledge (0.45 m)', 'ledges', 'prop_am_bench_22a', 'ledge', WOOD,
     'park bench 2.3 m, flat top at 0.45 m (the ss_24 skate park bench)'),
    ('bench_flat', 'Flat bench (0.45 m)', 'ledges', 'prop_am_bench_09a', 'ledge', WOOD,
     'backless bench 1.9 m, flat top at 0.45 m (82 % of the up area on top)'),
    ('box_low', 'Low box (0.25 m)', 'ledges', 'prop_am_box_wood_step_01a', 'ledge', WOOD,
     'wooden step box 1.0 x 0.44 m, 0.25 m high'),
    ('cinder', 'Cinder block (0.22 m)', 'ledges', 'prop_am_breezeblock_01a', 'ledge', CONCRETE,
     'single breeze block 0.46 x 0.22 m, 0.22 m high'),
    ('sleeper', 'Rail sleeper curb (0.19 m)', 'ledges', 'prop_am_rail_sleepers_01a', 'ledge', WOOD,
     'railway sleeper 2.6 m long, 0.19 m high: a curb to grind'),
    ('block', 'Concrete block (0.8 m)', 'ledges', 'prop_am_cement_blocks_03a', 'ledge', CONCRETE,
     'stack of cement blocks 1.35 x 1.36 m, flat top at 0.80 m: a box'),
    ('crate', 'Wood crate box (0.87 m)', 'ledges', 'prop_am_crate_wood_04a', 'ledge', WOOD,
     'wooden crate 1.5 x 1.0 m, 0.87 m: a manual / grind box'),
    ('jersey', 'Jersey barrier (0.9 m)', 'ledges', 'prop_am_barrier_concrete_01a', 'ledge', CONCRETE,
     'concrete barrier 4.1 m, ridge at 0.92 m'),
    ('jersey_short', 'Jersey barrier short (0.9 m)', 'ledges', 'prop_am_barrier_concrete_03a', 'ledge', CONCRETE,
     'concrete barrier 2.1 m, top 0.91 m'),
    ('ledge_low', 'Tapered barrier (0.6 m)', 'ledges', 'prop_am_barrier_concrete_05a', 'ledge', CONCRETE,
     'low concrete barrier 4.1 m, 0.62 m high'),
    ('jersey_row', 'Barrier row platform (0.9 m)', 'ledges', 'prop_am_barrier_concrete_row_01a', 'ledge', CONCRETE,
     'row of barriers 4.1 x 5.9 m, flat top at 0.92 m (89 % of the up area on top): a big box'),
    ('pipe_big', 'Concrete pipe (2.2 m, inside)', 'bowls', 'prop_am_pipes_concrete_02a', 'ledge', CONCRETE,
     'single concrete pipe 2.16 m across, 2.6 m long, centred on its origin (z_lift 1.08): ride the inside', 1.08),
    ('pipe_stack', 'Concrete pipe stack (1.6 m)', 'bowls', 'prop_am_pipes_concrete_01a', 'ledge', CONCRETE,
     'stacked concrete pipes 3.7 x 2.9 m, 1.6 m high (bound z from -0.67: lifted)', 0.67),
    ('pipe_long', 'Long pipe stack (8 m)', 'bowls', 'prop_am_pipes_stack_06a', 'ledge', METAL,
     'stack of long pipes 8 m x 1.8 m, 1.7 m high'),
    ('park_jersey', 'Park jersey (0.9 m)', 'park', 'prop_am_barrier_concrete_03b', 'ledge', CONCRETE,
     'the ss_24 park\'s 2.1 m barrier, top 0.91 m'),
    ('park_blocks', 'Park block pile (1.0 m)', 'park', 'prop_am_cement_blocks_01a', 'ledge', CONCRETE,
     'the ss_24 park\'s cement block stack, 1.02 m'),
    ('park_wall', 'Park breeze wall (1.0 m)', 'park', 'prop_am_breezeblock_02b', 'ledge', CONCRETE,
     'the ss_24 park\'s breeze-block wall 1.2 m long, 0.98 m high'),
    ('park_rubble', 'Park block rubble (0.22 m)', 'park', 'prop_am_rub_blocks_01a', 'ledge', CONCRETE,
     'the ss_24 park\'s loose blocks 1.2 x 1.2 m, 0.22 m'),
    ('park_fence', 'Park fence rail (1.9 m)', 'park', 'prop_am_fence_rail_09b', 'rail', METAL,
     'the ss_24 park\'s railing fence 2.5 m, 1.93 m high'),
    ('park_dumpster', 'Park dumpster (2.1 m)', 'park', 'prop_am_dumpster_02b', 'ledge', METAL,
     'the ss_24 park\'s dumpster 2.1 x 1.9 m, 2.06 m'),
    ('park_busstop', 'Park bus stop (roof 4.2 m)', 'park', 'prop_am_busstop_02a', 'ledge', METAL,
     'the ss_24 park\'s bus stop: roof edges grind (4 template rails), 4.6 x 3.0 m'),
    ('pallet', 'Pallet (0.16 m)', 'misc', 'prop_am_pallet_02a', 'ledge', WOOD,
     'pallet 1.1 x 1.3 m, 0.16 m: manual pad'),
    ('picnic', 'Picnic table (0.76 m)', 'misc', 'prop_am_table_picnic_01a', 'ledge', WOOD,
     'picnic table: top 0.76 m, benches 0.45 m'),
    ('table_box', 'Table box (0.75 m)', 'misc', 'prop_am_rub_table_01a', 'ledge', WOOD,
     'square table 1 x 1 m, flat top at 0.75 m (98 % of the up area on top)'),
    ('tyre_block', 'Tyre wall block (1.1 m)', 'misc', 'prop_am_tyrewall_block_01a', 'ledge', WOOD,
     'race tyre-wall block 1.7 x 1.7 m, flat top 1.07 m'),
    ('dumpster', 'Dumpster (1.9 m)', 'misc', 'prop_am_dumpster_01a', 'ledge', METAL,
     'dumpster 2.1 x 1.5 m, 1.92 m'),
    ('stairs', 'Stair set (3.8 m)', 'misc', 'prop_am_trailer_stairs_02a', 'ledge', METAL,
     'trailer stairs 4.5 x 1.7 m up to a 3.8 m landing (handrails)'),
    ('wall_block', 'Concrete wall block (3 m)', 'misc', 'prop_am_statue_block_01a', 'ledge', CONCRETE,
     'plinth block 6 x 1 m, 3 m high: a wall to wallride, top 3 m'),
]
# Looked at, not taken (2026-12-09 profiles; the same decoder)
REJECTED = [
    ('prop_am_racing_ramp_3x5_10deg_01a', 'collision bbox z -1.49..2.35 with a ridge across: not a flat ramp as modelled'),
    ('prop_am_racing_ramp_3x5_20deg_01a', 'same ramp as papa_3x5_20deg (0..1.71 m): duplicate'),
    ('prop_am_ramp_boat_01a', 'boat trailer ramp, bound z -3.21..3.12: tilted, not a ground ramp'),
    ('prop_am_ramp_boat_02a', 'boat launch ramp 11.5 x 6.7 m, 1.2 m of it below z 0 (meant to enter water)'),
    ('prefab_am_scaffold_ramp_set_01', 'scaffold stair ramps, 9324 triangles, 7 m high scaffolding'),
    ('prop_am_cement_blocks_04b', '1.62 m high'),
    ('prop_am_bleachers_01a', 'two-tier seats 0.45 / 0.86 m: the bench is simpler'),
    ('prop_am_steps_airport_01a', '0.76 m long step set, 1290 triangles'),
    ('prop_am_bikerack_02a', 'only 0.4 m long'),
    ('prop_am_bikerack_04a', 'wave rack, 7704 triangles'),
    ('prop_am_plywood_01a', 'a flat sheet on the ground (1 cm)'),
    ('prop_am_fencetech_rail_02_3m', 'fence 2.2 m high'),
    ('*funbox* / *halfpipe* / *quarter* (props)', 'no such props in the archives (vicerpf find)'),
    # 2026-12-09 forge (profiles in extracted/_analysis/engine-decomp/2026-12-09-forge/)
    ('ss_24_ground_structure_01* / ss_24_pipe_01 (the skate park own pieces)',
     'map drawables: no embedded bound (collision lives in the ss_24 *.zbn map files) and no object archetype record in '
     'a props _metadata archive: not requestable as objects. The park category uses the props the park places instead'),
    ('prop_am_bike_ramp_01a', 'only 0.15 m high, bound z from -0.09'),
    ('prop_am_con_railings_01h / 01j / 03* / 04a', 'stair / post pieces: 1.5 .. 3.7 m tall, not a flat top rail'),
    ('prop_am_fence_rail_01a .. 10a', 'fences 1.5 .. 3.5 m high (09b kept as the park piece)'),
    ('prop_am_bench_01a / 02a / 05a / 15a / wood_01a', 'backrests to 1.0 .. 1.4 m: no flat top ledge'),
    ('prop_am_trailer_stairs_01a / 01b / 01c', '4300 .. 5700 triangles, 4.3 .. 5.9 m: 02a kept'),
    ('prop_am_pallet_stack_01a', '8568 triangles'),
    ('prop_am_wall_concrete_backdrop_01a', 'a single 2-triangle plane (one-sided wall)'),
    ('prop_am_groundpipe_01a / 02a', '0.36 .. 0.9 m long'),
]


# ---- maths ----
def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def add(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def mul(a, s): return (a[0] * s, a[1] * s, a[2] * s)
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def length(a): return math.sqrt(dot(a, a))


def norm(a):
    n = length(a)
    return (a[0] / n, a[1] / n, a[2] / n) if n > 1e-12 else (0.0, 0.0, 0.0)


def tri_n(t):
    return cross(sub(t[1], t[0]), sub(t[2], t[0]))


def flip(t):
    return (t[0], t[2], t[1])


# ---- bound walk (zbn._walk with the child type kept) ----
class Child:
    def __init__(self, kind, tris, prims):
        self.kind = kind      # 'convex' | 'bvh' | 'box' | 'tube'
        self.tris = tris
        self.prims = prims    # tube: (p0, p1, r, capsule)


def tube(p0, p1, r, capsule):
    if capsule:  # flat caps pushed out by r instead of sphere fans
        w = norm(sub(p1, p0))
        if length(w) > 0:
            p0, p1 = sub(p0, mul(w, r)), add(p1, mul(w, r))
    return zbn.tube_tris(p0, p1, r, 'flat', SEG)


def walk(b, o, mat, out, counts):
    t = b[o + 0x10]
    counts[t] = counts.get(t, 0) + 1
    if t == zbn.T_COMPOSITE:
        arr, mats = zbn._ptr(b, o + 0x70), zbn._ptr(b, o + 0x78)
        for i in range(zbn._u16(b, o + 0x9A)):
            c = zbn._ptr(b, arr + 8 * i)
            if c is None:
                continue
            m = None
            if mats is not None:
                v = struct.unpack_from('<16f', b, mats + 0x40 * i)
                m = [v[0:3], v[4:7], v[8:11], v[12:15]]
            walk(b, c, zbn._mul(mat, m), out, counts)
        return
    if t in (zbn.T_GEOM, zbn.T_BVH):
        p = zbn.Part()
        zbn._geometry(b, o, mat, p)
        V = p.verts
        tris, tubes = [], []
        for (pt, d) in p.polys:
            if pt == zbn.P_TRI:
                tris.append((V[d['v'][0]], V[d['v'][1]], V[d['v'][2]]))
            elif pt == zbn.P_BOX:
                out.append(Child('box', zbn.box_tris([V[i] for i in d['v']]), None))
            elif pt in (zbn.P_CAPSULE, zbn.P_CYLINDER):
                tubes.append((V[d['v'][0]], V[d['v'][1]], d['r'], pt == zbn.P_CAPSULE))
            else:  # sphere
                c, r = V[d['v'][0]], d['r']
                out.append(Child('tube', tube(sub(c, (0, 0, r)), add(c, (0, 0, r)), r, False), (c, c, r, True)))
        if tris:
            out.append(Child('convex' if t == zbn.T_GEOM else 'bvh', tris, None))
        for tb in tubes:
            out.append(Child('tube', tube(*tb), tb))
        return
    mn, mx = zbn._vec(b, o + 0x30), zbn._vec(b, o + 0x20)
    if t == zbn.T_BOX:
        loc = [(mn[0], mn[1], mn[2]), (mx[0], mx[1], mn[2]), (mx[0], mn[1], mx[2]), (mn[0], mx[1], mx[2])]
        out.append(Child('box', zbn.box_tris([zbn._xf(mat, q) for q in loc]), None))
    elif t in zbn.ROUND:
        cx, cy, cz = [(mn[k] + mx[k]) * 0.5 for k in range(3)]
        r, hy = (mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5
        if t == 0:
            c = zbn._xf(mat, (cx, cy, cz))
            out.append(Child('tube', tube(sub(c, (0, 0, r)), add(c, (0, 0, r)), r, False), (c, c, r, True)))
        else:
            h = max(0.0, hy - r) if t == 1 else hy
            a, c = zbn._xf(mat, (cx, cy - h, cz)), zbn._xf(mat, (cx, cy + h, cz))
            out.append(Child('tube', tube(a, c, r, t == 1), (a, c, r, t == 1)))
    else:
        raise ValueError('bound type %d at %#x not decoded' % (t, o))


def ray_hits(tris, o, d, skip):
    """Any triangle (other than index `skip`) hit by the ray o + s d, s > 1e-4 (Moller-Trumbore)."""
    for i, t in enumerate(tris):
        if i == skip:
            continue
        e1, e2 = sub(t[1], t[0]), sub(t[2], t[0])
        p = cross(d, e2)
        det = dot(e1, p)
        if abs(det) < 1e-12:
            continue
        inv = 1.0 / det
        s = sub(o, t[0])
        u = dot(s, p) * inv
        if u < 0 or u > 1:
            continue
        q = cross(s, e1)
        v = dot(d, q) * inv
        if v < 0 or u + v > 1:
            continue
        if dot(e2, q) * inv > 1e-4:
            return True
    return False


def outward(ts, stats):
    """A convex solid's triangles wound outward from its centroid."""
    if not ts:
        return []
    cen = mul(tuple(sum(v[k] for t in ts for v in t) for k in range(3)), 1.0 / (3 * len(ts)))
    out = []
    for t in ts:
        m = mul(add(add(t[0], t[1]), t[2]), 1.0 / 3)
        n = tri_n(t)
        d = dot(norm(n), sub(m, cen))
        if abs(d) < 1e-3:  # a flat part (ramp20 / 30: the slope is a 2-triangle convex plane): face up
            d = n[2]
        if d < 0:
            t = flip(t)
            stats['convex_flipped'] += 1
        out.append(t)
    return out


def build(children, log):
    """Final model-space triangles with outward / up-facing winding; rail bars boxed."""
    allv = [v for c in children for t in c.tris for v in t]
    zmax = max(v[2] for v in allv)
    tris = []
    stats = {'convex_flipped': 0, 'bvh_up': 0, 'bvh_down': 0, 'bvh_kept': 0, 'bars_boxed': 0}
    bars = []
    bvh_idx = []
    for c in children:
        if c.kind == 'tube' and c.prims:
            p0, p1, r, _cap = c.prims
            d = sub(p1, p0)
            L = length(d)
            if L > 0.3 and r <= 0.1 and abs(d[2]) / L < 0.17 and max(p0[2], p1[2]) + r >= zmax - 0.05:
                bars.append(c)
    for c in children:
        if c in bars:
            p0, p1, r, cap = c.prims
            w = norm(sub(p1, p0))
            if cap:
                p0, p1 = sub(p0, mul(w, r)), add(p1, mul(w, r))
            side = norm(cross(w, (0.0, 0.0, 1.0)))
            up = cross(side, w)
            if up[2] < 0:
                up = mul(up, -1)
            m = mul(add(p0, p1), 0.5)
            hl = length(sub(p1, p0)) * 0.5
            corners = []
            for sx in (-1, 1):
                for sy in (-1, 1):
                    for sz in (-1, 1):
                        corners.append(add(add(add(m, mul(w, sx * hl)), mul(side, sy * r)), mul(up, sz * r)))
            # four mutually non-adjacent corners (zbn.box_tris convention): (-,-,-), (+,+,-), (+,-,+), (-,+,+)
            q = [corners[0], corners[6], corners[5], corners[3]]
            tris += outward(zbn.box_tris(q), stats)
            stats['bars_boxed'] += 1
            log('    top bar %.2f m long, r %.3f at z %.3f -> box bar (flat top, vertical sides)'
                % (2 * hl, r, m[2] + r))
            continue
        if c.kind in ('convex', 'box', 'tube'):  # convex solids: wound outward from their centroid (zbn.box_tris'
            tris += outward(c.tris, stats)       # winding flips with the corner handedness: ramp20 / 30 slope boxes)
        else:
            if c.kind == 'bvh':
                bvh_idx.extend(range(len(tris), len(tris) + len(c.tris)))
            tris += c.tris
    # BVH meshes: up / down by what lies above / below the triangle (rays against the whole model)
    if bvh_idx:
        for i in bvh_idx:
            t = tris[i]
            n = norm(tri_n(t))
            if abs(n[2]) <= 0.2:
                stats['bvh_kept'] += 1
                continue
            m = mul(add(add(t[0], t[1]), t[2]), 1.0 / 3)
            up_clear = not ray_hits(tris, add(m, (0, 0, 1e-3)), (0.0, 0.0, 1.0), i)
            dn_clear = not ray_hits(tris, sub(m, (0, 0, 1e-3)), (0.0, 0.0, -1.0), i)
            if up_clear and not dn_clear and n[2] < 0:
                tris[i] = flip(t)
                stats['bvh_up'] += 1
            elif dn_clear and not up_clear and n[2] > 0:
                tris[i] = flip(t)
                stats['bvh_down'] += 1
            else:
                stats['bvh_kept'] += 1
    # drop degenerate
    tris = [t for t in tris if length(tri_n(t)) > 1e-8]
    return tris, stats


def forward_axis(tris, kind, lo, hi):
    """(axis 0 / 1, sign) the plugin aligns with the player's forward."""
    if kind == 'ramp':
        acc = [0.0, 0.0]
        for t in tris:
            n = tri_n(t)
            a = length(n) * 0.5
            n = norm(n)
            if 0.5 < n[2] < 0.995:
                acc[0] -= n[0] * a  # a slope rising toward +x has a normal leaning to -x
                acc[1] -= n[1] * a
        ax = 0 if abs(acc[0]) > abs(acc[1]) else 1
        return ax, (1 if acc[ax] > 0 else -1), acc
    ext = (hi[0] - lo[0], hi[1] - lo[1])
    return (0 if ext[0] >= ext[1] else 1), 1, list(ext)


def top_profile(tris, lo, hi, ax, sgn, n=10):
    """Top height along the forward axis (centre line), for the JSON / log."""
    out = []
    oth = 1 - ax
    c = (lo[oth] + hi[oth]) * 0.5
    for i in range(n + 1):
        f = i / n
        s = lo[ax] + (hi[ax] - lo[ax]) * (f if sgn > 0 else 1 - f)
        x, y = (s, c) if ax == 0 else (c, s)
        best = None
        for t in tris:
            a, b, cc = t
            d = (b[1] - cc[1]) * (a[0] - cc[0]) + (cc[0] - b[0]) * (a[1] - cc[1])
            if abs(d) < 1e-12:
                continue
            l1 = ((b[1] - cc[1]) * (x - cc[0]) + (cc[0] - b[0]) * (y - cc[1])) / d
            l2 = ((cc[1] - a[1]) * (x - cc[0]) + (a[0] - cc[0]) * (y - cc[1])) / d
            l3 = 1 - l1 - l2
            if min(l1, l2, l3) < -1e-6:
                continue
            z = l1 * a[2] + l2 * b[2] + l3 * cc[2]
            best = z if best is None or z > best else best
        out.append(None if best is None else round(best, 3))
    return out


def extract(entry):
    arch, name = entry.rsplit('/', 1)
    dst = os.path.join(EXTRACT, *arch.split('/'), name)
    if not os.path.exists(dst):
        subprocess.run([VICERPF, 'extract', P.game(arch), '-o', EXTRACT, '-p', name],
                       cwd=ROOT, capture_output=True, text=True)
    return dst if os.path.exists(dst) else None


def f4(x):
    s = '%.4f' % x
    if s == '-0.0000':
        s = '0.0000'
    s = s.rstrip('0')
    if s.endswith('.'):
        s += '0'  # C++ needs a decimal point before the f suffix ("1.0f", not "1f")
    return s + 'f'


def write_header(path, rows):
    lines = []
    lines.append('// GENERATED by tools/gen/gen_skate_ramp_models.py (%s). Do not edit: rerun the generator.'
                 % time.strftime('%Y-%m-%d %H:%M'))
    lines.append('// 2026-12-09 ramps: placeable ramp / ledge / rail props and their exact collision (model space,')
    lines.append('// metres, z up), decoded from each model\'s own phBound. Game-derived data (GTA VI 1.0.2.1).')
    lines.append('// Winding: outward / up-facing (see the generator). kind: 0 ramp, 1 ledge, 2 rail. fwd: the model axis')
    lines.append('// (0 x, 1 y) and sign the plugin lines up with the player\'s facing (ramps: the way they rise).')
    lines.append('#pragma once')
    lines.append('')
    lines.append('#include <cstdint>')
    lines.append('')
    lines.append('namespace ramp_data {')
    lines.append('')
    lines.append('struct Model {')
    lines.append('    const char* id;       // ini / json name')
    lines.append('    const char* display;  // menu text')
    lines.append('    const char* group;    // category id (kCategories)')
    lines.append('    const char* name;     // archetype')
    lines.append('    uint64_t key;         // name64 (GET_ENTITY_MODEL / REQUEST_MODEL)')
    lines.append('    uint8_t kind;         // 0 ramp, 1 ledge, 2 rail')
    lines.append('    uint8_t material;     // SK8V surface id')
    lines.append('    uint8_t fwd_axis;     // 0 x, 1 y')
    lines.append('    int8_t fwd_sign;      // +1 / -1')
    lines.append('    float lo[3], hi[3];   // bbox of the triangles')
    lines.append('    float arch_lo[3], arch_hi[3];  // archetype record box (drawable extents)')
    lines.append('    uint32_t first, count;         // triangles in kTris (9 floats each)')
    lines.append('    uint8_t category;              // index into kCategories (2026-12-09 forge)')
    lines.append('    float z_lift;                  // origin height above the probed ground on placement (m)')
    lines.append('};')
    lines.append('')
    lines.append('struct Category {')
    lines.append('    const char* id;')
    lines.append('    const char* display;')
    lines.append('};')
    lines.append('inline constexpr Category kCategories[] = {')
    for cid, cdisp in CATEGORIES:
        lines.append('    {"%s", "%s"},' % (cid, cdisp))
    lines.append('};')
    lines.append('inline constexpr int kCategoryCount = static_cast<int>(sizeof(kCategories) / sizeof(kCategories[0]));')
    lines.append('')
    total = sum(len(r['tris']) for r in rows)
    lines.append('inline constexpr uint32_t kTriCount = %du;' % total)
    lines.append('inline constexpr float kTris[%d] = {' % (total * 9))
    for r in rows:
        lines.append('    // %s (%s): %d triangles' % (r['id'], r['name'], len(r['tris'])))
        for t in r['tris']:
            lines.append('    ' + ', '.join(f4(c) for v in t for c in v) + ',')
    lines.append('};')
    lines.append('')
    lines.append('inline constexpr Model kModels[] = {')
    first = 0
    kinds = {'ramp': 0, 'ledge': 1, 'rail': 2}
    for r in rows:
        al = r['arch_lo'] or r['lo']
        ah = r['arch_hi'] or r['hi']
        cat = [c for c, _d in CATEGORIES].index(r['group'])
        lines.append('    {"%s", "%s", "%s", "%s", 0x%016XULL, %d, %d, %d, %d, {%s}, {%s}, {%s}, {%s}, %du, %du, %d, %s},'
                     % (r['id'], r['display'], r['group'], r['name'], r['key'], kinds[r['kind']], r['material'],
                        r['fwd_axis'], r['fwd_sign'], ', '.join(f4(x) for x in r['lo']),
                        ', '.join(f4(x) for x in r['hi']), ', '.join(f4(x) for x in al), ', '.join(f4(x) for x in ah),
                        first, len(r['tris']), cat, f4(r['z_lift'])))
        first += len(r['tris'])
    lines.append('};')
    lines.append('inline constexpr int kModelCount = static_cast<int>(sizeof(kModels) / sizeof(kModels[0]));')
    lines.append('')
    lines.append('}  // namespace ramp_data')
    lines.append('')
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines))


def write_bin(path, rows):
    """2026-12-09 runtime-data: ramp_models.bin (layout in the module doc), the same values as write_header."""
    w = DF.Writer()
    w.u32(len(CATEGORIES))
    for cid, cdisp in CATEGORIES:
        w.str(cid)
        w.str(cdisp)
    w.u32(sum(len(r['tris']) for r in rows))
    for r in rows:
        for t in r['tris']:
            for v in t:
                for c in v:
                    w.f32(f4(c))
    first = 0
    kinds = {'ramp': 0, 'ledge': 1, 'rail': 2}
    for r in rows:
        al = r['arch_lo'] or r['lo']
        ah = r['arch_hi'] or r['hi']
        for s in (r['id'], r['display'], r['group'], r['name']):
            w.str(s)
        w.u64(r['key'])
        w.u8(kinds[r['kind']])
        w.u8(r['material'])
        w.u8(r['fwd_axis'])
        w.i8(r['fwd_sign'])
        for vec in (r['lo'], r['hi'], al, ah):
            for x in vec:
                w.f32(f4(x))
        w.u32(first)
        w.u32(len(r['tris']))
        w.u8([c for c, _d in CATEGORIES].index(r['group']))
        w.f32(f4(r['z_lift']))
        first += len(r['tris'])
    return DF.write_file(path, b'SKRM', len(rows), w.b, P.GAME_EXE)


def check_header(path, rows):
    """Round trip: parse the header's float table and model rows back and compare."""
    text = open(path, encoding='utf-8').read()
    body = text.split('kTris[', 1)[1].split('};', 1)[0]
    body = re.sub(r'//[^\n]*', '', body.split('{', 1)[1])
    vals = [float(x.rstrip('f')) for x in re.findall(r'-?\d+(?:\.\d+)?f', body)]
    models = re.findall(r'\{"(\w+)", "[^"]*", "\w+", "(\w+)", 0x([0-9A-F]{16})ULL, (\d), (\d+), (\d), (-?\d), '
                        r'\{([^}]*)\}, \{([^}]*)\}, \{[^}]*\}, \{[^}]*\}, (\d+)u, (\d+)u, \d+, -?[\d.]+f\}', text)
    ok = len(models) == len(rows)
    worst = 0.0
    for (mid, name, key, _k, _m, _ax, _sg, lo, hi, first, count), r in zip(models, rows):
        first, count = int(first), int(count)
        ok &= mid == r['id'] and int(key, 16) == r['key'] and count == len(r['tris'])
        seg = vals[first * 9:(first + count) * 9]
        for i, t in enumerate(r['tris']):
            for j in range(3):
                for k in range(3):
                    worst = max(worst, abs(seg[i * 9 + j * 3 + k] - t[j][k]))
    ok &= len(vals) == sum(len(r['tris']) for r in rows) * 9
    return ok, worst, len(models), len(vals) // 9


def read_picks(labels_text, names_text, taken):
    """World-label park picks (2026-12-11): objects marked "Park editor: <category>" in the world-label editor
    (tools/luau/world_labels.luau) -> (CURATED-style rows, skipped lines). Model key -> name through the bounds cache
    names.tsv (key64<TAB>name); id = the model name (stable in ramps.json). Same rule as ramps.rs read_picks."""
    names = {}
    for ln in names_text.splitlines():
        f = ln.split('\t')
        if not ln.startswith('#') and len(f) >= 2:
            try:
                names[int(f[0].strip(), 16)] = f[1].strip()
            except ValueError:
                pass
    picks, skipped = [], []
    try:
        labels = json.loads(labels_text).get('labels') or []
    except ValueError as e:
        return picks, ['world_labels.json unreadable: %s' % e]
    cats = [c for c, _d in CATEGORIES]
    for lab in labels:
        group = lab.get('park')
        if not isinstance(group, str) or group in ('', 'no'):
            continue
        what = 'label #%s (%s)' % (lab.get('id', 0), lab.get('desc', ''))
        try:
            key = int(str(lab.get('model'))[2:], 16) if lab.get('etype') == 3 else None
        except ValueError:
            key = None
        if key is None:
            skipped.append('%s: not an object with a model key' % what)
        elif group not in cats:
            skipped.append('%s: unknown park category %s' % (what, group))
        elif key not in names:
            skipped.append('%s: no name for 0x%016X in the bounds cache names.tsv' % (what, key))
        elif names[key] in taken or any(p[3] == names[key] for p in picks):
            skipped.append('%s: %s is already in the palette' % (what, names[key]))
        else:
            name = names[key]
            kind, mat = {'rails': ('rail', METAL), 'ledges': ('ledge', CONCRETE)}.get(group, ('ramp', CONCRETE))
            picks.append((name, lab.get('desc') or name, group, name, kind, mat, 'world %s pick' % what))
    return picks, skipped


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--header', default=OUT_HDR)
    ap.add_argument('--bin', default=OUT_BIN)
    ap.add_argument('--json', default=OUT_JSON)
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()

    def log(s):
        print(s)

    log('gen_skate_ramp_models %s' % time.strftime('%Y-%m-%d %H:%M:%S'))
    # world-label park picks (2026-12-11): appended after CURATED; a pick that fails is skipped, never fatal
    labels = os.path.join(P.BIN, 'scripts', '.data', 'world_labels.json')
    picks, skipped = [], []
    if os.path.isfile(labels):
        names = os.path.join(P.BIN, 'plugins', 'skate', 'cache', 'bounds', 'names.tsv')
        names_text = open(names, encoding='utf-8').read() if os.path.isfile(names) else ''
        picks, skipped = read_picks(open(labels, encoding='utf-8').read(), names_text, [c[3] for c in CURATED])
    log('park picks: %d from %s (%d skipped)' % (len(picks), labels, len(skipped)))
    for s in skipped:
        log('  pick skipped: %s' % s)
    rows = []
    for i, row in enumerate(CURATED + picks):
        mid, display, group, name, kind, material, why = row[:7]
        z_lift = row[7] if len(row) > 7 else 0.0

        # the plugin rejects the whole file past these (src/skate_data.hpp kMaxModels / kMaxPerCategory)
        if i >= len(CURATED) and (len(rows) >= 64 or sum(1 for r in rows if r['group'] == group) >= 12):
            log('  pick skipped: %s: the %s section is full (12 per section, 64 in all)' % (mid, group))
            continue

        def fail(msg):
            log(('  pick skipped: ' if i >= len(CURATED) else '') + msg)
            if i < len(CURATED):
                sys.exit(1)
        entry = bm.find_entry(name)
        if not entry:
            fail('%s: %s NOT FOUND' % (mid, name))
            continue
        path = extract(entry)
        if not path:
            fail('%s: extract failed (%s)' % (mid, entry))
            continue
        b = open(path, 'rb').read()
        roots = zbn.find_embedded(b, len(b))
        if not roots:
            fail('%s: %s has no embedded bound: rejected (drawable only)' % (mid, name))
            continue
        children, counts = [], {}
        try:
            walk(b, roots[0], None, children, counts)
            tris, st = build(children, log) if any(c.tris for c in children) else ([], {})
        except Exception as e:  # noqa: BLE001  (a pick's bound the decoder does not know)
            if i < len(CURATED):
                raise
            log('  pick skipped: %s: bound not decoded (%s)' % (mid, e))
            continue
        if not tris:
            fail('%s: %s: bound has no triangles (unsupported bound)' % (mid, entry))
            continue
        if i >= len(CURATED):
            log('  pick added: %s -> %s' % (name, group))
        xs = [v for t in tris for v in t]
        lo = [min(v[k] for v in xs) for k in range(3)]
        hi = [max(v[k] for v in xs) for k in range(3)]
        meta, alo, ahi, _bc, _br = bm.archetype(entry, name)
        ax, sgn, acc = forward_axis(tris, kind, lo, hi)
        prof = top_profile(tris, lo, hi, ax, sgn)
        key = bm.name64(name)
        up = sum(1 for t in tris if norm(tri_n(t))[2] > 0.65)
        down = sum(1 for t in tris if norm(tri_n(t))[2] < -0.65)
        log('%-10s %-42s 0x%016X %-60s' % (mid, name, key, entry))
        log('    bound: root %#x, child types %s -> %d children, %d triangles (%d up-facing, %d down-facing); %s'
            % (roots[0], dict(sorted(counts.items())), len(children), len(tris), up, down, st))
        log('    bbox (%.3f %.3f %.3f)..(%.3f %.3f %.3f); archetype %s..%s (%s)'
            % (*lo, *hi, ['%.3f' % v for v in alo] if alo else None, ['%.3f' % v for v in ahi] if ahi else None, meta))
        log('    forward %s%s (%s); top along forward: %s' % ('+' if sgn > 0 else '-', 'xy'[ax],
                                                              ', '.join('%.2f' % v for v in acc), prof))
        rows.append({'id': mid, 'display': display, 'group': group, 'name': name, 'kind': kind, 'material': material,
                     'why': why, 'z_lift': z_lift, 'key': key, 'key_hex': '0x%016X' % key, 'entry': entry, 'metadata': meta,
                     'arch_lo': alo, 'arch_hi': ahi, 'lo': lo, 'hi': hi, 'fwd_axis': ax, 'fwd_sign': sgn,
                     'top_profile': prof, 'child_types': {str(k): v for k, v in sorted(counts.items())},
                     'stats': st, 'up_facing': up, 'down_facing': down,
                     'tris': [tuple(tuple(round(c, 4) for c in v) for v in t) for t in tris]})
    os.makedirs(os.path.dirname(a.header), exist_ok=True)
    write_header(a.header, rows)
    log('header: %s (%d models, %d triangles)' % (a.header, len(rows), sum(len(r['tris']) for r in rows)))
    log('bin: %s (%d bytes)' % (a.bin, write_bin(a.bin, rows)))
    os.makedirs(os.path.dirname(a.json), exist_ok=True)
    js = {'generated': time.strftime('%Y-%m-%d %H:%M:%S'), 'tool': 'tools/gen/gen_skate_ramp_models.py',
          'note': 'game-derived (GTA VI 1.0.2.1): names, keys, boxes, collision triangle counts',
          'accepted': [{k: v for k, v in r.items() if k != 'tris'} | {'triangles': len(r['tris'])} for r in rows],
          'categories': [{'id': c, 'display': d, 'models': [r['id'] for r in rows if r['group'] == c]}
                         for c, d in CATEGORIES],
          'rejected': [{'name': n, 'why': w} for n, w in REJECTED]}
    with open(a.json, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(js, f, indent=1)
    log('json: %s' % a.json)
    if a.check:
        ok, worst, nm, nt = check_header(a.header, rows)
        log('check: header round trip %s: %d models, %d triangles, worst |delta| %.6f m' % ('OK' if ok else 'FAILED',
                                                                                          nm, nt, worst))
        if not ok:
            sys.exit(2)


if __name__ == '__main__':
    main()
