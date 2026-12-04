"""Generate GTA VI entity name tables (vehicles, peds, weapons, loadouts, ...) from the game itself.

Every name in the output comes from a string found in the game: the Xbox and PS5 executables (IDA
string dumps), the RPF9 archives (meta XML, binary RBF, resources) or an optional wordlist. A name is
kept when its hash shows up in the game's own data:

    hash targets                          hash
    script u64 literals                   mm3    model keys (vehicles, peds, objects), entity names
    RPF9 TOC entry name hashes            mm3    asset file names (models, clip dictionaries, ...)
    script i32 literals                   joaat  weapon specs, loadouts, labels, ...
    text table label hashes               joaat  text labels (display names come from here)
    code immediates (IDA, Xbox and PS5)   both
    optional key lists (--key-list)       mm3    e.g. the vehicle model table read in game

mm3 = low 64 bits of MurmurHash3_x64_128 (seed 0) of the lower-cased name; joaat = Jenkins one-at-a-time
of the lower-cased name (see vihash.py). A 64-bit match is certain; a 32-bit match is certain only
together with the category rule (prefix) or several programs, so 32-bit rows carry their evidence.

Run (paths are examples; see README.md for the full sequence):

    py -I gen_entity_names.py --game <devbuild> --rpf9 <rpf9-decrypt> --keys <rpf9_keys>
        --ida xbox=<ida_dump out> --ida ps5=<ida_dump out> --scripts <script_hashes out>
        [--words <wordlist>] [--key-list vehicle=<file>] --out <out_dir>

Output (in --out, all TSV with a header, UTF-8, sorted, deterministic):
    vehicles.tsv  ped_models.tsv  weapons.tsv  loadouts.tsv  vehicle_presets.tsv
    models.tsv          every named mm3 model key, with its class and evidence
    script_hashes.tsv   every named script literal, with the natives that use it
    labels.tsv          named text labels and their (English) text
    counts.json  report.md
"""
import argparse, collections, glob, json, os, re, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import vihash, textdb, rpf_walk          # noqa: E402

TOKEN = re.compile(rb'[A-Za-z0-9_][A-Za-z0-9_\-.@/:]{1,126}[A-Za-z0-9_]')
TOKEN_STR = re.compile(r'[A-Za-z0-9_][A-Za-z0-9_\-.@/:]{1,126}[A-Za-z0-9_]')

# Label <-> name derivations seen in the game data (RBF uiProgressDataset, text tables).
LABEL_TO_NAME = [
    re.compile(r'^PROG_VEHICLES_([A-Z0-9_]+)$', re.I),
    re.compile(r'^VEHICLESPEC_([A-Z0-9_]+?)_BASE_SPEC_ITEM$', re.I),
    re.compile(r'^GRID_SML_L_VEH_([A-Z0-9_]+)$', re.I),
]
VEHICLE_LABELS = ['PROG_VEHICLES_{U}', 'VEHICLESPEC_{U}_BASE_SPEC_ITEM', '{U}']

# Natives whose model argument tells the model class (matched on the NativeDB name).
CLASS_NATIVES = [
    ('vehicle', re.compile(r'VEHICLE_MODEL|MODEL_A_VEHICLE|THIS_MODEL_A_|CREATE_VEHICLE|VEHICLE_ASYNC|VEHICLE_GENERATOR')),
    ('ped', re.compile(r'CREATE_PED|PED_MODEL|MODEL_A_PED|SET_PLAYER_MODEL|PERSCHAR|PED_ASYNC')),
    ('object', re.compile(r'CREATE_OBJECT|OBJECT_ASYNC|MODEL_AN_OBJECT|CLOSEST_OBJECT|PICKUP')),
]

GROUP_MIN = 10
NO_SPREAD = {'anim.rpf', 'navmeshes.rpf', 'audio.rpf'}

# joaat tables chosen by name prefix: (file, header name column, regex, keep only if the hash is used).
# LO_ also starts map LOD names (lo_rvr_04_water_...), so LO_ names need their hash seen in the game.
PREFIX_TABLES = [
    ('weapons.tsv', 'weapon', re.compile(r'^WEAPON(SPEC|KIT|PRESET|RECIPE)_[A-Z0-9_]+$'), False),
    ('loadouts.tsv', 'loadout', re.compile(r'^LOADOUT_[A-Z0-9_]+$'), False),
    ('loadouts.tsv', 'loadout', re.compile(r'^LO_[A-Z0-9_]+$'), True),
    ('vehicle_presets.tsv', 'preset', re.compile(r'^VEHICLEPRESET_[A-Z0-9_]+$'), False),
]


def log(*a):
    print(*a, flush=True)


def esc(s):
    return s.replace('\\', '\\\\').replace('\t', '\\t').replace('\n', '\\n').replace('\r', '\\r')


def unesc(s):
    return re.sub(r'\\(.)', lambda m: {'t': '\t', 'n': '\n', 'r': '\r'}.get(m.group(1), m.group(1)), s)


# ---------------------------------------------------------------- inputs

class Names:
    """Candidate names -> set of sources."""
    def __init__(self):
        self.src = collections.defaultdict(set)

    def add_text(self, text, source):
        for m in TOKEN_STR.finditer(text):
            self.src[m.group()].add(source)

    def add_bytes(self, data, source):
        for m in TOKEN.finditer(data):
            self.src[m.group().decode('ascii')].add(source)


def variants(tok):
    """Forms of a token that may be a name: itself, the base name of a path, without extension."""
    out = {tok}
    base = re.split(r'[/\\:]', tok)[-1]
    if base:
        out.add(base)
        out.add(base.split('.')[0])
    for rx in LABEL_TO_NAME:
        m = rx.match(tok)
        if m:
            out.add(m.group(1))
    return {v for v in out if len(v) >= 2}


def read_ida(spec, names, t32, t64):
    tag, d = spec.split('=', 1)
    p = os.path.join(d, 'strings.tsv')
    n = 0
    with open(p, encoding='utf-8', errors='replace') as f:
        next(f)
        for line in f:
            c = line.rstrip('\n').split('\t', 2)
            if len(c) == 3:
                names.add_text(unesc(c[2]), 'ida_' + tag); n += 1
    k = 0
    p = os.path.join(d, 'consts.tsv')
    if os.path.exists(p):
        with open(p, encoding='utf-8') as f:
            next(f)
            for line in f:
                w, v, _ = line.split('\t')
                (t64 if w == '64' else t32)[int(v, 16)].add('code_' + tag); k += 1
    log('ida %s: %d strings, %d code constants' % (tag, n, k))


def read_scripts(d, t32, t64, lits):
    p = os.path.join(d, 'script_literals.tsv')
    with open(p, encoding='utf-8') as f:
        next(f)
        for line in f:
            kind, v, sites, progs, nat = line.rstrip('\n').split('\t')
            v = int(v, 16)
            (t64 if kind == 'u64' else t32)[v].add('script')
            lits[(kind, v)] = (int(sites), int(progs), [] if nat == '-' else [x.rsplit(':', 1)[0] for x in nat.split(',')])
    log('scripts: %d literals' % len(lits))


def read_key_list(spec, t64, key_class):
    cls, p = spec.split('=', 1)
    n = 0
    with open(p, encoding='utf-8', errors='replace') as f:
        for line in f:
            for m in re.finditer(r'0x([0-9A-Fa-f]{16})\b', line):
                v = int(m.group(1), 16); t64[v].add('keys_' + cls); key_class[v] = cls; n += 1
    log('key list %s: %d keys' % (cls, n))


def read_rpf(args, names, t64, toc, groups, texts, errors):
    mods = rpf_walk.load_rpf9(args.rpf9)
    keys = mods[0].KeyRing(os.path.join(args.game, args.exe), args.keys)
    archives = sorted(glob.glob(os.path.join(args.game, '*.rpf')))
    payload = set(a.lower() for a in args.payload)
    tables = collections.defaultdict(dict)          # language archive path -> merged text table
    for a in archives:
        base = os.path.basename(a)
        t0 = time.time(); errs = []; n = 0
        for rel, i, nh, kind, ver, size in rpf_walk.walk_toc(a, keys, errs, mods):
            if nh is not None and kind != 'archive':
                t64[nh].add('toc')
                toc[nh].add(rel.split('/')[0])
                if kind == 'rsc':
                    groups[(rel, ver)].add(nh)
            n += 1
        errors.extend(errs)
        log('toc %s: %d entries, %d unreadable archives (%.0fs)' % (base, n, len(errs), time.time() - t0))
        if base.lower() not in payload:
            continue
        t0 = time.time(); errs = []; n = 0
        for path, kind, data in rpf_walk.walk(a, keys, errs, mods):
            n += 1
            if data[0x10:0x14] == textdb.MAGIC:
                t, why = textdb.parse(data)
                if t:
                    tables[path.rsplit('/', 1)[0]].update(t)
                continue
            names.add_bytes(data, 'rpf')
        errors.extend(errs)
        log('payload %s: %d entries (%.0fs)' % (base, n, time.time() - t0))
    # language: the archive with the most labels that are nearly all ASCII (English)
    best = None
    for k, t in tables.items():
        if textdb.ascii_ratio(t) > 0.9 and (best is None or len(t) > len(tables[best])):
            best = k
    if best:
        texts.update(tables[best])
    log('text: %d language archives decoded, using %s (%d labels)' % (len(tables), best, len(texts)))
    return best


def read_words(p, names):
    n = 0
    with open(p, encoding='utf-8', errors='replace') as f:
        for line in f:
            w = line.strip()
            if w and not w.startswith('//'):
                names.add_text(w, 'words'); n += 1
    log('words %s: %d lines' % (os.path.basename(p), n))


# ---------------------------------------------------------------- matching

def match(names, t32, t64):
    """Hash every candidate form; return {hash: {name: sources}} for 64 and 32 bits."""
    h64 = collections.defaultdict(dict); h32 = collections.defaultdict(dict)
    forms = collections.defaultdict(set)
    for tok, src in names.src.items():
        for v in variants(tok):
            forms[v.lower()] |= src
    log('matching %d candidate forms' % len(forms))
    t0 = time.time()
    for low, src in forms.items():
        a = vihash.mm3(low)
        if a in t64:
            h64[a][low] = src
        b = vihash.joaat(low)
        if b in t32:
            h32[b][low] = src
    log('matched %d mm3 / %d joaat values (%.0fs)' % (len(h64), len(h32), time.time() - t0))
    return h64, h32, forms


def propagate(models, groups):
    """Spread a class over an archive group: the resources of one (archive, resource version) pair are
    one kind of asset (packs.rpf/0055 version 113 holds the 2,715 ped models). A group takes a class
    when at least GROUP_MIN of its members have that class and none has another. Archives of clips,
    navmeshes and audio are named after models too, so they never spread."""
    cls = {m[1]: m[2] for m in models}
    seed = dict(cls)          # only direct evidence seeds a group: no cascades through shared names
    spread = []
    for (arc, ver), hs in sorted(groups.items(), key=lambda kv: (kv[0][0], str(kv[0][1]))):
        if arc.split('/')[0].lower() in NO_SPREAD:
            continue
        known = collections.Counter(seed[h] for h in hs if seed.get(h))
        if len(known) != 1:
            continue
        c, n = known.most_common(1)[0]
        if n < GROUP_MIN:
            continue
        added = [h for h in hs if h in cls and not cls[h]]
        for h in added:
            cls[h] = c
        spread.append((arc, ver, c, len(hs), n, len(added)))
    out = []
    for nm, h, c, ev, nat, nf in models:
        if not c and cls[h]:
            c = cls[h]; ev = ev | {'group'}
        out.append((nm, h, c, ev, nat, nf))
    return out, spread


def pick(cands):
    """One name per hash: most sources, then shortest, then smallest."""
    return sorted(cands.items(), key=lambda kv: (-len(kv[1]), len(kv[0]), kv[0]))[0][0]


def src_str(s):
    return ','.join(sorted(s)) or '-'


# ---------------------------------------------------------------- output

def write_tsv(path, header, rows):
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\t'.join(header) + '\n')
        for r in rows:
            f.write('\t'.join(esc(str(x)) for x in r) + '\n')
    return len(rows)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--game', required=True, help='folder with the *.rpf archives and the exe')
    ap.add_argument('--exe', default='game_scarlett_master.exe', help='exe the RPF9 tables are read from')
    ap.add_argument('--rpf9', required=True, help='rpf9-decrypt folder (rpf9crypt.py, rpf9extract.py)')
    ap.add_argument('--keys', required=True, help='RPF9 key dump folder (regkey_*.bin)')
    ap.add_argument('--payload', nargs='*', default=['data.rpf', 'common.rpf'],
                    help='archives whose contents are read for names and text (others: TOC only)')
    ap.add_argument('--ida', action='append', default=[], help='tag=dir of ida_dump.py output (strings.tsv, consts.tsv)')
    ap.add_argument('--scripts', help='dir of script_hashes.js output (script_literals.tsv)')
    ap.add_argument('--words', action='append', default=[], help='extra wordlist, one name per line')
    ap.add_argument('--key-list', action='append', default=[], help='class=file of 0x<16 hex> model keys')
    ap.add_argument('--out', required=True)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    names = Names()
    t32 = collections.defaultdict(set); t64 = collections.defaultdict(set)
    toc = collections.defaultdict(set); texts = {}; lits = {}; key_class = {}; errors = []
    for s in args.ida:
        read_ida(s, names, t32, t64)
    if args.scripts:
        read_scripts(args.scripts, t32, t64, lits)
    for s in args.key_list:
        read_key_list(s, t64, key_class)
    groups = collections.defaultdict(set)           # (archive path, resource version) -> name hashes
    lang = read_rpf(args, names, t64, toc, groups, texts, errors)
    for h in texts:
        t32[h].add('text')
    for p in args.words:
        read_words(p, names)

    h64, h32, forms = match(names, t32, t64)
    n64 = {h: pick(c) for h, c in h64.items()}
    n32 = {h: pick(c) for h, c in h32.items()}

    def display(name, labels=('{U}',)):
        for tpl in labels:
            lab = tpl.format(U=name.upper())
            t = texts.get(vihash.joaat(lab))
            if t is not None:
                return lab, t
        return '', ''

    counts = {}
    # -- models: every named mm3 target
    models = []
    for h, nm in n64.items():
        ev = set(t64[h])
        cls = key_class.get(h, '')
        nat = []
        if ('u64', h) in lits:
            nat = lits[('u64', h)][2]
        if not cls:
            lab, _ = display(nm, VEHICLE_LABELS[:2])
            if lab:
                cls = 'vehicle'; ev.add('label')
        if not cls:
            score = collections.Counter()
            for n in nat:
                for c, rx in CLASS_NATIVES:
                    if rx.search(n):
                        score[c] += 1
            if score:
                cls = sorted(score.items(), key=lambda kv: (-kv[1], kv[0]))[0][0]
        models.append((nm, h, cls, ev, nat, h64[h][nm]))
    models, spread = propagate(models, groups)
    models.sort(key=lambda r: (r[0], r[1]))
    counts['models.tsv'] = write_tsv(os.path.join(args.out, 'models.tsv'),
        ['name', 'mm3_lo64', 'class', 'seen_in', 'natives', 'name_from', 'archives'],
        [(nm, '0x%016X' % h, cls or '-', src_str(ev), ','.join(nat[:4]) or '-', src_str(nf),
          ','.join(sorted(toc.get(h, ()))) or '-') for nm, h, cls, ev, nat, nf in models])

    veh = [(nm, h) + display(nm, VEHICLE_LABELS) for nm, h, cls, *_ in models if cls == 'vehicle']
    counts['vehicles.tsv'] = write_tsv(os.path.join(args.out, 'vehicles.tsv'), ['model', 'mm3_lo64', 'label', 'display'],
        [(nm, '0x%016X' % h, lab, txt) for nm, h, lab, txt in veh])
    counts['ped_models.tsv'] = write_tsv(os.path.join(args.out, 'ped_models.tsv'), ['model', 'mm3_lo64', 'seen_in'],
        [(nm, '0x%016X' % h, src_str(ev)) for nm, h, cls, ev, *_ in models if cls == 'ped'])

    # -- prefix tables (joaat). The name is a game string, so the row is kept even when the hash is
    #    not seen anywhere else; seen_in says where it is.
    tables = collections.defaultdict(dict); cols = {}
    for low, src in forms.items():
        up = low.upper()
        for fname, col, rx, need_seen in PREFIX_TABLES:
            if not rx.match(up):
                continue
            h = vihash.joaat(low)
            seen = t32.get(h, set())
            if need_seen and not seen:
                continue
            _, txt = display(up)
            tables[fname][up] = (up, '0x%08X' % h, txt, src_str(seen), src_str(src)); cols[fname] = col
    for fname, col, _, _ in PREFIX_TABLES:
        rows = tables.get(fname, {})
        counts[fname] = write_tsv(os.path.join(args.out, fname), [col, 'joaat', 'display', 'seen_in', 'name_from'],
                                  [rows[k] for k in sorted(rows)])

    # -- script literals
    rows = []
    for (kind, v), (sites, progs, nat) in sorted(lits.items()):
        if kind == 'u64' and v in n64:
            nm, alts = n64[v], len(h64[v])
        elif kind == 'i32' and v in n32:
            nm, alts = n32[v], len(h32[v])
        else:
            continue
        rows.append((kind, ('%016X' if kind == 'u64' else '%08X') % v, nm, sites, progs, alts,
                     ','.join(nat[:4]) or '-', src_str(t32[v] if kind == 'i32' else t64[v])))
    counts['script_hashes.tsv'] = write_tsv(os.path.join(args.out, 'script_hashes.tsv'),
        ['kind', 'value', 'name', 'sites', 'programs', 'names_for_value', 'natives', 'seen_in'], rows)
    lit_total = collections.Counter(k for k, _ in lits)
    lit_named = collections.Counter(r[0] for r in rows)

    # -- labels with a known name
    lab = sorted((n32[h].upper(), h, texts[h]) for h in texts if h in n32)
    counts['labels.tsv'] = write_tsv(os.path.join(args.out, 'labels.tsv'), ['label', 'joaat', 'text'],
                                     [(n, '0x%08X' % h, t) for n, h, t in lab])

    with open(os.path.join(args.out, 'counts.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(counts, f, indent=1, sort_keys=True); f.write('\n')

    cls_count = collections.Counter(r[2] or '-' for r in models)
    toc_named = sum(1 for h in toc if h in n64)
    unread = sorted({e[0] for e in errors if e[1] == 'archive'})
    with open(os.path.join(args.out, 'report.md'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('# Entity name generation report\n\n')
        f.write('| table | rows |\n|---|---|\n')
        for k in sorted(counts):
            f.write('| %s | %d |\n' % (k, counts[k]))
        f.write('\n## Coverage\n\n')
        f.write('- script u64 literals named: %d of %d\n' % (lit_named['u64'], lit_total['u64']))
        f.write('- script i32 literals named: %d of %d (32-bit: check `programs` and `names_for_value`)\n' % (lit_named['i32'], lit_total['i32']))
        f.write('- RPF9 TOC names named: %d of %d\n' % (toc_named, len(toc)))
        f.write('- text labels named: %d of %d (language archive `%s`)\n' % (len(lab), len(texts), lang))
        f.write('- model classes: %s\n' % ', '.join('%s %d' % kv for kv in sorted(cls_count.items())))
        f.write('- candidate name forms: %d\n' % len(forms))
        f.write('\n## Classes spread over archive groups\n\n')
        f.write('| archive | resource version | class | resources | seeded by | named and added |\n|---|---|---|---|---|---|\n')
        for arc, ver, c, size, n, added in spread:
            f.write('| `%s` | %s | %s | %d | %d | %d |\n' % (arc, ver, c, size, n, added))
        f.write('\n## Archives that could not be read (%d)\n\n' % len(unread))
        why = collections.Counter(e[2] for e in errors if e[1] == 'archive')
        for k, v in why.most_common():
            f.write('- %d x `%s`\n' % (v, k))
        other = [e for e in errors if e[1] != 'archive']
        if other:
            f.write('\n## Entries that could not be read (%d)\n\n' % len(other))
            for e in other[:50]:
                f.write('- `%s` %s: %s\n' % e)
    log('wrote', ', '.join('%s %d' % kv for kv in sorted(counts.items())))


if __name__ == '__main__':
    main()
