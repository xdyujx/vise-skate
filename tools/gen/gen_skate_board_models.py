"""vise-skate board picker: research of board-like GTA VI prop models (2026-12-09).

Game-derived names, hashes and sizes (GTA VI 1.0.2.1 archives): for the repo audit, the output is data read from the
game, not our own content.

For each candidate model name this script:
  1. finds the drawable (.zdr) or fragment (.zft) entry with vicerpf (`find`, archives under game/, batch LODs and
     core_bvh4 copies left out) -> proves the archive entry exists;
  2. computes the model key = low 64 bits of MurmurHash3 x64_128 of the lowercase name (seed 0), checked against
     mint_skateboards_dsp_01a = 0x6EFFD188BE34A35C (board.cpp kModel before 2026-12-10), and the joaat;
  3. reads the archetype record from the archive's sibling `<archive>_metadata.rpf/<archive>` entry (vicerpf cat):
     the record holds the name64 twice (+0x00 and +0x20 for fragments, +0x18 for drawables), then bbMin (+0x38),
     bbMax (+0x44), bsCentre (+0x50), bsRadius (+0x5C) as f32 [static: the layout matches the drawable boxes of every candidate below]. A record in a props
     archive's metadata = a base (object) archetype, not a ped (peds.meta) or vehicle (vehicles.meta);
  4. converts the drawable to glTF (vicerpf convert, game Z-up -> glTF Y-up: model = (gx, -gz, gy)) and measures, for
     the chosen up / nose axes, the deck top and bottom over the middle 30 % of the length, the lowest point overall
     and the width of the last 10 % at each end (the narrower end = the nose for surfboards).

Writes generated/data/board_models.json and prints the C++ rows for vise-skate board.cpp kModels (deck point, height
of the deck point above the lowest point, model sizes). Usage (from the workspace root):
  python -I tools/gen/gen_skate_board_models.py
"""
import json, os, struct, subprocess, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import skate_paths as P  # noqa: E402  (game dump, vicerpf, generated/ paths: setup.ps1)
ROOT = P.WORKROOT  # extraction caches live under generated/work
VICERPF = P.VICERPF
WORK = os.path.join(ROOT, 'extracted', '_analysis', 'board_models')
OUT = os.path.join(P.DATA, 'board_models.json')
DECK_HALF = 0.0059  # half thickness of the default deck (PORT.md section 9: C.y -0.0405, deck bottom -0.0464)

# id, display, model name, up axis, nose axis, carry (runtime carry transform makes sense), menu group (boards /
# jokes / weapons: the skate menu's sub-lists), verdict / why
# Axes are model axes as signed letters; across = up x nose. Chosen from the length profiles (print_profiles below):
# surfboards stand on their tail at z = 0 with the fins reaching +y there and the nose rocker curving to -y at the far
# end, so the deck faces -y and the nose is +z (also the narrower end); the boogie board is flat underneath (y -0.023
# all along) and domed on +y, wider at z = 0 (its nose); the ironing board's flat top is the y = 0 plane, legs on -y;
# the door's slab is 6.5 cm thick (handles to +-8.8 cm), hinge edge at x = 0.
CURATED = [
    ('surf_short', 'Surfboard (short)', 'prop_am_surfboard_03a', '-y', '+z', True, 'boards',
     'accepted: 1.82 m shortboard, the best ride size of the three'),
    ('surf', 'Surfboard', 'prop_am_surfboard_01a', '-y', '+z', True, 'boards', 'accepted: 2.41 m'),
    ('surf_long', 'Surfboard (long)', 'prop_am_surfboard_02a', '-y', '+z', False, 'boards',
     'accepted: 3.34 m longboard (too long to carry)'),
    ('boogie', 'Boogie board', 'prop_am_boogie_board_01a', '+y', '-z', True, 'boards', 'accepted: 1.00 x 0.56 m bodyboard'),
    ('plank', 'Plank', 'prop_am_wood_plank_ky35_01a', '+z', '+x', True, 'boards',
     'accepted: 1.24 x 0.28 m board lying flat, skateboard-like size'),
    ('plank_long', 'Plank (long)', 'prop_am_ld_mission_plank_01a', '+y', '+x', False, 'boards',
     'accepted: 2.37 x 0.17 m, modelled on edge (thin axis y), origin at its centre'),
    ('ironing', 'Ironing board', 'prop_am_iron_board_01a', '+y', '+z', True, 'boards', 'accepted (joke): 1.27 m, folded'),
    ('door', 'Door', 'prop_am_door_a1_01a_l', '+y', '+z', False, 'boards', 'accepted (joke): 2.20 x 1.00 m interior door'),
    ('mattress', 'Mattress', 'prop_am_rub_mattress_01a', '+z', '+x', False, 'boards',
     'accepted (joke): 2.09 x 1.56 m roadside mattress'),
    # 2026-12-09 joke boards (follow-up): group 'jokes' and 'weapons' (skate menu sub-lists)
    ('stop_plate', 'Stop sign', 'prop_am_sign_board_stop_01a', '+y', '+z', True, 'jokes',
     'accepted (joke): post-less octagonal stop plate 0.76 x 0.76 m, brackets on -y (down), top of the octagon forward'),
    ('stop_pole', 'Stop sign + pole', 'prop_am_sign_stop_01a', '+y', '+z', False, 'jokes',
     'accepted (joke): whole 3.39 m street sign lying flat, the plate leads, the rider stands on the post'),
    ('coffin', 'Coffin', 'prop_am_excon_coffin_01a', '+z', '+y', False, 'jokes',
     'accepted (joke): closed coffin 1.92 x 0.86 m, 0.46 m tall, ridden on the lid'),
    ('beer_pallet', 'Pallet of beer', 'prop_am_beer_disp_pallet_01a', '+z', '+y', False, 'jokes',
     'accepted (joke): 1.35 x 1.17 m pallet with a 1.2 m stack of beer, ridden on top'),
    ('tire', 'Giant tire', 'prop_am_excon_oversizedtire_01a', '+y', '+x', False, 'jokes',
     'accepted (joke): 3.64 m mining-truck tire lying flat (axle along y), ridden on the sidewall'),
    ('bbq', 'BBQ grill', 'prop_am_bbq_03a', '+z', '+x', False, 'jokes',
     'accepted (joke): 1.09 m barrel grill standing on its legs'),
    ('ar_adb', 'Assault rifle', 'w_ar_adb_01', '+z', '+x', True, 'weapons',
     'accepted (joke): whole-gun base drawable 0.94 m, upright (mag down), barrel forward'),
    ('ar_kozlov', 'AK rifle', 'w_ar_kozlov_01', '+z', '+x', True, 'weapons',
     'accepted (joke): whole-gun base drawable 0.90 m, upright, barrel forward'),
    ('sniper', 'Sniper rifle', 'w_sr_fairview_01', '+z', '+x', True, 'weapons',
     'accepted (joke): whole-gun base drawable 1.11 m, upright, barrel forward'),
    ('mg', 'Machine gun', 'w_mg_goodwin_01', '+z', '+x', True, 'weapons',
     'accepted (joke): whole-gun base drawable 0.97 m (box magazine to +y), upright, barrel forward'),
    ('bat', 'Baseball bat', 'w_me_baseballbat_01', '+y', '+z', True, 'weapons',
     'accepted (joke): 0.87 m bat lying on its side, the barrel end forward'),
    ('pool_cue', 'Pool cue', 'w_me_poolcue_01', '+y', '+z', True, 'weapons', 'accepted (joke): 1.50 m cue lying flat'),
    # 2026-12-09 boardload: the w_* gun base drawables (weapons.rpf) never finished REQUEST_MODEL in game (ar_adb,
    # ar_kozlov, sniper, mg: "not loaded after 300 ticks", vise.log 2026-12-09); the gun shop's display presets are
    # ordinary props (am_shop_gun.rpf + am_shop_gun_metadata, like the skateboard rack) with whole-gun meshes, same
    # axes as the w_* guns (magazine down -z, barrel +x). board.cpp uses them as the guns' substitutes (ModelDef alt).
    ('rifle', 'Assault rifle (shop)', 'w_preset_rifle_assault_01', '+z', '+x', True, 'weapons',
     'accepted (joke): gun-shop display assault rifle 0.77 m, a prop archetype (loads like the props)'),
    ('sniper_shop', 'Sniper rifle (shop)', 'w_preset_rifle_sniper_01', '+z', '+x', True, 'weapons',
     'accepted (joke): gun-shop display sniper rifle 1.08 m'),
    ('shotgun', 'Shotgun', 'w_preset_shotgun_01', '+z', '+x', True, 'weapons',
     'accepted (joke): gun-shop display shotgun 1.04 m'),
    ('shotgun_short', 'Shotgun (short)', 'w_preset_shotgun_short_01', '+z', '+x', True, 'weapons',
     'accepted (joke): gun-shop display short shotgun 0.58 m'),
]

# Checked and left out (name, why)
REJECTED = [
    ('mint_skateboards_dsp_02a', 'shop rack: several decks on one drawable (only 01a is rewritten into one board)'),
    ('mint_skateboards_dsp_03a', 'shop rack: several decks'),
    ('mint_skateboards_dsp_04a', 'shop rack, 1.74 m tall wall unit'),
    ('mint_surfboard_ceiling_01a', 'ceiling rack of several surfboards (2.4 x 1.05 x 0.76 m)'),
    ('mint_surfboard_ceiling_01b', 'ceiling rack of several surfboards'),
    ('prop_am_wood_plank_01a', 'plank standing on edge (2.44 m): ky35_01a / ld_mission_plank_01a lie flat'),
    ('prop_am_wood_plank_01b', 'plank, 3.33 m: too long'),
    ('prop_am_wood_plank_ky35_02a', 'a 6 cm wide batten, 0.88 m: too thin'),
    ('prop_am_pool_divingboard_01a', 'diving board with its stand (2.5 m, 0.35 m tall)'),
    ('prop_am_fence_wood_board_01a', 'fence panel 4.56 x 2.70 m'),
    ('prop_am_door_barn_01a_l', 'barn door 2.79 x 3.52 m: too big'),
    ('prop_am_kayak_paddle_01a', 'kayak paddle 2.29 x 0.18 m: a stick'),
    ('prop_am_table_tennis_paddle_01a', 'table tennis bat 0.28 m: too small'),
    ('prop_am_bfun_tray_waiter_01b', 'waiter tray 0.40 m with things on it (2 nodes)'),
    ('prop_am_bedtray_01a', 'hospital bed table 1.0 x 1.05 x 0.55 m'),
    # 2026-12-09 joke-board follow-up
    ('prop_am_sign_reg_stop_01a', 'another stop sign on a post (2.8 m): stop_pole / stop_plate cover it'),
    ('prop_am_sign_gunrange_stop_01a', 'gun-range stop board on legs 1.38 m tall'),
    ('prop_am_box_cardboard_flat_01a', 'a leaning stack of flattened boxes (0.25 m thick, standing 0.88 m), not a sheet'),
    ('prop_am_cage_pallet_01a', 'a 2 m tall cage on a pallet: the beer pallet reads better'),
    ('prop_am_flamingo_drink_float_01a', 'a drink-holder float 0.20 m: too small'),
    ('prop_am_beach_lg_float_01a', 'a 0.71 m beach float: too small'),
    ('prop_am_beach_lg_surf_01a', 'a 3.4 m surfboard lying fins up: same joke as surf_long'),
    ('w_me_golfclub_01', 'base drawable is an empty 4-vertex placeholder (archetype box 8 mm)'),
    ('w_sg_kozlov_01', 'shotgun 0.91 m: four rifles are enough'),
]
# Searched with no rideable hit: *sled*, *snowb*, *wake*, *longb*, *bodyboard*, *paddleboard*, *kneeb*, *skimb*,
# *hover*, *toboggan*, *skis* (vicerpf find over game/, 2026-12-09).

MASK = (1 << 64) - 1


def _fmix(k):
    k ^= k >> 33
    k = (k * 0xff51afd7ed558ccd) & MASK
    k ^= k >> 33
    k = (k * 0xc4ceb9fe1a85ec53) & MASK
    return k ^ (k >> 33)


def _rotl(x, r):
    return ((x << r) | (x >> (64 - r))) & MASK


def name64(s):
    """Low 64 bits of MurmurHash3 x64_128 (seed 0) of the lowercase name."""
    data = s.lower().encode()
    c1, c2 = 0x87c37b91114253d5, 0x4cf5ad432745937f
    h1 = h2 = 0
    n = len(data)
    for i in range(n // 16):
        k1, k2 = struct.unpack_from('<QQ', data, i * 16)
        k1 = (_rotl((k1 * c1) & MASK, 31) * c2) & MASK
        h1 = (((_rotl(h1 ^ k1, 27) + h2) & MASK) * 5 + 0x52dce729) & MASK
        k2 = (_rotl((k2 * c2) & MASK, 33) * c1) & MASK
        h2 = (((_rotl(h2 ^ k2, 31) + h1) & MASK) * 5 + 0x38495ab5) & MASK
    t = data[n // 16 * 16:]
    k1 = k2 = 0
    for i in range(len(t) - 1, 7, -1):
        k2 ^= t[i] << ((i - 8) * 8)
    if len(t) > 8:
        h2 ^= (_rotl((k2 * c2) & MASK, 33) * c1) & MASK
    for i in range(min(len(t), 8) - 1, -1, -1):
        k1 ^= t[i] << (i * 8)
    if t:
        h1 ^= (_rotl((k1 * c1) & MASK, 31) * c2) & MASK
    h1 ^= n
    h2 ^= n
    h1 = (h1 + h2) & MASK
    h2 = (h2 + h1) & MASK
    h1, h2 = _fmix(h1), _fmix(h2)
    return (h1 + h2) & MASK


def joaat(s):
    h = 0
    for ch in s.lower().encode():
        h = (h + ch) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    return (h + (h << 15)) & 0xFFFFFFFF


assert name64('mint_skateboards_dsp_01a') == 0x6EFFD188BE34A35C


def run(*args):
    return subprocess.run([VICERPF, *args], cwd=ROOT, capture_output=True, text=True).stdout


WEAPONS_RPF = 'data.rpf/models/weapons.rpf'


def find_entry(name):
    for ext in ('.zft', '.zdr'):
        hits = [h for h in run('find', P.GAME, name + ext).split()
                if (h.startswith('levels') or h.startswith(WEAPONS_RPF + '/')) and h.endswith('/' + name + ext)]
        if hits:
            return hits[0]
    return None


def archetype(entry, name):
    """bbMin, bbMax, bsCentre, bsRadius of the archetype record in the archive's _metadata sibling."""
    if entry.startswith(WEAPONS_RPF + '/'):
        return weapon_archetype(name)
    arch_rpf = entry.rsplit('/', 1)[0]                      # .../am_beach.rpf
    base = arch_rpf.rsplit('/', 1)[1][:-4]                 # am_beach
    meta = arch_rpf[:-4] + '_metadata.rpf/' + base
    os.makedirs(os.path.join(WORK, 'meta'), exist_ok=True)
    path = os.path.join(WORK, 'meta', base + '.bin')
    if not os.path.exists(path):
        data = subprocess.run([VICERPF, 'cat', P.GAME + '/' + meta], cwd=ROOT, capture_output=True).stdout
        open(path, 'wb').write(data)
    data = open(path, 'rb').read()
    key = struct.pack('<Q', name64(name))
    i = data.find(key)
    while i >= 0:
        # fragments (.zft): name64 again at +0x20, box at +0x38; drawables (.zdr): again at +0x18, box at +0x38
        for again in (0x20, 0x18):
            if data[i + again:i + again + 8] != key:
                continue
            v = struct.unpack_from('<10f', data, i + 0x38)
            ext = [v[k + 3] - v[k] for k in range(3)]
            if all(0 <= e < 100 for e in ext) and 0 < v[9] < 100:
                return meta, list(v[0:3]), list(v[3:6]), list(v[6:9]), v[9]
        i = data.find(key, i + 1)
    return meta, None, None, None, None


def weapon_archetype(name):
    """Weapon models (w_*): the archetype list is data.rpf/models/weapons.rpf/weapons.zmt (vicerpf refs: it names every
    w_ model); a record holds the name64 then bbMin at +0x58 and bbMax at +0x68 (vec3 + pad each) [static: matches the
    glTF extents of the base drawables measured below to the mm]. No sphere read (None)."""
    meta = WEAPONS_RPF + '/weapons.zmt'
    os.makedirs(os.path.join(WORK, 'meta'), exist_ok=True)
    path = os.path.join(WORK, 'meta', 'weapons.zmt.bin')
    if not os.path.exists(path):
        data = subprocess.run([VICERPF, 'cat', P.GAME + '/' + meta], cwd=ROOT, capture_output=True).stdout
        open(path, 'wb').write(data)
    data = open(path, 'rb').read()
    i = data.find(struct.pack('<Q', name64(name)))
    if i < 0:
        return meta, None, None, None, None
    bmin = list(struct.unpack_from('<3f', data, i + 0x58))
    bmax = list(struct.unpack_from('<3f', data, i + 0x68))
    if not all(0 <= bmax[k] - bmin[k] < 100 for k in range(3)):
        return meta, None, None, None, None
    return meta, bmin, bmax, [(bmin[k] + bmax[k]) / 2 for k in range(3)], None


def glb_vertices(entry):
    p = os.path.join(WORK, *entry.split('/')) + '.glb'
    if not os.path.exists(p):
        run('convert', P.GAME + '/' + entry, '-o', WORK)
    raw = open(p, 'rb').read()
    clen = struct.unpack_from('<I', raw, 12)[0]
    j = json.loads(raw[20:20 + clen])
    bin_off = 20 + clen + 8
    out = []
    for node in j['nodes']:
        if 'mesh' not in node:
            continue
        for pr in j['meshes'][node['mesh']]['primitives']:
            a = j['accessors'][pr['attributes']['POSITION']]
            bv = j['bufferViews'][a['bufferView']]
            off = bin_off + bv.get('byteOffset', 0) + a.get('byteOffset', 0)
            stride = bv.get('byteStride', 12)
            for k in range(a['count']):
                gx, gy, gz = struct.unpack_from('<3f', raw, off + k * stride)
                out.append((gx, -gz, gy))  # game model axes
    return out


AX = {'x': 0, 'y': 1, 'z': 2}


def axis(s):
    v = [0.0, 0.0, 0.0]
    v[AX[s[1]]] = -1.0 if s[0] == '-' else 1.0
    return v


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def measure(verts, up_s, nose_s):
    up, nose = axis(up_s), axis(nose_s)
    across = cross(up, nose)
    t = [dot(v, nose) for v in verts]
    u = [dot(v, up) for v in verts]
    w = [dot(v, across) for v in verts]
    t0, t1 = min(t), max(t)
    L = t1 - t0
    mid = (t0 + t1) / 2
    sel = [k for k in range(len(verts)) if abs(t[k] - mid) < 0.15 * L] or list(range(len(verts)))  # boxes: ends only
    wmid = (max(w[k] for k in sel) + min(w[k] for k in sel)) / 2
    half = (max(w[k] for k in sel) - min(w[k] for k in sel)) / 2
    # deck surface over the central 60 % of the width (leaves out door handles and rails at the edge)
    core = [k for k in sel if abs(w[k] - wmid) <= 0.6 * half + 1e-6] or sel
    top = max(u[k] for k in core)
    bot = min(u[k] for k in core)
    low = min(range(len(verts)), key=lambda k: u[k])

    def end_width(lo, hi):
        ks = [k for k in range(len(verts)) if lo <= t[k] <= hi]
        return max(w[k] for k in ks) - min(w[k] for k in ks) if ks else 0.0

    w_nose = end_width(t1 - 0.04 * L, t1)
    w_tail = end_width(t0, t0 + 0.04 * L)
    deck_u = top - DECK_HALF
    deck = [across[k] * wmid + up[k] * deck_u + nose[k] * mid for k in range(3)]
    return dict(length=L, width=max(w) - min(w), deck_top_mid=top, deck_bottom_mid=bot, lowest=min(u),
                thickness_mid=top - bot, deck_point=deck, deck_above_lowest=deck_u - min(u),
                end_width_nose=w_nose, end_width_tail=w_tail, lowest_at_length=(t[low] - t0) / L if L else 0.0)


def main():
    rows = []
    for cid, disp, name, up, nose, carry, group, why in CURATED:
        e = find_entry(name) or find_entry(name)  # one retry: a vicerpf find came back empty once (2026-12-09)
        if not e:
            sys.exit('%s: not found in the game archives (vicerpf find returned nothing): check VISE_SKATE_GAME / '
                     'VISE_SKATE_VICERPF and rerun' % name)
        meta, bmin, bmax, bsc, bsr = archetype(e, name)
        m = measure(glb_vertices(e), up, nose)
        rows.append(dict(id=cid, display=disp, name=name, name64='0x%016X' % name64(name), joaat='0x%08X' % joaat(name),
                         entry=e, metadata=meta, bb_min=bmin, bb_max=bmax, bs_centre=bsc, bs_radius=bsr,
                         size=[bmax[k] - bmin[k] for k in range(3)] if bmin else None, up=up, nose=nose, carry=carry,
                         group=group, verdict=why, **m))
    rej = []
    for name, why in REJECTED:
        e = find_entry(name)
        meta, bmin, bmax, _, _ = archetype(e, name) if e else (None, None, None, None, None)
        rej.append(dict(name=name, name64='0x%016X' % name64(name), entry=e, metadata=meta,
                        size=[bmax[k] - bmin[k] for k in range(3)] if bmin else None, verdict='rejected: ' + why))
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    json.dump(dict(note='Game-derived names, hashes and sizes (GTA VI 1.0.2.1), generated by '
                        'tools/gen/gen_skate_board_models.py on 2026-12-09', accepted=rows, rejected=rej),
              open(OUT, 'w', encoding='utf-8'), indent=1)
    for r in rows:
        print('%-11s %-30s %s size %s up %s nose %s | mid deck top %.3f bottom %.3f thick %.3f lowest %.3f | deck '
              'point (%.4f, %.4f, %.4f) %.4f above lowest (at %.2f of the length from the tail) | end widths nose %.3f '
              'tail %.3f | arch %s' % (
                  r['id'], r['name'], r['name64'], '(%.3f %.3f %.3f)' % tuple(r['size']) if r['size'] else None,
                  r['up'], r['nose'], r['deck_top_mid'], r['deck_bottom_mid'], r['thickness_mid'], r['lowest'],
                  *r['deck_point'], r['deck_above_lowest'], r['lowest_at_length'], r['end_width_nose'], r['end_width_tail'],
                  'ok' if r['bb_min'] else 'MISSING'))
    for r in rej:
        print('rejected %-32s %s %s %s' % (r['name'], r['name64'], r['size'] and '(%.2f %.2f %.2f)' % tuple(r['size']),
                                         'arch ok' if r['size'] else 'arch MISSING'))
    print('\n// C++ rows (board.cpp kModels)')
    for r in rows:
        print('    {"%s", "%s", "%s", %sull, "%s", "%s", {%.4ff, %.4ff, %.4ff}, %.4ff, %s, {%.3ff, %.3ff, %.3ff}, %s},' % (
            r['id'], r['display'], r['name'], r['name64'], r['up'], r['nose'], *r['deck_point'], r['deck_above_lowest'],
            'true' if r['carry'] else 'false', *r['size'], 'G_' + r['group']))
    print('wrote', OUT)


if __name__ == '__main__':
    sys.exit(main())
