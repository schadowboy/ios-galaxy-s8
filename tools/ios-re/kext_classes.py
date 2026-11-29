#!/usr/bin/env python3
"""Find the C++ classes each kext registers: call sites of OSMetaClass::OSMetaClass(this, "Name", super, size[, zone...]),
possibly through a one-instruction branch stub.  The class-name string is the ADRP/ADD that loads x1 shortly before the BL.
Writes /root/work/re/reports/kext-classes.json {kext: [{name, size, site}]} and fills table kext_classes in index.sqlite.
"""
import os, struct, json, sqlite3, sys
R = '/root/work/re'
KD = R + '/kexts'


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


def sx(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


def main():
    ctors = set()
    for line in open(R + '/reports/kernel-syms.tsv'):
        a, n, d = line.rstrip('\n').split('\t')
        if n.startswith('__ZN11OSMetaClassC2EPKcPKS_j'):
            ctors.add(int(a, 16))
    out = {}
    for fn in sorted(os.listdir(KD)):
        if not fn.endswith('.kext'):
            continue
        buf = open(os.path.join(KD, fn), 'rb').read()
        S = segs(buf)

        def read_cstr(va):
            for n, vm, vs, fo, fs in S:
                if vm <= va < vm + vs and fs:
                    o = fo + va - vm
                    e = buf.index(b'\0', o, o + 200)
                    return buf[o:e].decode('utf8', 'replace')
            return None
        for n, vm, vs, fo, fs in S:
            if n not in ('__TEXT_EXEC', '__PLK_TEXT_EXEC') or not fs:
                continue
            d = buf[fo:fo + fs]
            nw = len(d) // 4
            words = struct.unpack('<%dI' % nw, d[:nw * 4])
            stubs = set()

            def read64(va):
                for n2, vm2, vs2, fo2, fs2 in S:
                    if vm2 <= va < vm2 + vs2 and fs2:
                        return struct.unpack_from('<Q', buf, fo2 + va - vm2)[0]
                return None
            for i in range(nw - 2):
                w0, w1, w2 = words[i], words[i + 1], words[i + 2]
                if (w0 & 0x9f00001f) == 0x90000010 and (w1 & 0xffc003ff) == 0xf9400210 and w2 == 0xd61f0200:
                    immlo = (w0 >> 29) & 3
                    immhi = (w0 >> 5) & 0x7ffff
                    imm = sx((immhi << 2) | immlo, 21)
                    pg = ((vm + 4 * i) & ~0xfff) + (imm << 12)
                    got = pg + (((w1 >> 10) & 0xfff) << 3)
                    if read64(got) in ctors:
                        stubs.add(vm + 4 * i)
            targets = ctors | stubs
            res = []
            for i, w in enumerate(words):
                if (w >> 26) != 0x25:      # BL
                    continue
                tgt = vm + 4 * i + sx(w & 0x3ffffff, 26) * 4
                if tgt not in targets:
                    continue
                # look back for ADRP x1 / ADD x1,x1
                page = None
                name = None
                for j in range(i - 1, max(i - 14, -1), -1):
                    wj = words[j]
                    if (wj & 0xff8003ff) == 0x91000021 and page is None:      # ADD x1, x1, #imm
                        add = ((wj >> 10) & 0xfff) << (12 if (wj >> 22) & 1 else 0)
                        page = ('add', add, wj)
                    elif (wj & 0x9f00001f) == 0x90000001 and page is not None:  # ADRP x1
                        immlo = (wj >> 29) & 3
                        immhi = (wj >> 5) & 0x7ffff
                        imm = sx((immhi << 2) | immlo, 21)
                        pg = ((vm + 4 * j) & ~0xfff) + (imm << 12)
                        name = read_cstr(pg + page[1])
                        break
                if name:
                    res.append({'name': name, 'site': hex(vm + 4 * i)})
            if res:
                out[fn[:-5]] = res
    os.makedirs(R + '/reports', exist_ok=True)
    json.dump(out, open(R + '/reports/kext-classes.json', 'w'), indent=1)
    con = sqlite3.connect(R + '/index.sqlite')
    con.execute('DROP TABLE IF EXISTS kext_classes')
    con.execute('CREATE TABLE kext_classes(bundle_id TEXT, class TEXT, site TEXT)')
    con.executemany('INSERT INTO kext_classes VALUES (?,?,?)', [(k, c['name'], c['site']) for k, v in out.items() for c in v])
    con.execute('CREATE INDEX IF NOT EXISTS i_kc_class ON kext_classes(class)')
    con.commit()
    print('kexts with classes:', len(out), 'classes:', sum(len(v) for v in out.values()))


main()
