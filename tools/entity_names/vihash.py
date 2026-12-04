"""The two name hashes GTA VI uses for entity names (pure stdlib).

joaat(name)  32-bit Jenkins one-at-a-time of the lower-cased name (atStringHash). Text labels, weapon
             specs / kits / presets / recipes, loadouts, vehicle presets, most script hashes.
mm3(name)    low 64 bits of MurmurHash3_x64_128, seed 0, of the lower-cased name. Model keys (vehicles,
             peds, objects), RPF9 TOC entry names, script type ids.

Both lower-case ASCII only (A-Z), like the game. Input is a str (UTF-8 encoded) or bytes.
"""
_M = 0xFFFFFFFFFFFFFFFF
_C1, _C2 = 0x87C37B91114253D5, 0x4CF5AD432745937F
_LOWER = bytes(c + 32 if 65 <= c <= 90 else c for c in range(256))


def _b(name):
    b = name.encode('utf-8') if isinstance(name, str) else bytes(name)
    return b.translate(_LOWER)


def joaat(name):
    h = 0
    for c in _b(name):
        h = (h + c) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    return (h + (h << 15)) & 0xFFFFFFFF


def _rotl(x, r):
    return ((x << r) | (x >> (64 - r))) & _M


def _fmix(k):
    k ^= k >> 33; k = (k * 0xFF51AFD7ED558CCD) & _M
    k ^= k >> 33; k = (k * 0xC4CEB9FE1A85EC53) & _M
    return k ^ (k >> 33)


def mm3(name, seed=0):
    data = _b(name)
    n = len(data); h1 = h2 = seed
    nb = n // 16
    fb = int.from_bytes
    for i in range(0, nb * 16, 16):
        k1 = fb(data[i:i + 8], 'little'); k2 = fb(data[i + 8:i + 16], 'little')
        k1 = (_rotl((k1 * _C1) & _M, 31) * _C2) & _M; h1 ^= k1
        h1 = (_rotl(h1, 27) + h2) & _M; h1 = (h1 * 5 + 0x52DCE729) & _M
        k2 = (_rotl((k2 * _C2) & _M, 33) * _C1) & _M; h2 ^= k2
        h2 = (_rotl(h2, 31) + h1) & _M; h2 = (h2 * 5 + 0x38495AB5) & _M
    t = data[nb * 16:]
    if len(t) > 8:
        k2 = fb(t[8:], 'little')
        h2 ^= (_rotl((k2 * _C2) & _M, 33) * _C1) & _M
    if t:
        k1 = fb(t[:8], 'little')
        h1 ^= (_rotl((k1 * _C1) & _M, 31) * _C2) & _M
    h1 ^= n; h2 ^= n
    h1 = (h1 + h2) & _M; h2 = (h2 + h1) & _M
    h1 = _fmix(h1); h2 = _fmix(h2)
    return (h1 + h2) & _M


if __name__ == '__main__':      # self-test: values confirmed against the game (vehicle keys, text labels)
    assert mm3('airbus') == 0xEEBAE6AD3830E800, hex(mm3('airbus'))
    assert mm3('AIRBUS') == 0xEEBAE6AD3830E800
    assert mm3('216cstreamer') == 0xA10BB1F7EDA7D841
    assert mm3('global') == 0x0691181643BACE08          # RPF9 TOC name of the text table resource
    assert joaat('PROG_VEHICLES_AIRBUS') == 0xA8974BBF
    assert joaat('') == 0 and mm3('') == 0
    print('ok')
