"""py -I test_entity_names.py  -> prints ok. Pure unit tests, no game files needed."""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vihash, textdb, gen_entity_names as g


def build_table(labels, variant=False):
    """Synthetic text table in the shipped layout: one map block, one string page."""
    strings = b''.join(t.encode() + b'\0' for _, t in labels)
    groups = (len(labels) + 15) // 16 or 1
    mp = bytearray()
    for gi in range(groups):
        ctrl = bytearray(b'\x80' * 16); slots = bytearray(256)
        for s in range(16):
            i = gi * 16 + s
            if i < len(labels):
                h = vihash.joaat(labels[i][0])
                ctrl[s] = h & 0x7F
                struct.pack_into('<IIQ', slots, 16 * s, h, 0, (i << 24) | 1)
        mp += ctrl + slots
    MAP = 0x60; PAGE = MAP + len(mp); LST = (PAGE + len(strings) + 15) & ~15
    blocks = [(0x101, len(mp), 0x50000000 + MAP), (0x10, len(strings), 0x50000000 + PAGE)]
    if variant:
        blocks.append((0x10075946, 32, 0x50000000 + MAP))
    b = bytearray(LST + 16 * len(blocks))
    b[0x10:0x14] = textdb.MAGIC
    struct.pack_into('<Q', b, 0x38, 0x50000000 + LST)
    struct.pack_into('<H', b, 0x4C, len(blocks))
    b[MAP:MAP + len(mp)] = mp
    b[PAGE:PAGE + len(strings)] = strings
    for k, blk in enumerate(blocks):
        struct.pack_into('<IIQ', b, LST + 16 * k, *blk)
    return bytes(b)


def main():
    # hashes: values confirmed in game
    assert vihash.mm3('airbus') == 0xEEBAE6AD3830E800
    assert vihash.mm3('AirBus') == vihash.mm3('airbus')
    assert vihash.mm3('216cstreamer') == 0xA10BB1F7EDA7D841
    assert vihash.mm3('global') == 0x0691181643BACE08
    assert vihash.joaat('PROG_VEHICLES_AIRBUS') == 0xA8974BBF
    assert vihash.joaat('WEAPONSPEC_AUTORIFLE_ASSAULT_DEFAULT') == 0x5DD5E66D
    # 17+ byte names exercise both MurmurHash3 tail lanes
    for n in ('a' * k for k in range(0, 40)):
        assert 0 <= vihash.mm3(n) < 1 << 64

    labels = [('PROG_VEHICLES_AIRBUS', 'Whiffler Airport Bus'), ('PROG_VEHICLES_AKANE', 'Declasse Akane')] + \
             [('L%d' % i, 'text %d' % i) for i in range(40)]
    t, why = textdb.parse(build_table(labels))
    assert why is None, why
    assert t[vihash.joaat('PROG_VEHICLES_AIRBUS')] == 'Whiffler Airport Bus'
    assert t[vihash.joaat('L39')] == 'text 39' and len(t) == 42
    t, why = textdb.parse(build_table(labels, variant=True))
    assert t is None and 'variant' in why
    assert textdb.parse(b'\0' * 0x100)[0] is None

    v = g.variants('vehicles/airbus.yft')
    assert {'vehicles/airbus.yft', 'airbus.yft', 'airbus'} <= v
    assert 'AIRBUS' in g.variants('PROG_VEHICLES_AIRBUS')
    assert '216CSTREAMER' in g.variants('VEHICLESPEC_216CSTREAMER_BASE_SPEC_ITEM')
    assert g.pick({'b': {'x'}, 'aa': {'x', 'y'}}) == 'aa'
    assert g.pick({'bb': {'x'}, 'a': {'x'}}) == 'a'
    assert g.unesc(g.esc('a\tb\\n')) == 'a\tb\\n'
    n = g.Names(); n.add_bytes(b'\x00airbus\x00PROG_VEHICLES_AIRBUS\x01x\x00', 'rpf')
    assert set(n.src) == {'airbus', 'PROG_VEHICLES_AIRBUS'}
    # class spreading over archive groups
    mk = lambda h, c: ('m%d' % h, h, c, set(), [], set())
    models = [mk(h, 'ped' if h < g.GROUP_MIN else '') for h in range(30)] + [mk(100, ''), mk(101, 'vehicle')]
    groups = {('packs.rpf/x.rpf', 113): set(range(30)),
              ('anim.rpf/y.rpf', 67): set(range(30)) | {100},          # never spreads
              ('packs.rpf/z.rpf', 3): set(range(g.GROUP_MIN)) | {100, 101}}  # mixed: no spread
    out, spread = g.propagate(models, groups)
    cls = {m[1]: m[2] for m in out}
    assert all(cls[h] == 'ped' for h in range(30)) and cls[100] == '' and cls[101] == 'vehicle'
    assert spread == [('packs.rpf/x.rpf', 113, 'ped', 30, g.GROUP_MIN, 30 - g.GROUP_MIN)]
    assert 'group' in next(m for m in out if m[1] == 29)[3]
    # a group whose only known members got their class by spreading does not spread further
    groups[('packs.rpf/w.rpf', 114)] = set(range(g.GROUP_MIN, 30)) | {200}
    out, spread = g.propagate(models + [mk(200, '')], groups)
    assert {m[1]: m[2] for m in out}[200] == '' and len(spread) == 1
    print('ok')


if __name__ == '__main__':
    main()
