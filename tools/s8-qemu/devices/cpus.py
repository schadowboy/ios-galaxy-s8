#!/usr/bin/env python3
"""cpus.py SOCK [SAMPLES]: program counter, link register and exception level of every emulated CPU."""
import os, re, sys, time

qmp = {"__name__": "qmp"}
exec(compile(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "qmp.py")).read().replace("\nmain()\n", "\n"), "qmp.py", "exec"), qmp)
q = qmp["Qmp"](sys.argv[1])
n = len(q.cmd("query-cpus-fast"))
for s in range(int(sys.argv[2]) if len(sys.argv) > 2 else 3):
    for cpu in range(n):
        r = q.cmd("human-monitor-command", **{"command-line": "info registers", "cpu-index": cpu})
        pc = re.search(r"\bPC=([0-9a-f]+)", r).group(1)
        lr = re.search(r"\bX30=([0-9a-f]+)", r).group(1)
        st = re.search(r"PSTATE=([0-9a-f]+).*?(EL\d[th]?)", r)
        print("sample %d cpu%d pc=%s lr=%s %s %s" % (s, cpu, pc, lr, st.group(2), st.group(1)))
    time.sleep(1)
