#!/usr/bin/env python3
"""annotate.py FILE...  : replace Ghidra FUN_/EXT_FUN_/DAT_ addresses in decompiler output of kexts by kernel symbol names
(kernelcache symbol table, c++filt demangled).  The symbol map is cached in /root/work/re/reports/kernel-syms.tsv.
Also usable as a filter:  cat out.c | annotate.py -
"""
import sys, os, re, subprocess
R = '/root/work/re'
MAP = R + '/reports/kernel-syms.tsv'


def build():
    import lief
    lief.logging.disable()
    kp = [os.path.join(dp, f) for dp, _, fn in os.walk(R + '/kernel') for f in fn if f.startswith('kernelcache')][0]
    k = lief.MachO.parse(kp).at(0)
    syms = [(s.value, s.name) for s in k.symbols if s.name and s.value]
    names = [n for _, n in syms]
    try:
        p = subprocess.run(['c++filt'], input='\n'.join(n[1:] if n.startswith('__Z') else n for n in names),capture_output=True, text=True)
        dem = p.stdout.split('\n')
    except Exception:
        dem = names
    os.makedirs(R + '/reports', exist_ok=True)
    with open(MAP, 'w') as f:
        for (a, n), d in zip(syms, dem):
            f.write('%016x\t%s\t%s\n' % (a, n, d))


def load():
    if not os.path.exists(MAP):
        build()
    m = {}
    for line in open(MAP):
        a, n, d = line.rstrip('\n').split('\t')
        m[a] = d if d and d != n else n
    return m


RE = re.compile(r'(?:thunk_)?(?:EXT_)?(?:FUN|DAT|PTR_FUN|PTR_LAB|LAB)_([0-9a-f]{16})')


def clean(name):
    name = re.sub(r'[^A-Za-z0-9_]', '_', name)
    return name[:100]


def main():
    m = load()
    args = sys.argv[1:] or ['-']
    for fn in args:
        txt = sys.stdin.read() if fn == '-' else open(fn).read()
        def rep(mo):
            a = mo.group(1)
            if a in m:
                return 'KSYM_' + clean(m[a]) + '/*' + mo.group(0) + '*/'
            return mo.group(0)
        out = RE.sub(rep, txt)
        if fn == '-':
            sys.stdout.write(out)
        else:
            open(fn, 'w').write(out)


main()
