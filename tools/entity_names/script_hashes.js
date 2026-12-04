// node script_hashes.js <decomp_dir> <natives.json> <out_dir> <rsc_dir> [<rsc_dir> ...]
//
// Walks every function of every decrypted script program (.rsc) with the RAGE-IL decoder of
// analysis/script_decomp (<decomp_dir> holds rpf9_script_tables.js and rpf9_script_decomp.js) and writes:
//
//   <out_dir>/script_literals.tsv  kind  value  sites  programs  natives
//       kind  i32 (op 46, values >= 0x10000) or u64 (op 48)
//       natives  the natives called within the next WINDOW instructions of each site, as
//                NAME:count joined by ',', most frequent first (NAME is the NativeDB name, or the
//                0x id when unnamed). The constant is usually an argument of one of them.
//
// Scripts carry almost no string literals (op 52), so names never come from here, only hashes.
// The native of an op 139 call is found by its handler RVA, from the "vi.rva" field of NativeDB.
'use strict';
const fs = require('fs'), path = require('path'), vm = require('vm');
const [decompDir, nativesPath, outDir, ...rscDirs] = process.argv.slice(2);
if (!rscDirs.length) { console.error('usage: node script_hashes.js <decomp_dir> <natives.json> <out_dir> <rsc_dir>...'); process.exit(2); }
vm.runInThisContext(fs.readFileSync(path.join(decompDir, 'rpf9_script_tables.js'), 'utf8') + '\n' +
                    fs.readFileSync(path.join(decompDir, 'rpf9_script_decomp.js'), 'utf8'));
const V = globalThis.VIS;
const WINDOW = 12;

const rva2name = new Map();
const db = JSON.parse(fs.readFileSync(nativesPath, 'utf8'));
for (const ns of Object.keys(db)) for (const [id, e] of Object.entries(db[ns])) {
  if (e && e.vi && e.vi.rva) rva2name.set(parseInt(e.vi.rva, 16) >>> 0, e.name || id);
}

const files = [];
for (const d of rscDirs) (function walk(p) {
  for (const n of fs.readdirSync(p).sort()) {
    const q = path.join(p, n);
    if (fs.statSync(q).isDirectory()) walk(q); else if (n.endsWith('.rsc')) files.push(q);
  }
})(d);

const hex = (v, w) => v.toString(16).toUpperCase().padStart(w, '0');
const lits = new Map();
let loaded = 0, fns = 0;
files.forEach((f, fi) => {
  const p = new V.Program(new Uint8Array(fs.readFileSync(f)), path.basename(f));
  if (!p.ok) return;
  loaded++;
  const funcs = p.scan(); fns += funcs.length;
  for (const fn of funcs) {
    let off = fn.start; const ins = [];
    while (off < fn.end) { const i = p.decode(off); if (!i) break; ins.push(i); off += i.len; }
    for (let k = 0; k < ins.length; k++) {
      const i = ins[k]; let kind, value, w;
      if (i.c === 46) { value = BigInt(i.u32(0) >>> 0); if (value < 0x10000n) continue; kind = 'i32'; w = 8; }
      else if (i.c === 48) { value = (BigInt(i.u32(4) >>> 0) << 32n) | BigInt(i.u32(0) >>> 0); kind = 'u64'; w = 16; }
      else continue;
      const key = kind + ':' + value.toString(16);
      let e = lits.get(key);
      if (!e) lits.set(key, e = { kind, value: hex(value, w), sites: 0, progs: new Set(), nat: new Map() });
      e.sites++; e.progs.add(fi);
      for (let j = k + 1; j < ins.length && j <= k + WINDOW; j++) {
        if (ins[j].c !== 139) continue;
        const n = rva2name.get(ins[j].u32(0) >>> 0);
        if (n) e.nat.set(n, (e.nat.get(n) || 0) + 1);
      }
    }
  }
});

fs.mkdirSync(outDir, { recursive: true });
const cmp = (a, b) => (a < b ? -1 : a > b ? 1 : 0);
const rows = [...lits.values()].sort((a, b) => cmp(a.kind, b.kind) || cmp(a.value, b.value)).map(e => {
  const nat = [...e.nat].sort((a, b) => b[1] - a[1] || cmp(a[0], b[0])).map(([n, c]) => n + ':' + c).join(',');
  return [e.kind, e.value, e.sites, e.progs.size, nat || '-'].join('\t');
});
fs.writeFileSync(path.join(outDir, 'script_literals.tsv'), 'kind\tvalue\tsites\tprograms\tnatives\n' + rows.join('\n') + '\n');
console.log('files %d, programs %d, functions %d, literals %d, natives by rva %d',
            files.length, loaded, fns, rows.length, rva2name.size);
