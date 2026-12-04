"""Read a GTA VI text table: the "global" resource (TOC name mm3("global") = 0x0691181643BACE08),
one per language archive inside data.rpf. Maps joaat(label) -> UTF-8 text.

Layout (Xbox 1.0.2.1, resource version as shipped; offsets into virtual + physical pages, virtual
pointers are 0x5xxxxxxx):
  +0x10  magic '0DRP'
  +0x38  u64 pointer to the block list, +0x4C u16 block count
  block  {u32 type, u32 size, u64 pointer}
         type 0x101  hash map: 272-byte groups of 16 control bytes (< 0x80 = slot used) and
                     16 slots {u32 label hash, u32 0, u64 value}
         type 0x10   string page: NUL-terminated UTF-8 strings. Pages are read in block order.
         other       gender / plural variant tables (0x10075946, 0x956A9DF5) and records (0xA8478889)
  value  string ordinal = value >> 24, counted over the strings of all pages in order.

Tables with variant blocks interleave extra strings in the pages, so the ordinals no longer line up.
They are rejected: parse() returns None and a reason, never wrong text.
"""
import struct

MAGIC = b'0DRP'
TYPE_MAP, TYPE_PAGE = 0x101, 0x10


def _ptr(p, size):
    if (p >> 28) != 5:
        return None
    o = p & 0x0FFFFFFF
    return o if o < size else None


def parse(b):
    """Return (dict hash->text, None) or (None, reason)."""
    if len(b) < 0x60 or b[0x10:0x14] != MAGIC:
        return None, 'no 0DRP magic'
    lst = _ptr(struct.unpack_from('<Q', b, 0x38)[0], len(b))
    cnt = struct.unpack_from('<H', b, 0x4C)[0]
    if lst is None or not 0 < cnt < 64:
        return None, 'bad block list'
    blocks = [struct.unpack_from('<IIQ', b, lst + 16 * i) for i in range(cnt)]
    maps = [x for x in blocks if x[0] == TYPE_MAP]
    pages = [x for x in blocks if x[0] == TYPE_PAGE]
    other = sorted('%08X' % x[0] for x in blocks if x[0] not in (TYPE_MAP, TYPE_PAGE, 0xA8478889, 0x99331089))
    if len(maps) != 1 or not pages:
        return None, 'expected one map and string pages'
    if other:
        return None, 'variant blocks ' + ','.join(other) + ' (ordinals would not line up)'
    strings = []
    for _, size, p in pages:
        o = _ptr(p, len(b))
        if o is None:
            return None, 'bad page pointer'
        part = b[o:o + size].split(b'\0')
        strings.extend(part[:-1])           # each page ends with a NUL: drop the empty tail
    _, msize, mp = maps[0]
    mo = _ptr(mp, len(b))
    out = {}
    for g in range(mo, mo + msize, 272):
        ctrl = b[g:g + 16]
        for s in range(16):
            if ctrl[s] < 0x80:
                h, _, v = struct.unpack_from('<IIQ', b, g + 16 + 16 * s)
                i = v >> 24
                if i >= len(strings):
                    return None, 'ordinal %d past %d strings' % (i, len(strings))
                out[h] = strings[i].decode('utf-8', 'replace')
    if len(strings) != len(out):
        return None, '%d strings for %d labels' % (len(strings), len(out))
    return out, None


def ascii_ratio(table):
    """Share of pure-ASCII texts: picks the English table among the languages."""
    if not table:
        return 0.0
    return sum(1 for t in table.values() if t.isascii()) / len(table)
