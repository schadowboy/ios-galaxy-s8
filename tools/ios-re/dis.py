#!/usr/bin/env python3
"""dis.py KEXT_BUNDLE_ID_OR_FILE ADDR [NBYTES]: capstone disassembly of the split kext at a virtual address."""
import struct, sys, capstone
f = sys.argv[1]
if not f.endswith('.kext'):
    f = '/root/work/re/kexts/' + f + '.kext'
buf = open(f, 'rb').read()
magic, cpu, sub, ft, ncmds, sz, fl, _ = struct.unpack_from('<8I', buf, 0)
o = 32
S = []
for _ in range(ncmds):
    cmd, cs = struct.unpack_from('<II', buf, o)
    if cmd == 0x19:
        name = buf[o+8:o+24].split(b'\0')[0].decode()
        vm, vs, fo, fs = struct.unpack_from('<QQQQ', buf, o+24)
        S.append((name, vm, vs, fo, fs))
    o += cs
if len(sys.argv) < 3:
    for s in S:
        print(s[0], hex(s[1]), hex(s[2]))
    sys.exit()
va = int(sys.argv[2], 16)
n = int(sys.argv[3]) if len(sys.argv) > 3 else 64
for nm, vm, vs, fo, fs in S:
    if vm <= va < vm + vs and fs:
        data = buf[fo + va - vm: fo + va - vm + n]
md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
for i in md.disasm(data, va):
    print(hex(i.address), i.mnemonic, i.op_str)
