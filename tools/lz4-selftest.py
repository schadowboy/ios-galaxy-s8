#!/usr/bin/env python3
"""Check shim/dreamlte/lz4dec.h against real data: take every segment of a SWEETXNU payload, compress it with python-lz4 (the same call
mkpayload.py --lz4 uses), run the loader's C decoder (tools/lz4dec_test.c) on it and compare. Usage: lz4-selftest.py PAYLOAD [workdir]"""
import os, struct, subprocess, sys, tempfile

import lz4.block

HERE = os.path.dirname(os.path.abspath(__file__))
SEG_TABLE = 0x2a8


def main():
    payload = open(sys.argv[1], 'rb').read()
    work = sys.argv[2] if len(sys.argv) > 2 else tempfile.mkdtemp(prefix='lz4t')
    os.makedirs(work, exist_ok=True)
    exe = os.path.join(work, 'lz4dec_test')
    subprocess.check_call(['gcc', '-O2', '-Wall', '-Wextra', '-Werror', '-o', exe, os.path.join(HERE, 'lz4dec_test.c')])
    magic, ver, nsegs = struct.unpack_from('<8sII', payload, 0)
    assert magic == b'SWEETXNU', magic
    bad = 0
    for i in range(nsegs):
        vmaddr, vmsize, off, size = struct.unpack_from('<4Q', payload, SEG_TABLE + 32 * i)
        raw = payload[off:off + size]
        if not raw:
            continue
        comp = lz4.block.compress(raw, mode='high_compression', compression=12, store_size=False)
        rp, cp = os.path.join(work, 'raw.bin'), os.path.join(work, 'comp.bin')
        open(rp, 'wb').write(raw)
        open(cp, 'wb').write(comp)
        r = subprocess.run([exe, rp, cp], capture_output=True, text=True)
        print('segment %d (vm %#x, %d bytes): %s' % (i, vmaddr, size, (r.stdout or r.stderr).strip()))
        bad += r.returncode != 0
    print('RESULT:', 'ALL OK' if not bad else '%d FAILED' % bad)
    sys.exit(1 if bad else 0)


main()
