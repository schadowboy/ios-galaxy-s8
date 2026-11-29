#!/usr/bin/env python3
"""Heuristic scan of every split kext for IOUserClient external-method tables.

 modern  IOExternalMethodDispatch[] : {fn(8), scalarIn u32, structIn u32, scalarOut u32, structOut u32}  (24 bytes)
 legacy  IOExternalMethod[]         : {object(8), func(8 ptr + 8 adj), flags(8), count0(8), count1(8)}     (48 bytes)

Reports runs of >= 2 consecutive plausible entries with the data address, the selector index and the target function
address (inside the kext's own text).  Output: /root/work/re/reports/kext-tables.json  (kext -> list of tables).
Heuristic: false positives possible, always check a table against the decompiled externalMethod before trusting it.
"""
import struct, os, sys, json
KD = '/root/work/re/kexts'
OUT = '/root/work/re/reports'
os.makedirs(OUT, exist_ok=True)


def segs(buf):
    magic, cpu, sub, ft, ncmds, sz, fl, _ = struct.unpack_from('<8I', buf, 0)
    o = 32
    res = []
    for _ in range(ncmds):
        cmd, cs = struct.unpack_from('<II', buf, o)
        if cmd == 0x19:
            name = buf[o+8:o+24].split(b'\0')[0].decode()
            vm, vs, fo, fs = struct.unpack_from('<QQQQ', buf, o+24)
            res.append((name, vm, vs, fo, fs))
        o += cs
    return res


def main():
    res = {}
    for fn in sorted(os.listdir(KD)):
        if not fn.endswith('.kext'):
            continue
        buf = open(os.path.join(KD, fn), 'rb').read()
        S = segs(buf)
        text = [(vm, vm + vs) for n, vm, vs, fo, fs in S if 'TEXT' in n and n != '__TEXT_EXEC' or n == '__TEXT_EXEC']
        textx = [(vm, vm + vs) for n, vm, vs, fo, fs in S if n in ('__TEXT_EXEC', '__PLK_TEXT_EXEC')]
        if not textx:
            textx = text

        def in_text(p):
            return any(a <= p < b for a, b in textx)
        tabs = []
        for n, vm, vs, fo, fs in S:
            if n not in ('__DATA', '__DATA_CONST', '__PLK_DATA_CONST') or not fs:
                continue
            d = buf[fo:fo + fs]
            # modern
            i = 0
            while i + 24 <= len(d):
                run = []
                j = i
                while j + 24 <= len(d):
                    fnp, a, b, c, e = struct.unpack_from('<QIIII', d, j)
                    ok = in_text(fnp) and all(x < 0x100000 or x == 0xFFFFFFFF for x in (a, b, c, e))
                    if not ok:
                        break
                    run.append((fnp, a, b, c, e))
                    j += 24
                if len(run) >= 2 and any(any(r[1:]) for r in run):
                    tabs.append({'kind': 'dispatch', 'addr': hex(vm + i), 'n': len(run),
                                 'entries': [{'sel': k, 'fn': hex(r[0]), 'sIn': r[1], 'stIn': r[2], 'sOut': r[3], 'stOut': r[4]} for k, r in enumerate(run)]})
                    i = j
                else:
                    i += 8
            # legacy
            i = 0
            while i + 48 <= len(d):
                run = []
                j = i
                while j + 48 <= len(d):
                    obj, fnp, adj, flags, c0, c1 = struct.unpack_from('<QQQQQQ', d, j)
                    ok = obj == 0 and in_text(fnp) and adj == 0 and flags < 0x10000 and c0 < 0x100000 and c1 < 0x100000 and flags != 0
                    if not ok:
                        break
                    run.append((fnp, flags, c0, c1))
                    j += 48
                if len(run) >= 2:
                    tabs.append({'kind': 'legacy', 'addr': hex(vm + i), 'n': len(run),
                                 'entries': [{'sel': k, 'fn': hex(r[0]), 'flags': hex(r[1]), 'count0': r[2], 'count1': r[3]} for k, r in enumerate(run)]})
                    i = j
                else:
                    i += 8
        if tabs:
            # ADRP/ADD xrefs from the kext text to each table
            for n, vm, vs, fo, fs in S:
                if n not in ('__TEXT_EXEC', '__PLK_TEXT_EXEC') or not fs:
                    continue
                d = buf[fo:fo + fs]
                nw = len(d) // 4
                words = struct.unpack('<%dI' % nw, d[:nw * 4])
                targets = {}
                for t in tabs:
                    base = int(t['addr'], 16)
                    esz = 24 if t['kind'] == 'dispatch' else 48
                    t['xrefs'] = []
                    targets[t['addr']] = (base, base + esz * t['n'], t)
                for i, w in enumerate(words):
                    if (w & 0x9f000000) != 0x90000000:
                        continue
                    rd = w & 31
                    immlo = (w >> 29) & 3
                    immhi = (w >> 5) & 0x7ffff
                    imm = (immhi << 2) | immlo
                    if imm & (1 << 20):
                        imm -= 1 << 21
                    pc = vm + 4 * i
                    page = (pc & ~0xfff) + (imm << 12)
                    for j in range(i + 1, min(i + 6, nw)):
                        w2 = words[j]
                        if (w2 & 0xff800000) == 0x91000000 and ((w2 >> 5) & 31) == rd:
                            tgt = page + (((w2 >> 10) & 0xfff) << (12 if (w2 >> 22) & 1 else 0))
                            for a, (lo, hi, t) in targets.items():
                                if lo <= tgt < hi:
                                    t['xrefs'].append(hex(vm + 4 * j))
                            break
            res[fn[:-5]] = tabs
    json.dump(res, open(OUT + '/kext-tables.json', 'w'), indent=1)
    print('kexts with tables:', len(res), 'tables:', sum(len(v) for v in res.values()))
    for k, v in res.items():
        print(k, [(t['kind'][0], t['n']) for t in v])


main()
