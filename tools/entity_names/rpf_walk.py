"""Walk RPF9 archives in memory and yield every leaf entry's decoded payload.

Uses rpf9crypt / rpf9extract from the rpf9-decrypt folder (passed with --rpf9 or found next to the
analysis tree). Unlike rpf9extract.py it writes nothing to disk and keeps going when a nested archive
needs a key the key ring does not hold: such archives are reported, not fatal.

    for path, kind, payload in walk(archive_path, keyring, errors): ...

path    "<archive name>/<entry index>_<name hash>[.rpf/...]" (the name hash is the u64 file name hash)
kind    'rsc' (resource: virtual + physical pages), 'file' (plain or inflated file)
"""
import os, struct, sys


def load_rpf9(rpf9_dir):
    sys.path.insert(0, os.path.abspath(rpf9_dir))
    import rpf9crypt, rpf9extract            # noqa: E402  (path set above)
    return rpf9crypt, rpf9extract


def walk_toc(archive, keys, errors, mods):
    """Yield (archive_path, entry_index, name_hash, kind, rsc_version, size) for every entry of every
    archive, nested ones included, reading only the TOCs (cheap even for the 76 GB levels.rpf).
    kind is 'rsc', 'file' or 'archive'; rsc_version is the resource version byte (None otherwise)."""
    rpf9crypt, x = mods
    with open(archive, 'rb') as f:
        yield from _walk_toc(f, 0, keys, os.path.basename(archive), errors, mods)


def _walk_toc(f, base, keys, rel, errors, mods):
    rpf9crypt, x = mods
    try:
        arc = rpf9crypt.Archive(f, base, keys)
        entries = list(arc.entries())
    except Exception as ex:
        errors.append((rel, 'archive', repr(ex)))
        return
    for e in entries:
        rsc = e['cols'].get(x.COL_RSC)
        name = e['cols'].get(x.COL_NAME)
        nh = struct.unpack('<Q', name)[0] if name else None
        stem = '%04d_%s' % (e['i'], '%016x' % nh if nh is not None else 'noname')
        if rsc:
            vs = struct.unpack_from('<I', rsc, 0)[0]
            yield rel, e['i'], nh, 'rsc', rsc[16], vs & 0x7FFFFFF0
            continue
        if e['off'] is None:
            continue
        if not e.get('crypto'):
            f.seek(base + e['off'])
            if f.read(4) == b'9FPR':
                yield rel, e['i'], nh, 'archive', None, e['stored']
                yield from _walk_toc(f, base + e['off'], keys, rel + '/' + stem + '.rpf', errors, mods)
                continue
        yield rel, e['i'], nh, 'file', None, e['size']


def walk(archive, keys, errors, mods, max_entry=256 << 20):
    rpf9crypt, rpf9extract = mods
    with open(archive, 'rb') as f:
        yield from _walk(f, 0, keys, os.path.basename(archive), errors, mods, max_entry)


def _walk(f, base, keys, rel, errors, mods, max_entry):
    rpf9crypt, x = mods
    try:
        arc = rpf9crypt.Archive(f, base, keys)
        entries = list(arc.entries())
    except Exception as ex:                   # unknown key, bad table: skip this archive only
        errors.append((rel, 'archive', repr(ex)))
        return
    for e in entries:
        rsc = e['cols'].get(x.COL_RSC)
        name = e['cols'].get(x.COL_NAME)
        nh = '%016x' % struct.unpack('<Q', name)[0] if name else 'noname'
        stem = '%04d_%s' % (e['i'], nh)
        if rsc:
            vs, ps, st, of = struct.unpack_from('<IIII', rsc, 0)
            off, stored = of * 16, st * 16
            vsize, psize = vs & 0x7FFFFFF0, ps & 0xFFFFFFF0
        elif e['off'] is not None:
            off, stored = e['off'], e['stored']
        else:
            continue
        if stored > max_entry:
            errors.append((rel + '/' + stem, 'skipped', 'stored size %d' % stored))
            continue
        f.seek(base + off)
        data = f.read(stored)
        cr = e.get('crypto')
        if data[:4] == b'9FPR' and not cr:
            yield from _walk(f, base + off, keys, rel + '/' + stem + '.rpf', errors, mods, max_entry)
            continue
        try:
            if cr:
                data = x.decrypt_entry(keys, data, cr, 16 if rsc else 0)
            if rsc:
                virt, p = x.inflate_chain(data, 16, vsize)
                phys = b''
                if psize:
                    if data[p:p + 1] != b'\x78':
                        al = 16 + ((p - 16 + 15) & ~15)
                        if data[al:al + 1] == b'\x78':
                            p = al
                    phys = x.inflate_chain(data, p, psize)[0] if data[p:p + 1] == b'\x78' else data[p:p + psize]
                yield rel + '/' + stem, 'rsc', virt + phys
            else:
                if e['size'] != stored and data[:1] == b'\x78':
                    payload = x.inflate_chain(data, 0, e['size'])[0]
                else:
                    payload = data[:e['size']] if e['size'] else data
                yield rel + '/' + stem, 'file', payload
        except Exception as ex:
            errors.append((rel + '/' + stem, 'entry', repr(ex)))
