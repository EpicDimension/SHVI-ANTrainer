"""IDAPython: dump the string literals (and optionally the code immediates) of an IDA database.

Read-only: the database is opened with DBFL_KILL, so nothing is ever saved.

    idat -A -S"ida_dump.py <out_dir> [consts]" -L<out_dir>/ida_dump.log <game.i64>

Writes into <out_dir>:
  strings.tsv  kind<TAB>ea<TAB>text   kind = c (8-bit C string) or w (UTF-16LE); text is escaped
               with backslash escapes for \\, \t, \n, \r so one string stays on one line
  consts.tsv   width<TAB>value<TAB>count   (only with "consts") distinct 32/64-bit immediate
               operands >= 0x10000 in code, value as hex
  meta.tsv     key<TAB>value   (input file, image base, segment list, counts)
and a final line "DONE" in meta.tsv, so a missing DONE means the script crashed.
"""
import os, sys, traceback
import idaapi, idautils, idc, ida_pro, ida_nalt, ida_bytes, ida_segment, ida_ua, ida_funcs

idaapi.set_database_flag(idaapi.DBFL_KILL)          # never save


def esc(s):
    return s.replace('\\', '\\\\').replace('\t', '\\t').replace('\n', '\\n').replace('\r', '\\r')


def dump_strings(out):
    st = idautils.Strings(default_setup=False)
    st.setup(strtypes=[ida_nalt.STRTYPE_C, ida_nalt.STRTYPE_C_16], minlen=3,
             only_7bit=False, ignore_instructions=True, display_only_existing_strings=False)
    n = 0
    with open(os.path.join(out, 'strings.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('kind\tea\ttext\n')
        for s in st:
            try:
                raw = ida_bytes.get_strlit_contents(s.ea, s.length, s.strtype)
            except Exception:
                raw = None
            if not raw:
                continue
            txt = raw.decode('utf-8', 'replace') if isinstance(raw, bytes) else str(raw)
            f.write('%s\t%X\t%s\n' % ('w' if s.strtype == ida_nalt.STRTYPE_C_16 else 'c', s.ea, esc(txt)))
            n += 1
    return n


def dump_consts(out):
    seen = {}
    for seg_ea in idautils.Segments():
        seg = ida_segment.getseg(seg_ea)
        if not seg or seg.type != ida_segment.SEG_CODE:
            continue
        for head in idautils.Heads(seg.start_ea, seg.end_ea):
            if not ida_bytes.is_code(ida_bytes.get_flags(head)):
                continue
            insn = ida_ua.insn_t()
            if not ida_ua.decode_insn(insn, head):
                continue
            for op in insn.ops:
                if op.type == ida_ua.o_void:
                    break
                if op.type != ida_ua.o_imm:
                    continue
                v = op.value & 0xFFFFFFFFFFFFFFFF
                w = 64 if v > 0xFFFFFFFF else 32
                if v < 0x10000 or (w == 64 and v >= 0xFFFFFFFF00000000):
                    continue                 # small numbers and sign-extended negatives
                seen[(w, v)] = seen.get((w, v), 0) + 1
    with open(os.path.join(out, 'consts.tsv'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('width\tvalue\tcount\n')
        for (w, v), c in sorted(seen.items()):
            f.write('%d\t%0*X\t%d\n' % (w, w // 4, v, c))
    return len(seen)


def main():
    args = idc.ARGV[1:]
    out = args[0] if args else os.path.dirname(idc.get_idb_path())
    os.makedirs(out, exist_ok=True)
    meta = open(os.path.join(out, 'meta.tsv'), 'w', encoding='utf-8', newline='\n')
    def M(k, v):
        meta.write('%s\t%s\n' % (k, v)); meta.flush()
    try:
        M('input', os.path.basename(ida_nalt.get_input_file_path() or ''))
        M('imagebase', '%X' % idaapi.get_imagebase())
        for seg_ea in idautils.Segments():
            M('segment', '%s %X %X' % (idc.get_segm_name(seg_ea), seg_ea, idc.get_segm_end(seg_ea)))
        M('strings', dump_strings(out))
        if 'consts' in args[1:]:
            M('consts', dump_consts(out))
    except Exception:
        M('error', esc(traceback.format_exc()))
    M('DONE', '')
    meta.close()


main()
ida_pro.qexit(0)
