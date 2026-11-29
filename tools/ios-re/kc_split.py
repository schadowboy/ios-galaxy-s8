#!/usr/bin/env python3
"""Split an old-style (non-fileset) prelinked iOS kernelcache into per-kext
Mach-O files (segments stitched from the prelinked image) and write
kexts.json with the PRELINK_INFO dictionary (bundle id, personalities,
libraries).  Output stays under /root/work/re (never in git).

usage: kc_split.py KERNELCACHE OUTDIR
"""
import sys, os, json, plistlib, struct

kc, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
d = open(kc, 'rb').read()

# --- parse kernelcache segments (vmaddr -> file offset)
def segs(buf, base=0):
    magic, cpu, sub, ft, ncmds, sz, fl, _ = struct.unpack_from('<8I', buf, base)
    o = base + 32
    res = []
    for _ in range(ncmds):
        cmd, cs = struct.unpack_from('<II', buf, o)
        if cmd == 0x19:
            name = buf[o+8:o+24].split(b'\0')[0].decode()
            vm, vs, fo, fs, mp, ip, ns, fl = struct.unpack_from('<QQQQiiII', buf, o+24)
            res.append((name, vm, vs, fo, fs, o, cs))
        o += cs
    return res

ks = segs(d)
def v2o(va):
    for n, vm, vs, fo, fs, _, _ in ks:
        if vm <= va < vm + vs and fs:
            return fo + (va - vm)
    return None

info = None
for n, vm, vs, fo, fs, _, _ in ks:
    if n == '__PRELINK_INFO':
        info = d[fo:fo+fs].rstrip(b'\0')
import xml.etree.ElementTree as ET
ids = {}
def conv(e):
    t = e.tag
    if 'IDREF' in e.attrib:
        return ids[e.attrib['IDREF']]
    if t == 'dict':
        r = {}
        k = None
        for c in e:
            if c.tag == 'key':
                k = c.text or ''
            else:
                r[k] = conv(c)
        v = r
    elif t == 'array':
        v = [conv(c) for c in e]
    elif t == 'string' or t == 'key':
        v = e.text or ''
    elif t == 'integer':
        v = int((e.text or '0'), 0)
    elif t == 'data':
        import base64
        v = base64.b64decode(e.text or '')
    elif t == 'true':
        v = True
    elif t == 'false':
        v = False
    else:
        v = e.text
    if 'ID' in e.attrib:
        ids[e.attrib['ID']] = v
    return v
root = ET.fromstring(info.decode('utf8', 'replace'))
pl = conv(root)
items = {}
for it in pl['_PrelinkInfoDictionary']:
    items[it.get('CFBundleIdentifier', 'noid-%d' % len(items))] = it
meta = {}
n_ok = 0
for bid, it in items.items():
    ent = {k: v for k, v in it.items() if not k.startswith('_Prelink') or k in
           ('_PrelinkExecutableLoadAddr', '_PrelinkExecutableSize', '_PrelinkExecutableSourceAddr')}
    for k in list(ent):
        if isinstance(ent[k], bytes):
            ent[k] = ent[k].hex()
    meta[bid] = ent
    la = it.get('_PrelinkExecutableLoadAddr')
    if la is None:
        continue
    o = v2o(la)
    if o is None:
        continue
    # build a standalone Mach-O: header copied, segments appended with file offsets rewritten
    hdr = bytearray(d[o:o+0x4000])
    magic, cpu, sub, ft, ncmds, sizeofcmds, fl, _ = struct.unpack_from('<8I', hdr, 0)
    if magic != 0xfeedfacf:
        continue
    pos = 32
    chunks = []
    cur = 0x4000
    for _ in range(ncmds):
        cmd, cs = struct.unpack_from('<II', hdr, pos)
        if cmd == 0x19:
            name = bytes(hdr[pos+8:pos+24]).split(b'\0')[0].decode()
            vm, vs, fo, fs, mp, ip, nsec, flg = struct.unpack_from('<QQQQiiII', hdr, pos+24)
            if name == '__TEXT' and fo == 0:
                pass
            src = v2o(vm) if vs else None
            data = d[src:src+vs] if (src is not None and vs) else b''
            # section file offsets
            so = pos + 72
            for si in range(nsec):
                s_off = struct.unpack_from('<I', hdr, so+48)[0]
                if s_off:
                    struct.pack_into('<I', hdr, so+48, cur + (vm and 0) + max(0, (struct.unpack_from('<Q', hdr, so+32)[0]) - vm))
                so += 80
            struct.pack_into('<QQ', hdr, pos+40, cur, len(data))
            chunks.append(data)
            cur += (len(data) + 0x3fff) & ~0x3fff
        pos += cs
    blob = bytearray(hdr[:0x4000])
    for c in chunks:
        blob += c
        blob += b'\0' * ((-len(c)) % 0x4000)
    safe = bid.replace('/', '_')
    open(os.path.join(out, safe + '.kext'), 'wb').write(blob)
    n_ok += 1
json.dump(meta, open(os.path.join(out, 'kexts.json'), 'w'), indent=1, default=lambda o: o.hex() if isinstance(o, bytes) else str(o))
print('kexts in info:', len(items), 'extracted:', n_ok)
