# entity_names: name tables from the game files

Generates lookup tables of GTA VI entity names (vehicles, peds, weapons, loadouts, vehicle presets,
every named model key and script hash, and named text labels with their English text). Every
name comes from a string in the game, and is kept only when it hashes to a value the game uses.
Xbox Series build 1.0.2.1 (ts 1794606036). The PS5 01.002.001 data and code are the same, but the PS5
exe strips most strings.

## How names are found

| step | input | what it gives |
|---|---|---|
| `ida_dump.py` | Xbox and PS5 IDA databases | every string literal (`strings.tsv`), and with `consts` every 32/64-bit code immediate (`consts.tsv`) |
| `script_hashes.js` | decrypted script programs (`.rsc`) | every i32/u64 constant in script code, with the natives called right after it (`script_literals.tsv`) |
| `gen_entity_names.py` | the RPF9 archives, the two dumps above, optional wordlists | the tables |

`gen_entity_names.py`:

1. **Candidate names.** It collects them from the IDA strings, from the contents of `data.rpf` and
   `common.rpf` (meta XML, binary RBF datasets, resources), and from any `--words` list. It tries
   each token, its base name and its base name without extension, all lower-cased. It also tries
   the model inside a label: `PROG_VEHICLES_<M>`, `VEHICLESPEC_<M>_BASE_SPEC_ITEM`, `GRID_SML_L_VEH_<M>`.
2. **Hash targets.** These are values the game itself uses:
   - script u64 literals, the RPF9 TOC entry name hashes (of every archive, read from the TOC only)
     and optional `--key-list` files, all `mm3`;
   - script i32 literals and the text‑table label hashes, all `joaat`;
   - the code immediates of both executables.
3. **Display text.** It reads it from the text tables (`textdb.py`). Each language archive in
   `data.rpf` holds about 1,100 `0DRP` tables, and the script merges the tables of the English one.
   - Display label: the name itself (weapon specs), `PROG_VEHICLES_<M>`, or `VEHICLESPEC_<M>_BASE_SPEC_ITEM`.
4. **Classes.** A model key is a vehicle when it has a vehicle label or is in a `vehicle` key list.
   Otherwise it is a vehicle, ped or object, judged by the natives that take it in the scripts:
   `SET_VEHICLE_MODEL_IS_SUPPRESSED`, `IS_MODEL_A_VEHICLE`, `VI_CREATE_PED_ASYNC`, `IS_PED_MODEL`, ...
   - A class then spreads over its archive group, all resources of one (archive, resource version).
     For example, `packs.rpf/0055…` version 113 holds the 2,715 ped models, and `packs.rpf/0026…`
     version 3 holds the animals.
   - The rule: at least 10 members with direct evidence, no other class in the group, and the
     archive is not `anim.rpf`, `navmeshes.rpf` or `audio.rpf`. Those hold clips and navmeshes
     named after models.
   - `report.md` lists every group that spread.

Hashes (`vihash.py`, checked against values read in game):

- `mm3(name)`: low 64 bits of MurmurHash3_x64_128, seed 0, of the lower-cased name. It is used for
  model keys (vehicles, peds, objects), RPF9 TOC names (`mm3("global")` = `0x0691181643BACE08`, the
  text table) and script type ids. All 197 vehicles of `samples/trainer/trainer_models_vehicles.txt` match.
- `joaat(name)`: 32-bit Jenkins one-at-a-time of the lower-cased name. It is used for text labels,
  weapon specs, kits, presets and recipes, loadouts, and vehicle presets.

A 64-bit match is certain. A 32-bit match among 600k targets is not: `script_hashes.tsv` gives
`programs` and `names_for_value` for i32 rows. The prefix tables list names that are game strings
in their own right; `seen_in` says where their hash is used.

## Run

`T` = `C:/Users/RTX3050/Downloads/temp`. `py -I` everywhere. Steps 1 and 2 are slow (minutes per
database), but they only have to run once per build.

```bash
E=tools/entity_names
# 1. IDA dumps, one idat at a time (read-only: DBFL_KILL)
cd $T/analysis/gta6_xbox && idat -A -S"$E/ida_dump.py <out>/ida_xbox consts" -L<out>/ida_xbox.log game.i64
cd $T/analysis/gta6_ps5  && idat -A -S"$E/ida_dump.py <out>/ida_ps5 consts"  -L<out>/ida_ps5.log  game.i64
# 2. script literals (programs from rpf9extract.py: story000_script, script_rpf)
node $E/script_hashes.js $T/analysis/script_decomp nativedb/db/1794606036/natives.json <out>/scripts \
     $T/extracted/story000_script $T/extracted/script_rpf
# 3. tables
py -I $E/gen_entity_names.py --game $T/devbuild --rpf9 $T/rpf9-decrypt --keys $T/rpf9_keys \
     --ida xbox=<out>/ida_xbox --ida ps5=<out>/ida_ps5 --scripts <out>/scripts \
     --words $T/analysis/name_recovery/inputs/Codex.Games.GTA6.strings.txt \
     --key-list vehicle=samples/trainer/trainer_models_vehicles.txt --out <out>/names
py -I $E/test_entity_names.py      # ok
```

Every input is optional except `--game`/`--rpf9`/`--keys`. `--words` is the largest single source
of model names: the RPF9 TOC names recovered by hash search. Without it, names come only from the
game's own strings.

## Output

| file | columns |
|---|---|
| `vehicles.tsv` | `model mm3_lo64 label display` |
| `ped_models.tsv` | `model mm3_lo64 seen_in` |
| `weapons.tsv`, `loadouts.tsv`, `vehicle_presets.tsv` | `<name> joaat display seen_in name_from` |
| `models.tsv` | `name mm3_lo64 class seen_in natives name_from archives`: every named 64-bit key |
| `script_hashes.tsv` | `kind value name sites programs names_for_value natives seen_in`: every named script literal |
| `labels.tsv` | `label joaat text`: text labels whose name is known |
| `counts.json`, `report.md` | row counts, coverage, and archives that could not be read |

The name and hash tables for build 1794606036 are published in
[`nativedb/db/1794606036/names/`](../../nativedb/db/1794606036/names/README.md). `labels.tsv` is not published:
it is the game's English text.

## Limits

- 1,625 nested archives (in `levels.rpf`, `packs.rpf` and `data.rpf/0026`) use RPF9 keys `0x10009`
  (1,338), `0x1000B` (232) or `0x10008` (56). Those keys are not in the key dump
  (`dump_rpf9_keys.sh` records the keys registered at boot), so their TOC names and contents are not
  read. This is why most vehicle model files, and the weapon data, are not seen in the TOCs.
- Only the English text is decoded. The other languages carry gender and plural variant blocks
  (`0x10075946`, `0x956A9DF5`) that shift the string ordinals. `textdb.parse` rejects those tables
  rather than return wrong text.
- Clothing and animation tables are not generated. Clip dictionaries live in `anim.rpf`, which is
  read only as a TOC here.
