#!/usr/bin/env python3
"""Boot-arg names the kernel and the kexts parse: call sites of PE_parse_boot_argn(name, ...) with the name literal loaded by ADRP/ADD x0.
Scans the whole kernelcache text directly (direct BL) and every split kext (BL via the GOT stub).  Writes
/root/work/re/reports/bootargs.tsv (name, where, call-site) and table `bootargs` in index.sqlite."""
import struct, os, sqlite3, sys, re
R = '/root/work/re'
KC = [os.path.join(dp, f) for dp, _, fn in os.walk(R + '/kernel') for f in fn if f.startswith('kernelcache')][0]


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


def scan(buf, target, where, vmap=None):
    S = segs(buf)

    def read_cstr(va):
        for n, vm, vs, fo, fs in S:
            if vm <= va < vm + vs and fs:
                o = fo + va - vm
                e = buf.index(b'\0', o, o + 100)
                return buf[o:e].decode('utf8', 'replace')
        return None

    def read64(va):
        for n, vm, vs, fo, fs in S:
            if vm <= va < vm + vs and fs:
                return struct.unpack_from('<Q', buf, fo + va - vm)[0]
    out = []
    for n, vm, vs, fo, fs in S:
        if n not in ('__TEXT_EXEC', '__PLK_TEXT_EXEC') or not fs:
            continue
        d = buf[fo:fo + fs]
        nw = len(d) // 4
        words = struct.unpack('<%dI' % nw, d[:nw * 4])
        tg = {target}
        for i in range(nw - 2):
            w0, w1, w2 = words[i], words[i + 1], words[i + 2]
            if (w0 & 0x9f00001f) == 0x90000010 and (w1 & 0xffc003ff) == 0xf9400210 and w2 == 0xd61f0200:
                pg = ((vm + 4 * i) & ~0xfff) + (sx(((w0 >> 5) & 0x7ffff) << 2 | ((w0 >> 29) & 3), 21) << 12)
                if read64(pg + (((w1 >> 10) & 0xfff) << 3)) == target:
                    tg.add(vm + 4 * i)
        for i, w in enumerate(words):
            if (w >> 26) != 0x25:
                continue
            if vm + 4 * i + sx(w & 0x3ffffff, 26) * 4 not in tg:
                continue
            add = None
            for j in range(i - 1, max(i - 12, -1), -1):
                wj = words[j]
                if (wj >> 26) in (0x25, 0x05) or (wj & 0xfffffc1f) in (0xd65f0000, 0xd63f0000):
                    break
                if (wj & 0xff8003ff) == 0x91000000 and add is None:      # ADD x0, x0, #imm
                    add = ((wj >> 10) & 0xfff) << (12 if (wj >> 22) & 1 else 0)
                elif (wj & 0x9f00001f) == 0x90000000 and add is not None:  # ADRP x0
                    imm = sx(((wj >> 5) & 0x7ffff) << 2 | ((wj >> 29) & 3), 21)
                    s = read_cstr((((vm + 4 * j) & ~0xfff) + (imm << 12)) + add)
                    if s and re.match(r'^-?[A-Za-z0-9_][A-Za-z0-9_.\-]{1,48}$', s):
                        out.append((s, where, hex(vm + 4 * i)))
                    break
    return out


def main():
    tgt = None
    for line in open(R + '/reports/kernel-syms.tsv'):
        a, n, d = line.rstrip('\n').split('\t')
        if n == '_PE_parse_boot_argn':
            tgt = int(a, 16)
    rows = scan(open(KC, 'rb').read(), tgt, 'kernelcache')
    seen = {(r[0], r[2]) for r in rows}
    for fn in sorted(os.listdir(R + '/kexts')):
        if fn.endswith('.kext'):
            for r in scan(open(R + '/kexts/' + fn, 'rb').read(), tgt, fn[:-5]):
                rows.append(r)
    rows = sorted(set(rows))
    os.makedirs(R + '/reports', exist_ok=True)
    with open(R + '/reports/bootargs.tsv', 'w') as f:
        for r in rows:
            f.write('\t'.join(r) + '\n')
    con = sqlite3.connect(R + '/index.sqlite')
    con.execute('DROP TABLE IF EXISTS bootargs')
    con.execute('CREATE TABLE bootargs(name TEXT, where_ TEXT, site TEXT)')
    con.executemany('INSERT INTO bootargs VALUES (?,?,?)', rows)
    con.commit()
    print('boot-arg call sites:', len(rows), 'distinct names:', len({r[0] for r in rows}))


main()
