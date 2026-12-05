#!/usr/bin/env python3
"""slowdrag.py SOCK X0 Y0 X1 Y1 [STEPS] [SECONDS_PER_STEP]: a drag slow enough for the emulated phone (absolute pointer units)."""
import os, sys, time

qmp = {"__name__": "qmp"}
src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "qmp.py")).read().replace("\nmain()\n", "\n")
exec(compile(src, "qmp.py", "exec"), qmp)
q = qmp["Qmp"](sys.argv[1])
x0, y0, x1, y1 = (int(v) for v in sys.argv[2:6])
n = int(sys.argv[6]) if len(sys.argv) > 6 else 30
dt = float(sys.argv[7]) if len(sys.argv) > 7 else 0.1
qmp["pos"](q, x0, y0)
qmp["btn"](q, True)
time.sleep(0.3)
for i in range(1, n + 1):
    qmp["pos"](q, x0 + (x1 - x0) * i // n, y0 + (y1 - y0) * i // n)
    time.sleep(dt)
qmp["btn"](q, False)
