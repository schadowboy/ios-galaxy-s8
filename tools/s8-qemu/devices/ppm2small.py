#!/usr/bin/env python3
"""ppm2small.py IN.ppm OUT.png: quarter-size PNG of a screendump (stdlib only); prints how much of the picture is not black."""
import struct, sys, zlib

d = open(sys.argv[1], "rb").read()
parts, i = [], 0
while len(parts) < 4:
    while d[i:i + 1].isspace():
        i += 1
    j = i
    while not d[j:j + 1].isspace():
        j += 1
    parts.append(d[i:j])
    i = j
w, h = int(parts[1]), int(parts[2])
px = d[i + 1:]
rows, lit = [], 0
for y in range(h // 4):
    r = bytearray([0])
    for x in range(w // 4):
        o = (y * 4 * w + x * 4) * 3
        c = px[o:o + 3]
        r += c
        if max(c) > 16:
            lit += 1
    rows.append(bytes(r))


def chunk(t, b):
    return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))


open(sys.argv[2], "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w // 4, h // 4, 8, 2, 0, 0, 0)) +
                              chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b""))
print("%d%% lit" % (100 * lit // ((w // 4) * (h // 4))))
