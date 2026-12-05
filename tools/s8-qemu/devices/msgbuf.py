#!/usr/bin/env python3
"""Kernel message buffer of the running s8-qemu VM.

  msgbuf.py KERNEL OUT [-s SOCK]

KERNEL is the unstripped Mach-O the VM boots (for the address of _msgbufp). The RAM klog ring that read-log.sh --ram
reads is fed by the framebuffer console and stops when iOS takes over the display; this buffer keeps filling. It is a
ring (128 KiB unless the boot-arg msgbuf=<bytes> enlarges it), so read it while the lines you want are still in it.
"""
import os, struct, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
qmp = {"__name__": "qmp"}
exec(compile(open(os.path.join(HERE, "qmp.py")).read().replace("\nmain()\n", "\n"), "qmp.py", "exec"), qmp)


def symbol(path, wanted):
    d = open(path, "rb").read()
    off = 32
    for _ in range(struct.unpack_from("<I", d, 16)[0]):
        cmd, size = struct.unpack_from("<2I", d, off)
        if cmd == 2:  # LC_SYMTAB
            symoff, nsyms, stroff = struct.unpack_from("<3I", d, off + 8)
            for i in range(nsyms):
                strx, ntype, _, _, value = struct.unpack_from("<IBBHQ", d, symoff + 16 * i)
                if (ntype & 0x0e) == 0x0e and d[stroff + strx:stroff + strx + len(wanted) + 1] == wanted.encode() + b"\0":
                    return value
        off += size
    sys.exit("no symbol %s in %s" % (wanted, path))


def main():
    a = sys.argv[1:]
    sock = qmp["SOCK"]
    if "-s" in a:
        i = a.index("-s")
        sock = a[i + 1]
        del a[i:i + 2]
    if len(a) != 2:
        sys.exit(__doc__)
    q = qmp["Qmp"](sock)

    def read(va, n):
        fd, f = tempfile.mkstemp()
        os.close(fd)
        try:
            # QMP integers are signed 64 bit
            q.cmd("memsave", val=va - (1 << 64) if va >= 1 << 63 else va, size=n, filename=f, **{"cpu-index": 0})
            return open(f, "rb").read()
        finally:
            os.unlink(f)

    p = struct.unpack("<Q", read(symbol(a[0], "_msgbufp"), 8))[0]
    magic, size, bufx, _ = struct.unpack("<4i", read(p, 16))
    if magic != 0x063061 or not 0 < size <= 1 << 24:
        sys.exit("no message buffer (magic %#x, size %d): kernel not up, or not the booted kernel" % (magic, size))
    d = read(struct.unpack("<Q", read(p + 16, 8))[0], size)
    text = (d[bufx:] + d[:bufx]).replace(b"\0", b"")
    open(a[1], "wb").write(text)
    print("saved %d bytes of %d to %s" % (len(text), size, a[1]))


main()
