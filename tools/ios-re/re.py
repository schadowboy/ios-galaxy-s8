#!/usr/bin/env python3
"""Query CLI for /root/work/re/index.sqlite (iOS 16.7.16 20H392 offline RE workspace).

  re find-symbol X       exports / imports / ObjC selectors / classes matching X (SQL LIKE, % added)
  re who-imports X       binaries importing symbol X (exact, or LIKE with %)
  re who-exports X       binaries exporting symbol X
  re who-opens-iokit N   userland binaries that reference IOKit service/class name N + matching kext personalities
  re kext N              kext info: personalities, libraries, user clients
  re class N             kext personalities whose IOClass/provider/IONameMatch matches N
  re strings PATTERN     filtered strings (iokit/sysctl/notif/machservice/bootarg/kext strings) matching PATTERN
  re ents KEY            binaries having entitlement KEY (LIKE), with values
  re bin PATH            info for a binary (path LIKE): libs, ents, counts
  re libs PATH           libraries linked by a binary
  re linkers LIB         binaries linking library LIB (LIKE)
  re mach NAME           launchd plists providing mach service NAME (LIKE) / program of a label
  re launchd LABEL       launchd job info
  re bootargs PATTERN    boot-arg names the kernel/kexts parse (PE_parse_boot_argn call sites) matching PATTERN
  re sel X               which binaries define/mention ObjC selector X
  re sql 'SELECT ...'    raw SQL
"""
import sqlite3, sys, json, os

DB = os.environ.get('RE_DB', '/root/work/re/index.sqlite')


def q(con, sql, args=(), limit=None):
    cur = con.execute(sql, args)
    rows = cur.fetchall()
    return rows


def like(x):
    return x if '%' in x else '%' + x + '%'


def pr(rows, limit=300):
    for i, r in enumerate(rows):
        if i >= limit:
            print('... %d more (RE_LIMIT=N to raise)' % (len(rows) - limit))
            break
        print('\t'.join('' if c is None else str(c) for c in r))


def main():
    a = sys.argv[1:]
    if not a or a[0] in ('-h', '--help'):
        print(__doc__)
        return
    con = sqlite3.connect(DB)
    lim = int(os.environ.get('RE_LIMIT', '300'))
    c, x = a[0], (a[1] if len(a) > 1 else '')
    if c == 'find-symbol':
        print('# exports'); pr(q(con, 'SELECT path,name FROM v_exports WHERE name LIKE ? ORDER BY name LIMIT 2000', (like(x),)), lim)
        print('# imports (distinct names)'); pr(q(con, 'SELECT DISTINCT n.name FROM names n JOIN imports i ON i.name=n.id WHERE n.name LIKE ? LIMIT 500', (like(x),)), lim)
        print('# objc classes'); pr(q(con, 'SELECT path,name FROM v_classes WHERE name LIKE ? LIMIT 500', (like(x),)), lim)
        print('# objc selectors'); pr(q(con, 'SELECT name,count(*) FROM v_sels WHERE name LIKE ? GROUP BY name LIMIT 500', (like(x),)), lim)
    elif c == 'who-imports':
        op = 'LIKE' if '%' in x else '='
        pr(q(con, 'SELECT path,name,lib FROM v_imports WHERE name %s ? ORDER BY path' % op, (x,)), lim)
        if op == '=' and not x.startswith('_'):
            pr(q(con, 'SELECT path,name,lib FROM v_imports WHERE name = ? ORDER BY path', ('_' + x,)), lim)
    elif c == 'who-exports':
        op = 'LIKE' if '%' in x else '='
        pr(q(con, 'SELECT path,name FROM v_exports WHERE name %s ? ORDER BY path' % op, (x,)), lim)
        if op == '=' and not x.startswith('_'):
            pr(q(con, 'SELECT path,name FROM v_exports WHERE name = ? ORDER BY path', ('_' + x,)), lim)
    elif c == 'who-opens-iokit':
        print('# userland binaries referencing the name (iokit-class / iokit-name? / userclient strings)')
        pr(q(con, "SELECT path,cat,s FROM v_strs WHERE cat IN ('iokit-class','iokit-name?','userclient') AND s LIKE ? ORDER BY path", (like(x),)), lim)
        print('# sandbox entitlements allowing this user-client class (com.apple.security.*iokit-user-client-class)')
        pr(q(con, "SELECT path,key FROM v_ents WHERE key LIKE '%iokit-user-client-class' AND value LIKE ? ORDER BY path", ('%"' + x + '"%',)), lim)
        print('# kext personalities')
        pr(q(con, "SELECT bundle_id,pname,ioclass,provider,namematch,userclient FROM personalities WHERE ioclass LIKE ? OR provider LIKE ? OR namematch LIKE ? OR userclient LIKE ? OR pname LIKE ?", (like(x),) * 5), lim)
        print('# kext/kernel strings (class names in kext binaries)')
        pr(q(con, "SELECT path,s FROM v_strs WHERE cat='str' AND s = ? LIMIT 50", (x,)), lim)
    elif c in ('kext', 'class'):
        pr(q(con, "SELECT bundle_id,name,version,exe_addr,exe_size FROM kexts WHERE bundle_id LIKE ? OR name LIKE ?", (like(x),) * 2), lim)
        print('# personalities')
        pr(q(con, "SELECT bundle_id,pname,ioclass,provider,namematch,userclient,substr(other,1,200) FROM personalities WHERE bundle_id LIKE ? OR ioclass LIKE ? OR provider LIKE ? OR namematch LIKE ? OR userclient LIKE ?", (like(x),) * 5), lim)
        print('# libraries (kext deps)')
        pr(q(con, "SELECT bundle_id,lib,version FROM kext_libs WHERE bundle_id LIKE ? ORDER BY lib", (like(x),)), lim)
    elif c == 'strings':
        pr(q(con, 'SELECT path,cat,s FROM v_strs WHERE s LIKE ? ORDER BY cat,path LIMIT 5000', (like(x),)), lim)
    elif c == 'ents':
        pr(q(con, 'SELECT path,key,substr(value,1,200) FROM v_ents WHERE key LIKE ? ORDER BY key,path', (like(x),)), lim)
    elif c == 'bin':
        for r in q(con, 'SELECT id,source,path,kind,size,uuid,minos,sdk,filetype,signed,nimports,nexports FROM binaries WHERE path LIKE ?', (like(x),)):
            print('\t'.join(map(str, r)))
            print('  libs:', ', '.join(l.split('/')[-1] for (l,) in q(con, 'SELECT lib FROM libs WHERE bin=?', (r[0],))))
            for k, v in q(con, 'SELECT key,value FROM ents WHERE bin=?', (r[0],)):
                print('  ent', k, '=', v[:150])
    elif c == 'libs':
        pr(q(con, 'SELECT path,lib FROM v_libs WHERE path LIKE ?', (like(x),)), lim)
    elif c == 'linkers':
        pr(q(con, 'SELECT path,lib FROM v_libs WHERE lib LIKE ? ORDER BY path', (like(x),)), lim)
    elif c == 'mach':
        pr(q(con, 'SELECT m.name,l.label,l.program,l.path FROM mach_services m JOIN launchd l ON l.id=m.launchd WHERE m.name LIKE ?', (like(x),)), lim)
    elif c == 'launchd':
        pr(q(con, 'SELECT label,program,args,runatload,keepalive,username,events,path FROM launchd WHERE label LIKE ? OR program LIKE ?', (like(x),) * 2), lim)
        pr(q(con, 'SELECT m.name FROM mach_services m JOIN launchd l ON l.id=m.launchd WHERE l.label LIKE ? OR l.program LIKE ?', (like(x),) * 2), lim)
    elif c == 'bootargs':
        pr(q(con, 'SELECT name, where_, site FROM bootargs WHERE name LIKE ? ORDER BY name', (like(x),)), lim)
    elif c == 'sel':
        pr(q(con, 'SELECT path,name FROM v_sels WHERE name LIKE ? LIMIT 2000', (like(x),)), lim)
    elif c == 'sql':
        pr(q(con, x), lim)
    else:
        print(__doc__)


main()
