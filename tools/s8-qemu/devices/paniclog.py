#!/usr/bin/env python3
"""paniclog.py KERNEL SOCK: the panic text of a stalled VM, read from XNU's panic buffer (it does not reach the console ring)."""
import os, struct, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
qmp = {"__name__": "qmp"}
exec(compile(open(os.path.join(HERE, "qmp.py")).read().replace("\nmain()\n", "\n"), "qmp.py", "exec"), qmp)
q = qmp["Qmp"](sys.argv[2])

syms = {}
d = open(sys.argv[1], "rb").read()
off = 32
for _ in range(struct.unpack_from("<I", d, 16)[0]):
    cmd, size = struct.unpack_from("<2I", d, off)
    if cmd == 2:
        so, n, st = struct.unpack_from("<3I", d, off + 8)
        for i in range(n):
            x, t, _, _, v = struct.unpack_from("<IBBHQ", d, so + 16 * i)
            if v and (t & 0x0e) == 0x0e:
                syms[d[st + x:d.index(b"\0", st + x)].decode("latin1")] = v
    off += size


def read(va, n):
    fd, f = tempfile.mkstemp()
    os.close(fd)
    try:
        q.cmd("memsave", val=va - (1 << 64) if va >= 1 << 63 else va, size=n, filename=f, **{"cpu-index": 0})
        return open(f, "rb").read()
    finally:
        os.unlink(f)


for name in ("_debug_buf_base", "_debug_buf_ptr", "_debug_buf_size", "_panic_info", "_debugger_panic_str", "_debugger_message"):
    if name in syms:
        print(name, hex(syms[name]), read(syms[name], 8).hex())
base = struct.unpack("<Q", read(syms["_debug_buf_base"], 8))[0]
ptr = struct.unpack("<Q", read(syms["_debug_buf_ptr"], 8))[0]
if base and base < ptr <= base + 0x100000:
    print(read(base, ptr - base).replace(b"\0", b"").decode("latin1")[:6000])
else:
    print("panic buffer empty: base %#x ptr %#x" % (base, ptr))
# the panic strings of the other symbols, if any
for name in ("_panic_info",):
    if name in syms:
        p = struct.unpack("<Q", read(syms[name], 8))[0]
        if p >> 40 == 0xffffff:
            blob = read(p, 0x3000)
            t = blob[blob.find(b"panic"):][:3000] if b"panic" in blob else b""
            print(t.replace(b"\0", b"").decode("latin1"))
