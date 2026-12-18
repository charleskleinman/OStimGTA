#!/usr/bin/env python3
r"""Make and check the wildcarded signatures in src/sig_patterns.inc.

Normal use: read the known-build game file directly. It is only read, never run, copied or changed.

    python tools/make_signatures.py --pe "<game>\game_scarlett_master.exe" -o src/sig_patterns.inc

After a game patch: see which shipped signatures still resolve in the new file, without starting the game.

    python tools/make_signatures.py --pe "<new game file>" --check src/sig_patterns.inc

Fallback: text files with bytes (OStimGTA_signature_bytes.txt written by the mod on the known build with
dumpSignatureBytes=true, or tools/signature_evidence.txt). Later files win; hooked entries are ignored.

    python tools/make_signatures.py OStimGTA_signature_bytes.txt -o src/sig_patterns.inc

Relative call/jump targets, RIP-relative displacements, relocated values, imported-call instructions, stack-frame
sizes and 32-bit struct displacements become wildcards (--pe keeps the last two if it needs them to be unique).

Needs: pip install capstone numpy   (numpy only for --pe)
"""
import argparse
import mmap
import re
import struct
import sys

try:
    from capstone import CS_ARCH_X86, CS_GRP_CALL, CS_GRP_JUMP, CS_MODE_64, Cs
    from capstone.x86 import X86_OP_IMM, X86_OP_MEM, X86_OP_REG, X86_REG_RIP, X86_REG_RSP
except ImportError:
    sys.exit("capstone is required: pip install capstone")

# name, known RVA, kind - the order defines enum ostim::addr::Id
TABLE = [
    ("ResolvePed", 0x0526E340, "Func"), ("BoneIndex", 0x000746E0, "Func"), ("SkelPose", 0x04DA5740, "Func"),
    ("SkelUpdate", 0x04DA4DB0, "Func"), ("WorldPos", 0x04FB4F10, "Func"), ("WorldRot", 0x05129280, "Func"),
    ("PoseJob", 0x048AB3F0, "Func"), ("CopyJob", 0x048ADB00, "Func"), ("HairCollect", 0x0518B610, "Func"),
    ("ExprProcessAll", 0x0011B580, "Func"), ("MetaPed", 0x00FE83B0, "Func"),
    ("RemoveCategories", 0x027AB720, "Func"), ("BuildItemKey", 0x01A67930, "Func"),
    ("AssetResident", 0x019E4DD0, "Func"), ("RequestAsset", 0x007A0E80, "Func"), ("ModelInfo", 0x000BF810, "Func"),
    ("DefaultLook", 0x05B56080, "Func"), ("OutfitRecord", 0x02778940, "Func"), ("DressItem", 0x019E4E60, "Func"),
    ("RemoveItem", 0x019E50C0, "Func"), ("LookupItem", 0x00065FB0, "Func"), ("IntimateGate", 0x03E49960, "Func"),
    ("AnimRoot", 0x04D9FA40, "Func"), ("SetExpr", 0x04F95310, "Func"), ("ExprIdx1", 0x0ABC3B18, "Data"),
    ("ExprIdx2", 0x099A9FE8, "Data"), ("ExprIdx3", 0x0A95DF30, "Data"), ("EngineLock", 0x0AAD44E0, "Data"),
    ("LockAcquire", 0x00004B40, "Func"), ("LockRelease", 0x04D9DAB0, "Func"),
    ("ClothJob", 0x048B0590, "Func"),
]
RVA = {n: r for n, r, _ in TABLE}
MAX_LEN = 120       # sigscan::kMaxPatternLen is 128
WANT_FIXED = 40     # stop once this many fixed bytes (and MIN_SPECIFIC) are collected
MIN_FIXED = 24      # below either minimum the entry is marked Insufficient and never resolved
MIN_SPECIFIC = 16   # fixed bytes outside push / sub rsp / register-save boilerplate

md = Cs(CS_ARCH_X86, CS_MODE_64)
md.detail = True


def is_boilerplate(ins):
    if ins.mnemonic in ("push", "nop", "int3"):
        return True
    ops = ins.operands
    if ins.mnemonic == "sub" and ops[0].type == X86_OP_REG and ops[0].reg == X86_REG_RSP:
        return True
    if ins.mnemonic == "lea" and ins.op_str.startswith("rbp, [rsp"):
        return True
    return (ins.mnemonic.lstrip("v") in ("movaps", "movups", "movdqa", "movdqu")
            and ops[0].type == X86_OP_MEM and ops[0].mem.base == X86_REG_RSP)


def decode(code, rva):
    """-> masked bytes [(value, fixed)], number of specific bytes, [(dispOff, endOff, target)]."""
    out, specific, refs, furthest = [], 0, [], 0
    for ins in md.disasm(code, rva):
        if ins.mnemonic == "int3" or len(out) + ins.size > MAX_LEN:
            break
        fixed = [True] * ins.size
        off = ins.address - rva
        is_call = ins.group(CS_GRP_CALL)
        if (is_call or ins.group(CS_GRP_JUMP)) and ins.operands and ins.operands[0].type == X86_OP_IMM:
            for k in range(ins.imm_offset, ins.imm_offset + ins.imm_size):
                fixed[k] = False
            if ins.imm_size == 4:
                refs.append((off + ins.imm_offset, off + ins.size, ins.operands[0].imm))
            if not is_call:
                furthest = max(furthest, ins.operands[0].imm - rva)
        for op in ins.operands:
            if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP:
                for k in range(ins.disp_offset, ins.disp_offset + 4):
                    fixed[k] = False
                refs.append((off + ins.disp_offset, off + ins.size, ins.address + ins.size + op.mem.disp))
        out += list(zip(ins.bytes, fixed))
        if not is_boilerplate(ins):
            specific += sum(fixed)
        if sum(f for _, f in out) >= WANT_FIXED and specific >= MIN_SPECIFIC:
            break
        if ins.mnemonic in ("ret", "jmp") and furthest < len(out):
            break  # end of the function
    while out and not out[-1][1]:
        out.pop()
    return out, specific, refs


def text(pat):
    return " ".join("%02X" % b if f else "??" for b, f in pat)


def enough(pat, specific):
    return sum(f for _, f in pat) >= MIN_FIXED and specific >= MIN_SPECIFIC


def load(paths):
    funcs, refs = {}, {}
    for path in paths:
        file_refs = {}
        for line in open(path, encoding="utf-8"):
            m = re.match(r"(FUNC|REF) (\w+) (.*)", line)
            if not m or m[2] not in RVA:
                continue
            kv = dict(p.split("=", 1) for p in m[3].split() if "=" in p)
            if int(kv["rva"], 16) != RVA[m[2]]:
                sys.exit(f"{path}: {m[2]} has RVA {kv['rva']}, expected 0x{RVA[m[2]]:08X}")
            data, before = bytes.fromhex(kv.get("bytes", "")), int(kv["before"])
            if m[1] == "REF":
                file_refs.setdefault(m[2], []).append((int(kv["site"], 16), before, data))
            elif kv["state"] == "clean":
                funcs[m[2]] = data[before:]
            else:
                print(f"note: {m[2]} is {kv['state']} in {path}; its bytes are ignored", file=sys.stderr)
        refs.update(file_refs)
    return funcs, refs


def ref_patterns(name, refs):
    """Patterns that start at an instruction whose RIP-relative operand is the data address."""
    for site, before, data in refs.get(name, []):
        for back in range(7, 1, -1):
            pat, spec, found = decode(data[before - back:], site - back)
            hit = [r for r in found if r[0] == back and r[2] == RVA[name]]
            if hit:
                yield enough(pat, spec), sum(f for _, f in pat), site, pat, hit[0]
                break


def build(funcs, refs, site_pick):
    dec = {n: decode(c, RVA[n]) for n, c in funcs.items()}
    good = [n for n, _, _ in TABLE if n in dec and enough(dec[n][0], dec[n][1])]
    rows = []
    for name, rva, kind in TABLE:
        grade, d, e, pat = "NoBytes", 0, 0, []
        if name in good:
            grade, pat = "Candidate", dec[name][0]
        elif kind == "Func":
            # Otherwise: a direct call/jump to it inside a function that does have a good signature.
            via = [(n, r) for n in good for r in dec[n][2] if r[2] == rva]
            if via:
                grade, (n, (d, e, _)) = "Candidate", via[0]
                pat = dec[n][0]
            elif name in dec:
                grade, pat = "Insufficient", dec[name][0]
        else:
            cands = [c for c in ref_patterns(name, refs) if c[2] == site_pick.get(name, c[2])]
            if cands:
                best = max(cands, key=lambda c: (c[0], c[1]))
                grade, pat, (d, e, _) = ("Candidate" if best[0] else "Insufficient"), best[3], best[4]
        rows.append((name, rva, kind, grade, d, e, text(pat)))
    return rows


# ---------------------------------------------------------------------------------------------------------
#  --pe: signatures straight from the game file
# ---------------------------------------------------------------------------------------------------------
KNOWN_STAMP, KNOWN_IMAGE = 1794606036, 0x0B06D000
MARGIN = 6          # every other place in the code must differ in at least this many fixed bytes
MAX_SITES = 10      # reference sites tried per address


class Pe:
    def __init__(self, path):
        import numpy as np
        self.np = np
        with open(path, "rb") as f:
            self.m = m = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        pe = struct.unpack_from("<I", m, 0x3C)[0]
        if m[:2] != b"MZ" or m[pe:pe + 4] != b"PE\0\0":
            sys.exit(f"{path}: not a PE file")
        count, self.stamp = struct.unpack_from("<HI", m, pe + 6)
        opt = pe + 24
        self.base = struct.unpack_from("<Q", m, opt + 24)[0]
        self.image = struct.unpack_from("<I", m, opt + 56)[0]
        table = opt + struct.unpack_from("<H", m, pe + 20)[0]
        self.sections = []
        for i in range(count):
            vs, va, rs, raw = struct.unpack_from("<4I", m, table + 40 * i + 8)
            flags = struct.unpack_from("<I", m, table + 40 * i + 36)[0]
            self.sections.append((va, vs, raw, min(rs, vs), bool(flags & 0x20000000)))
        # All executable sections, each zero-filled to its virtual size as the loader does.
        self.code = []
        for va, vs, raw, rs, ex in self.sections:
            if ex:
                a = np.zeros(vs, np.uint8)
                a[:rs] = np.frombuffer(m, np.uint8, rs, raw)
                self.code.append((va, a))
        pdata = self.read(*struct.unpack_from("<II", m, opt + 112 + 8 * 3))
        self.funcs = np.frombuffer(pdata[:len(pdata) // 12 * 12], "<u4").reshape(-1, 3)
        self.relocs = self.load_relocs(*struct.unpack_from("<II", m, opt + 112 + 8 * 5))

    def read(self, rva, n):
        for va, _, raw, rs, _ in self.sections:
            if va <= rva < va + rs:
                return self.m[raw + rva - va:raw + min(rva - va + n, rs)]
        return b""

    def load_relocs(self, rva, size):
        data, pos, out = self.read(rva, size), 0, set()
        while pos + 8 <= len(data):
            page, n = struct.unpack_from("<II", data, pos)
            if n < 8:
                break
            if any(ex and page < va + vs and page + 0x1000 > va for va, vs, _, _, ex in self.sections):
                for e in struct.unpack_from(f"<{(n - 8) // 2}H", data, pos + 8):
                    if e >> 12 == 10:
                        out.update(range(page + (e & 0xFFF), page + (e & 0xFFF) + 8))
            pos += n
        return out

    def extent(self, rva):
        """(start, end) of the .pdata entry that holds rva, or None (leaf function)."""
        i = int(self.np.searchsorted(self.funcs[:, 0], rva, "right")) - 1
        if i >= 0 and self.funcs[i, 0] <= rva < self.funcs[i, 1]:
            return int(self.funcs[i, 0]), int(self.funcs[i, 1])
        return None

    def sites(self, target):
        """RVAs of 32-bit values that could be relative references to target."""
        np, out = self.np, []
        for va, a in self.code:
            for shift in range(4):
                v = np.frombuffer(a[shift:shift + (len(a) - shift) // 4 * 4], "<i4").astype(np.int64)
                pos = np.arange(len(v), dtype=np.int64) * 4 + va + shift
                for tail in (4, 5, 6, 8):  # an immediate may follow the displacement
                    out += [int(x) for x in pos[v + pos + tail == target]]
        return sorted(set(out))


def pe_instructions(pe, rva, end):
    """[(rva, size, bytes, kind per byte, boilerplate, refs)]; kind: 1 fixed, 0 wildcard, 2 layout value."""
    out, furthest, leaf = [], rva, end is None
    for ins in md.disasm(pe.read(rva, (end - rva) if end else 512), rva):
        if ins.mnemonic == "int3":
            break
        kind, refs = [1] * ins.size, []
        call, jump = ins.group(CS_GRP_CALL), ins.group(CS_GRP_JUMP)
        if (call or jump) and ins.operands and ins.operands[0].type == X86_OP_IMM:
            kind[ins.imm_offset:ins.imm_offset + ins.imm_size] = [0] * ins.imm_size
            if ins.imm_size == 4:
                refs.append((ins.imm_offset, ins.operands[0].imm))
            if jump:
                furthest = max(furthest, ins.operands[0].imm)
        for op in ins.operands:
            if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP:
                kind[ins.disp_offset:ins.disp_offset + 4] = [0] * 4
                refs.append((ins.disp_offset, ins.address + ins.size + op.mem.disp))
                if call or jump:
                    kind = [0] * ins.size  # Windows may rewrite imported calls at load time
            elif op.type == X86_OP_MEM and ins.disp_size == 4:
                kind[ins.disp_offset:ins.disp_offset + 4] = [2] * 4
            elif op.type == X86_OP_REG and op.reg == X86_REG_RSP and ins.imm_size == 4:
                kind[ins.imm_offset:ins.imm_offset + 4] = [2] * 4
        kind = [0 if ins.address + k in pe.relocs else v for k, v in enumerate(kind)]
        out.append((ins.address, ins.size, bytes(ins.bytes), kind, is_boilerplate(ins), refs))
        if leaf and ins.mnemonic in ("ret", "jmp") and furthest < ins.address + ins.size:
            break
    return out


def grow(pe, instrs, mask_layout, must_cover):
    """Shortest run of whole instructions that is unique by MARGIN, as a masked pattern, or None."""
    np, start = pe.np, instrs[0][0]
    # Per section: places that still differ in fewer than MARGIN fixed bytes (None = all) and their differences.
    live = [(None, np.zeros(len(a), np.uint8)) for _, a in pe.code]
    pat, specific, n_fixed = [], 0, 0
    for rva, size, data, kind, boiler, _ in instrs:
        if len(pat) + size > MAX_LEN:
            return None
        fixed = [k == 1 or (k == 2 and not mask_layout) for k in kind]
        for k, (b, f) in enumerate(zip(data, fixed)):
            if not f:
                continue
            at, n_fixed = len(pat) + k, n_fixed + 1
            for s, (_, a) in enumerate(pe.code):
                idx, miss = live[s]
                if idx is None:
                    miss[:len(a) - at] += a[at:] != b
                    miss[len(a) - at:] = 255  # would run past the section end
                    if n_fixed >= MARGIN + 2:
                        idx = np.flatnonzero(miss < MARGIN)
                        live[s] = idx, miss[idx]
                else:
                    ok = idx + at < len(a)
                    idx, miss = idx[ok], miss[ok]
                    miss = miss + (a[idx + at] != b)
                    ok = miss < MARGIN
                    live[s] = idx[ok], miss[ok]
        pat += zip(data, fixed)
        if not boiler:
            specific += sum(fixed)
        if n_fixed < MIN_FIXED or specific < MIN_SPECIFIC or rva + size < must_cover:
            continue
        if [va + int(x) for (va, _), (idx, _) in zip(pe.code, live) for x in idx] == [start]:
            while not pat[-1][1] and start + len(pat) > must_cover:
                pat.pop()
            return pat
    return None


def pe_row(pe, name, rva, kind, site_pick):
    if kind == "Func" and name not in site_pick:
        ext = pe.extent(rva)
        if ext and ext[0] != rva:
            sys.exit(f"{name}: 0x{rva:08X} is inside another function")
        instrs = pe_instructions(pe, rva, ext and ext[1])
        for mask_layout in (True, False):
            got = grow(pe, instrs, mask_layout, rva)
            if got:
                return 0, 0, got, "direct" if mask_layout else "direct, layout values kept"
    best, tried = None, 0
    for site in pe.sites(rva):
        if site != site_pick.get(name, site) or tried >= MAX_SITES:
            continue
        ext = pe.extent(site)
        if not ext:
            continue
        instrs = pe_instructions(pe, *ext)
        idx = [(i, r) for i, ins in enumerate(instrs) for r in ins[5] if ins[0] + r[0] == site and r[1] == rva]
        if not idx:
            continue
        tried += 1
        i, (off, _) = idx[0]
        end = instrs[i][0] + instrs[i][1]
        for first in (i, max(0, i - 4), max(0, i - 8)):
            got = grow(pe, instrs[first:], True, end)
            if got:
                start = instrs[first][0]
                cand = (site - start, end - start, got, f"reference at 0x{site:08X}")
                if best is None or len(cand[2]) < len(best[2]):
                    best = cand
                break
    return best


def find_all(pe, pattern):
    """Every match of a pattern text over all executable sections."""
    rx = b"".join(b"." if x == "??" else re.escape(bytes([int(x, 16)])) for x in pattern.split())
    rx = re.compile(b"(?=" + rx + b")", re.S)
    return [va + h.start() for va, a in pe.code for h in rx.finditer(a.data)]


def resolve_in(pe, pattern, d, e):
    hits = find_all(pe, pattern)
    if len(hits) != 1:
        return len(hits), 0
    if not e:
        return 1, hits[0]
    return 1, hits[0] + e + struct.unpack("<i", pe.read(hits[0] + d, 4))[0]


def generate_from_pe(pe, pick, out):
    if (pe.stamp, pe.image) != (KNOWN_STAMP, KNOWN_IMAGE):
        sys.exit("this is not the known build the RVAs in TABLE belong to; use --check on it")
    bad, lines = 0, []
    for name, rva, kind in TABLE:
        row = pe_row(pe, name, rva, kind, pick)
        if not row:
            bad += 1
            lines.append(f'OSTIM_SIG({name}, 0x{rva:08X}u, {kind}, NoBytes, 0, 0, "")\n')
            print(f"{name:17s}FAILED: no unique signature")
            continue
        d, e, pat, how = row
        ok = resolve_in(pe, text(pat), d, e) == (1, rva)
        bad += not ok
        lines.append(f'OSTIM_SIG({name}, 0x{rva:08X}u, {kind}, {"Candidate" if ok else "Insufficient"}, {d}, {e}, '
                     f'"{text(pat)}")\n')
        print(f"{name:17s}{'ok ' if ok else 'BAD'} len={len(pat):3d} fixed={sum(f for _, f in pat):3d} "
              f"({how})", flush=True)
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("// Generated by tools/make_signatures.py --pe - do not edit by hand.\n"
                f"// Build {pe.stamp} / 0x{pe.image:08X}: every row matches exactly once in all executable sections and\n"
                f"// gives knownRva; any other place differs in at least {MARGIN} fixed bytes.\n"
                "// OSTIM_SIG(name, knownRva, kind, grade, dispOff, endOff, pattern); endOff != 0: the address is the\n"
                "// target of the rel32 at dispOff.\n")
        f.writelines(lines)
    print(f"{len(TABLE) - bad} of {len(TABLE)} unique and correct")
    return bad


def check(pe, inc):
    known, bad = (pe.stamp, pe.image) == (KNOWN_STAMP, KNOWN_IMAGE), 0
    print(f"stamp={pe.stamp} image=0x{pe.image:08X} ({'known' if known else 'UNKNOWN'} build)")
    rows = re.findall(r'OSTIM_SIG\((\w+), 0x(\w+)u, \w+, \w+, (\d+), (\d+), "([^"]*)"\)', open(inc, encoding="utf-8").read())
    for name, rva, d, e, pattern in rows:
        n, at = resolve_in(pe, pattern, int(d), int(e)) if pattern else (0, 0)
        ok = n == 1 and (not known or at == int(rva, 16))
        bad += not ok
        print(f"{name:17s}{'ok ' if ok else 'NOT FOUND' if n != 1 else 'WRONG'} matches={n} rva=0x{at:08X} (was 0x{rva})")
    print(f"{len(rows) - bad} of {len(rows)} resolved")
    return bad


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("inputs", nargs="*", help="byte text files (fallback)")
    ap.add_argument("--pe", help="game executable, opened read-only")
    ap.add_argument("--check", metavar="INC", help="with --pe: only report how the signatures in INC resolve")
    ap.add_argument("-o", "--out")
    ap.add_argument("--site", action="append", default=[], metavar="NAME=0xRVA",
                    help="use the reference at this displacement RVA for an address")
    a = ap.parse_args()
    pick = {k: int(v, 16) for k, v in (s.split("=") for s in a.site)}
    if a.pe and a.check:
        sys.exit(1 if check(Pe(a.pe), a.check) else 0)
    if not a.out or bool(a.pe) == bool(a.inputs):
        ap.error("give -o and either --pe or byte text files")
    if a.pe:
        sys.exit(1 if generate_from_pe(Pe(a.pe), pick, a.out) else 0)
    rows = build(*load(a.inputs), pick)
    with open(a.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("// Generated by tools/make_signatures.py - do not edit by hand.\n"
                "// OSTIM_SIG(name, knownRva, kind, grade, dispOff, endOff, pattern); endOff != 0: the address is the\n"
                "// target of the rel32 at dispOff. \"Candidate\" = enough bytes, NOT proven unique (see SELFTEST).\n")
        for n, r, k, g, d, e, p in rows:
            f.write(f'OSTIM_SIG({n}, 0x{r:08X}u, {k}, {g}, {d}, {e}, "{p}")\n')
    for n, _, _, g, _, e, p in rows:
        print(f"{n:17s}{g:13s}{sum(x != '??' for x in p.split()):3d} fixed bytes{' (via reference)' if e else ''}")


if __name__ == "__main__":
    main()
