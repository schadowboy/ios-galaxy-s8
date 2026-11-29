#!/usr/bin/env python3
"""Build /root/work/re/index.sqlite from the iOS 16.7.16 (20H392) OS filesystem
(mounted read-only at /mnt/ios), the extracted dyld shared cache dylibs
(/root/work/re/dsc-dylibs) and the split kernelcache kexts (/root/work/re/kexts).

usage: build_index.py SOURCE...   SOURCE in {fs, dsc, kext, plist, final}
Each source is (re)built independently.  Run as root in WSL.  Output is outside git.
"""
import os, sys, re, json, struct, sqlite3, plistlib, time, traceback
from multiprocessing import Pool

R = '/root/work/re'
DB = R + '/index.sqlite'
FSROOT = '/mnt/ios'
DSCDIR = R + '/dsc-dylibs'
KEXTDIR = R + '/kexts'

SCHEMA = """
CREATE TABLE IF NOT EXISTS names(id INTEGER PRIMARY KEY, name TEXT UNIQUE);
CREATE TABLE IF NOT EXISTS binaries(id INTEGER PRIMARY KEY, source TEXT, path TEXT, kind TEXT, size INTEGER,
  uuid TEXT, minos TEXT, sdk TEXT, filetype TEXT, signed INTEGER, nimports INTEGER, nexports INTEGER);
CREATE TABLE IF NOT EXISTS libs(bin INTEGER, lib TEXT, weak INTEGER);
CREATE TABLE IF NOT EXISTS imports(bin INTEGER, name INTEGER, lib TEXT);
CREATE TABLE IF NOT EXISTS exports(bin INTEGER, name INTEGER);
CREATE TABLE IF NOT EXISTS objc_classes(bin INTEGER, name INTEGER);
CREATE TABLE IF NOT EXISTS objc_sels(bin INTEGER, name INTEGER);
CREATE TABLE IF NOT EXISTS ents(bin INTEGER, key TEXT, value TEXT);
CREATE TABLE IF NOT EXISTS strs(bin INTEGER, cat TEXT, s TEXT);
CREATE TABLE IF NOT EXISTS launchd(id INTEGER PRIMARY KEY, path TEXT, kind TEXT, label TEXT, program TEXT,
  args TEXT, runatload INTEGER, keepalive TEXT, username TEXT, events TEXT, raw TEXT);
CREATE TABLE IF NOT EXISTS mach_services(launchd INTEGER, name TEXT, label TEXT);
CREATE TABLE IF NOT EXISTS xpcservices(path TEXT, bundle_id TEXT, exe TEXT, info TEXT);
CREATE TABLE IF NOT EXISTS kexts(bundle_id TEXT PRIMARY KEY, name TEXT, version TEXT, exe_addr TEXT,
  exe_size INTEGER, path TEXT, has_exe INTEGER);
CREATE TABLE IF NOT EXISTS kext_libs(bundle_id TEXT, lib TEXT, version TEXT);
CREATE TABLE IF NOT EXISTS personalities(id INTEGER PRIMARY KEY, bundle_id TEXT, pname TEXT, ioclass TEXT,
  provider TEXT, namematch TEXT, userclient TEXT, other TEXT);
CREATE VIEW IF NOT EXISTS v_imports AS SELECT b.path AS path, n.name AS name, i.lib AS lib FROM imports i JOIN names n ON n.id=i.name JOIN binaries b ON b.id=i.bin;
CREATE VIEW IF NOT EXISTS v_exports AS SELECT b.path AS path, n.name AS name FROM exports e JOIN names n ON n.id=e.name JOIN binaries b ON b.id=e.bin;
CREATE VIEW IF NOT EXISTS v_sels AS SELECT b.path AS path, n.name AS name FROM objc_sels e JOIN names n ON n.id=e.name JOIN binaries b ON b.id=e.bin;
CREATE VIEW IF NOT EXISTS v_classes AS SELECT b.path AS path, n.name AS name FROM objc_classes e JOIN names n ON n.id=e.name JOIN binaries b ON b.id=e.bin;
CREATE VIEW IF NOT EXISTS v_ents AS SELECT b.path AS path, e.key AS key, e.value AS value FROM ents e JOIN binaries b ON b.id=e.bin;
CREATE VIEW IF NOT EXISTS v_strs AS SELECT b.path AS path, s.cat AS cat, s.s AS s FROM strs s JOIN binaries b ON b.id=s.bin;
CREATE VIEW IF NOT EXISTS v_libs AS SELECT b.path AS path, l.lib AS lib FROM libs l JOIN binaries b ON b.id=l.bin;
"""

IOK_LOOKUP = {'_IOServiceMatching', '_IOServiceNameMatching', '_IOServiceGetMatchingService',
              '_IOServiceGetMatchingServices', '_IOBSDNameMatching', '_IORegistryEntryFromPath',
              '_IOServiceAddMatchingNotification', '_IORegistryEntrySearchCFProperty',
              '_IORegistryEntryCreateCFProperty', '_IOServiceOpen', '_IOServiceAddInterestNotification',
              '_IOHIDEventSystemClientCreate', '_IOHIDManagerCreate', '_IOMasterPort', '_IOMainPort',
              '_IOServiceWaitQuiet', '_IORegistryEntryGetChildIterator'}

RE_IDENT = re.compile(r'^[A-Za-z][A-Za-z0-9_,\-]{2,63}$')
RE_SYSCTL = re.compile(r'^(kern|hw|vm|machdep|debug|net|security|sysctl|vfs|user|ipc)\.[a-z0-9_.\-]{2,60}$')
RE_REVDOM = re.compile(r'^com\.apple\.[A-Za-z0-9_.\-]{3,120}$')
RE_NOTIF = re.compile(r'^[A-Za-z][A-Za-z0-9_.]{4,100}(Notification|NotificationName)$')
RE_UC = re.compile(r'^[A-Za-z0-9_]{3,64}(UserClient|Client)$')
RE_BOOTARG = re.compile(r'^-?[a-z][a-z0-9_\-]{2,30}=?$')
RE_PROP = re.compile(r'^[A-Za-z][A-Za-z0-9_,\- ]{2,63}$')


def cstrings(data):
    return [x.decode('utf8', 'replace') for x in data.split(b'\0') if x]


def sec_bytes(b, segname, secname):
    out = []
    for s in b.sections:
        if s.name == secname and (segname is None or s.segment_name == segname):
            try:
                out.append(bytes(s.content))
            except Exception:
                pass
    return out


def parse_ents(blob):
    """blob: raw code-signature SuperBlob. Return dict of entitlements (XML plist)."""
    try:
        if len(blob) < 12 or struct.unpack('>I', blob[:4])[0] != 0xfade0cc0:
            return {}
        count = struct.unpack('>I', blob[8:12])[0]
        for i in range(count):
            t, off = struct.unpack('>II', blob[12 + 8 * i:20 + 8 * i])
            if blob[off:off + 4] == b'\xfa\xde\x71\x71':
                ln = struct.unpack('>I', blob[off + 4:off + 8])[0]
                return plistlib.loads(blob[off + 8:off + ln])
    except Exception:
        pass
    return {}


def flat(v):
    if isinstance(v, (list, tuple)):
        return json.dumps(v, default=str)
    if isinstance(v, dict):
        return json.dumps(v, default=str)
    return str(v)


def analyze(args):
    """Worker: parse one Mach-O, return plain dict or None."""
    import lief
    lief.logging.disable()
    path, source, rel = args
    try:
        with open(path, 'rb') as f:
            head = f.read(4)
        if head not in (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe', b'\xbe\xba\xfe\xca'):
            return None
        fat = lief.MachO.parse(path)
        if fat is None:
            return None
        b = None
        for i in range(len(fat)):
            c = fat.at(i)
            if c.header.cpu_type == lief.MachO.Header.CPU_TYPE.ARM64:
                if b is None or c.header.cpu_subtype == 0:
                    b = c
        if b is None:
            b = fat.at(0)
        r = {'path': rel, 'source': source, 'size': os.path.getsize(path)}
        r['uuid'] = ''.join('%02x' % x for x in b.uuid.uuid) if b.has_uuid else None
        if b.has_build_version:
            r['minos'] = '.'.join(map(str, b.build_version.minos))
            r['sdk'] = '.'.join(map(str, b.build_version.sdk))
        elif b.has_version_min:
            r['minos'] = '.'.join(map(str, b.version_min.version))
            r['sdk'] = '.'.join(map(str, b.version_min.sdk))
        else:
            r['minos'] = r['sdk'] = None
        r['filetype'] = str(b.header.file_type).split('.')[-1]
        r['libs'] = []
        for l in b.libraries:
            weak = 'WEAK' in str(l.command).upper() or 'REEXPORT' in str(l.command).upper()
            r['libs'].append((l.name, 1 if str(l.command).endswith('LOAD_WEAK_DYLIB') else 0))
        imps = []
        for s in b.imported_symbols:
            lib = ''
            try:
                if s.has_binding_info and s.binding_info.has_library:
                    lib = s.binding_info.library.name
            except Exception:
                pass
            imps.append((s.name, lib))
        r['imports'] = imps
        r['exports'] = sorted({s.name for s in b.exported_symbols})
        # signature / entitlements
        r['signed'] = 1 if b.has_code_signature else 0
        ents = {}
        if b.has_code_signature:
            try:
                cs = b.code_signature
                with open(path, 'rb') as f:
                    f.seek(b.fat_offset + cs.data_offset)
                    ents = parse_ents(f.read(cs.data_size))
            except Exception:
                pass
        r['ents'] = [(k, flat(v)) for k, v in ents.items()]
        # strings
        cs_all = []
        for seg, sec in (('__TEXT', '__cstring'), (None, '__cstring')):
            for x in sec_bytes(b, seg, sec):
                cs_all += cstrings(x)
            if cs_all:
                break
        r['sels'] = sorted({x for sec in sec_bytes(b, None, '__objc_methname') for x in cstrings(sec)})
        r['classes'] = sorted({x for sec in sec_bytes(b, None, '__objc_classname') for x in cstrings(sec)})
        for sec in sec_bytes(b, None, '__ustring'):
            pass
        names = {n for n, _ in imps}
        uses_iokit = bool(names & IOK_LOOKUP)
        uses_bootstrap = any(n in names for n in ('_bootstrap_look_up', '_bootstrap_look_up2',
                                                    '_xpc_connection_create_mach_service',
                                                    '_bootstrap_check_in', '_bootstrap_check_in2',
                                                    '_xpc_connection_create_mach_service'))
        uses_boot = '_PE_parse_boot_argn' in names or 'boot-args' in cs_all or source in ('kext',)
        sset = set(cs_all)
        cats = []
        idents = []
        seen = set()
        for s in sset:
            if len(s) > 160 or len(s) < 3:
                continue
            if RE_SYSCTL.match(s):
                cats.append(('sysctl', s))
            if RE_UC.match(s):
                cats.append(('userclient', s))
            if RE_NOTIF.match(s):
                cats.append(('notif', s))
            if RE_REVDOM.match(s):
                cats.append(('revdom', s))
                if s.endswith('.notification') or '.notify' in s or s.endswith('.changed') or s.endswith('.event'):
                    cats.append(('notif', s))
            if uses_iokit and RE_IDENT.match(s):
                idents.append(s)
            if source in ('fs', 'dsc') and s.startswith(('-', )) and RE_BOOTARG.match(s):
                pass
        r['cats'] = cats
        r['idents'] = idents if uses_iokit else []
        r['uses_iokit'] = uses_iokit
        r['uses_bootstrap'] = uses_bootstrap
        if source == 'kext':
            r['allstrs'] = [s for s in sset if 3 <= len(s) <= 120]
        elif uses_boot and source != 'kext':
            # boot-arg candidates: only in binaries referencing boot-args
            r['bootargs'] = [s for s in sset if RE_BOOTARG.match(s) and len(s) <= 30 and (s.endswith('=') or '-' in s[:2])]
        return r
    except Exception as e:
        return {'path': rel, 'source': source, 'error': repr(e)[:200]}


def kind_of(rel, filetype, source):
    if source == 'kext':
        return 'kext'
    if filetype == 'EXECUTE':
        if '.app/' in rel:
            return 'app'
        if '.appex/' in rel:
            return 'appex'
        if '.xpc/' in rel:
            return 'xpc'
        return 'executable'
    if filetype == 'BUNDLE':
        return 'bundle'
    if filetype == 'DYLIB':
        if '.framework/' in rel:
            return 'framework'
        return 'dylib'
    return filetype.lower()


class Interner:
    def __init__(self, con):
        self.con = con
        self.cache = {}

    def get(self, name):
        i = self.cache.get(name)
        if i is None:
            cur = self.con.execute('SELECT id FROM names WHERE name=?', (name,))
            row = cur.fetchone()
            if row:
                i = row[0]
            else:
                i = self.con.execute('INSERT INTO names(name) VALUES (?)', (name,)).lastrowid
            self.cache[name] = i
        return i


def insert_result(con, itn, r, kc_universe=None):
    if r is None or 'error' in r:
        if r:
            print('ERR', r['path'], r['error'], file=sys.stderr)
        return
    kind = kind_of(r['path'], r['filetype'], r['source'])
    cur = con.execute('INSERT INTO binaries(source,path,kind,size,uuid,minos,sdk,filetype,signed,nimports,nexports) VALUES (?,?,?,?,?,?,?,?,?,?,?)',
                      (r['source'], r['path'], kind, r['size'], r['uuid'], r['minos'], r['sdk'], r['filetype'],
                       r['signed'], len(r['imports']), len(r['exports'])))
    bid = cur.lastrowid
    con.executemany('INSERT INTO libs VALUES (?,?,?)', [(bid, l, w) for l, w in r['libs']])
    con.executemany('INSERT INTO imports VALUES (?,?,?)', [(bid, itn.get(n), l) for n, l in r['imports']])
    con.executemany('INSERT INTO exports VALUES (?,?)', [(bid, itn.get(n)) for n in r['exports']])
    con.executemany('INSERT INTO objc_classes VALUES (?,?)', [(bid, itn.get(n)) for n in r['classes']])
    con.executemany('INSERT INTO objc_sels VALUES (?,?)', [(bid, itn.get(n)) for n in r['sels']])
    con.executemany('INSERT INTO ents VALUES (?,?,?)', [(bid,) + e for e in r['ents']])
    rows = [(bid, c, s) for c, s in r['cats']]
    if r['uses_iokit']:
        for s in r['idents']:
            if kc_universe is not None and s in kc_universe:
                rows.append((bid, 'iokit-class', s))
            elif s.startswith(('IO', 'AGX', 'AMC', 'AppleH', 'AppleA')) and any(ch.islower() for ch in s) and sum(1 for ch in s if ch.isupper()) >= 2:
                rows.append((bid, 'iokit-name?', s))
    for s in r.get('allstrs', []):
        rows.append((bid, 'str', s))
    for s in r.get('bootargs', []):
        rows.append((bid, 'bootarg?', s))
    con.executemany('INSERT INTO strs VALUES (?,?,?)', rows)


def kc_class_universe(con):
    """IOKit class-name universe: personality classes/providers/user clients/name-matches, kernel C++ classes,
    and vendor-prefixed CamelCase strings of the kexts (class names are registered as strings by OSMetaClass)."""
    u = set()
    for row in con.execute('SELECT ioclass, provider, userclient, namematch FROM personalities'):
        for x in row[:3]:
            if x:
                u.add(x)
        nmv = row[3]
        if nmv:
            try:
                lst = json.loads(nmv) if nmv.startswith('[') else [nmv]
            except Exception:
                lst = [nmv]
            for x in lst:
                if isinstance(x, str) and x:
                    u.add(x)
    try:
        for c in json.load(open(R + '/reports_cpp.json')):
            u.add(c['Name'])
    except Exception:
        pass
    for (s,) in con.execute("SELECT s FROM strs WHERE cat='str'"):
        if re.match(r'^(IO|Apple|AGX|AMC|AOP|AUC|BCM|H1[0-9]|AP|AV|ASP)[A-Za-z0-9_]{3,60}$', s) and sum(1 for ch in s if ch.isupper()) >= 2 and any(ch.islower() for ch in s):
            u.add(s)
    return u


def drop_source(con, source):
    ids = [r[0] for r in con.execute('SELECT id FROM binaries WHERE source=?', (source,))]
    for t in ('libs', 'imports', 'exports', 'objc_classes', 'objc_sels', 'ents', 'strs'):
        con.execute('DELETE FROM %s WHERE bin IN (SELECT id FROM binaries WHERE source=?)' % t, (source,))
    con.execute('DELETE FROM binaries WHERE source=?', (source,))


def build_macho(con, source, items, kcu=None, nproc=6):
    drop_source(con, source)
    itn = Interner(con)
    t0 = time.time()
    n = 0
    with Pool(nproc, maxtasksperchild=200) as p:
        for r in p.imap_unordered(analyze, items, chunksize=8):
            insert_result(con, itn, r, kcu)
            n += 1
            if n % 500 == 0:
                con.commit()
                print(source, n, '/', len(items), '%.0fs' % (time.time() - t0), flush=True)
    con.commit()
    print(source, 'done', n, '%.0fs' % (time.time() - t0))


def fs_items():
    items = []
    for dp, dn, fn in os.walk(FSROOT):
        # skip the huge non-binary trees quickly
        for f in fn:
            p = os.path.join(dp, f)
            try:
                if os.path.islink(p):
                    continue
                st = os.stat(p)
                if st.st_size < 4096:
                    continue
                with open(p, 'rb') as fh:
                    h = fh.read(4)
            except OSError:
                continue
            if h in (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe'):
                items.append((p, 'fs', p[len(FSROOT):]))
    return items


def dsc_items():
    items = []
    for dp, dn, fn in os.walk(DSCDIR):
        for f in fn:
            p = os.path.join(dp, f)
            items.append((p, 'dsc', p[len(DSCDIR):]))
    return items


def do_kext(con):
    meta = json.load(open(KEXTDIR + '/kexts.json'))
    drop_source(con, 'kext')
    for t in ('kexts', 'kext_libs', 'personalities'):
        con.execute('DELETE FROM %s' % t)
    items = []
    for bid, m in meta.items():
        p = os.path.join(KEXTDIR, bid.replace('/', '_') + '.kext')
        has = os.path.exists(p)
        con.execute('INSERT OR REPLACE INTO kexts VALUES (?,?,?,?,?,?,?)',
                    (bid, m.get('CFBundleName'), m.get('CFBundleVersion'), hex(m.get('_PrelinkExecutableLoadAddr') or 0),
                     m.get('_PrelinkExecutableSize'), p if has else None, 1 if has else 0))
        for lib, ver in (m.get('OSBundleLibraries') or {}).items():
            con.execute('INSERT INTO kext_libs VALUES (?,?,?)', (bid, lib, str(ver)))
        for pn, pd in (m.get('IOKitPersonalities') or {}).items():
            if not isinstance(pd, dict):
                continue
            other = {k: v for k, v in pd.items() if k not in ('IOClass', 'IOProviderClass', 'IONameMatch', 'CFBundleIdentifier', 'battery-data')}
            nm = pd.get('IONameMatch')
            con.execute('INSERT INTO personalities(bundle_id,pname,ioclass,provider,namematch,userclient,other) VALUES (?,?,?,?,?,?,?)',
                        (bid, pn, pd.get('IOClass'), pd.get('IOProviderClass'),
                         json.dumps(nm) if not isinstance(nm, str) else nm, pd.get('IOUserClientClass'),
                         json.dumps(other, default=lambda o: o.hex() if isinstance(o, str) else str(o))[:4000]))
        if has:
            items.append((p, 'kext', bid))
    con.commit()
    build_macho(con, 'kext', items)
    # kernel itself: names only
    import lief
    kp = [os.path.join(dp, f) for dp, _, fn in os.walk(R + '/kernel') for f in fn if f.startswith('kernelcache')][0]
    k = lief.MachO.parse(kp).at(0)
    itn = Interner(con)
    cur = con.execute("INSERT INTO binaries(source,path,kind,size,filetype,signed,nimports,nexports) VALUES ('kernel','kernelcache','kernel',?,?,0,0,?)",
                      (os.path.getsize(kp), 'EXECUTE', len(list(k.symbols))))
    bid = cur.lastrowid
    con.executemany('INSERT INTO exports VALUES (?,?)', [(bid, itn.get(s.name)) for s in k.symbols if s.name])
    data = open(kp, 'rb').read()
    # kernel strings: all printable cstrings of the TEXT/PRELINK_TEXT segments
    rows = []
    for seg in k.segments:
        if seg.name in ('__TEXT', '__PRELINK_TEXT', '__KLDDATA', '__DATA_CONST', '__PLK_DATA_CONST'):
            for s in cstrings(bytes(seg.content)):
                if 3 <= len(s) <= 120 and s.isprintable():
                    rows.append((bid, 'str', s))
    con.executemany('INSERT INTO strs VALUES (?,?,?)', rows)
    con.commit()
    print('kernel strings', len(rows))


def load_plist(p):
    try:
        with open(p, 'rb') as f:
            return plistlib.load(f)
    except Exception:
        return None


def do_plist(con):
    con.execute('DELETE FROM launchd')
    con.execute('DELETE FROM mach_services')
    con.execute('DELETE FROM xpcservices')
    n = 0
    for base, kind in (('/System/Library/LaunchDaemons', 'daemon'), ('/System/Library/LaunchAgents', 'agent'),
                       ('/Library/LaunchDaemons', 'daemon'), ('/Library/LaunchAgents', 'agent'),
                       ('/System/Library/NanoLaunchDaemons', 'daemon'), ('/System/Library/NanoLaunchAgents', 'agent'),
                       ('/System/Library/xpc/launchd.plist', 'launchd')):
        full = FSROOT + base
        files = []
        if os.path.isfile(full):
            files = [full]
        elif os.path.isdir(full):
            files = [os.path.join(full, f) for f in sorted(os.listdir(full)) if f.endswith('.plist')]
        for p in files:
            d = load_plist(p)
            if not isinstance(d, dict):
                continue
            prog = d.get('Program') or (d.get('ProgramArguments') or [None])[0]
            cur = con.execute('INSERT INTO launchd(path,kind,label,program,args,runatload,keepalive,username,events,raw) VALUES (?,?,?,?,?,?,?,?,?,?)',
                              (p[len(FSROOT):], kind, d.get('Label'), prog, json.dumps(d.get('ProgramArguments')),
                               1 if d.get('RunAtLoad') else 0, json.dumps(d.get('KeepAlive'), default=str),
                               d.get('UserName'), json.dumps(d.get('LaunchEvents'), default=str),
                               json.dumps({k: v for k, v in d.items() if k in ('EnvironmentVariables', 'POSIXSpawnType', 'ThrottleInterval', 'EnablePressuredExit', 'ProcessType', 'LimitLoadToHardware', 'LimitLoadFromHardware', 'RequireSuccess', 'JetsamProperties', 'UserName', 'GroupName')}, default=str)))
            lid = cur.lastrowid
            n += 1
            ms = d.get('MachServices') or {}
            for name in ms:
                con.execute('INSERT INTO mach_services VALUES (?,?,?)', (lid, name, d.get('Label')))
    print('launchd plists', n)
    # XPC services and app extensions: Info.plist in *.xpc
    cnt = 0
    for dp, dn, fn in os.walk(FSROOT + '/System'):
        # prune: only descend into dirs that may contain .xpc
        for d in list(dn):
            if d.endswith('.xpc') or d.endswith('.appex'):
                ip = os.path.join(dp, d, 'Info.plist')
                if not os.path.exists(ip):
                    ip = os.path.join(dp, d, 'Contents', 'Info.plist')
                pl = load_plist(ip)
                if isinstance(pl, dict):
                    con.execute('INSERT INTO xpcservices VALUES (?,?,?,?)',
                                (os.path.join(dp, d)[len(FSROOT):], pl.get('CFBundleIdentifier'),
                                 pl.get('CFBundleExecutable'),
                                 json.dumps({k: pl.get(k) for k in ('XPCService', 'NSExtension', 'LSBackgroundOnly') if k in pl}, default=str)[:2000]))
                    cnt += 1
    print('xpc/appex bundles', cnt)
    # mark daemons
    con.execute("""UPDATE binaries SET kind='daemon' WHERE source='fs' AND kind='executable' AND path IN (SELECT program FROM launchd WHERE kind IN ('daemon','agent'))""")
    con.commit()


def final(con):
    print('indexing...')
    for sql in ('CREATE INDEX IF NOT EXISTS i_bin_path ON binaries(path)',
                'CREATE INDEX IF NOT EXISTS i_imp_name ON imports(name)',
                'CREATE INDEX IF NOT EXISTS i_imp_bin ON imports(bin)',
                'CREATE INDEX IF NOT EXISTS i_exp_name ON exports(name)',
                'CREATE INDEX IF NOT EXISTS i_exp_bin ON exports(bin)',
                'CREATE INDEX IF NOT EXISTS i_cls_name ON objc_classes(name)',
                'CREATE INDEX IF NOT EXISTS i_sel_name ON objc_sels(name)',
                'CREATE INDEX IF NOT EXISTS i_sel_bin ON objc_sels(bin)',
                'CREATE INDEX IF NOT EXISTS i_ents_key ON ents(key)',
                'CREATE INDEX IF NOT EXISTS i_ents_bin ON ents(bin)',
                'CREATE INDEX IF NOT EXISTS i_strs_s ON strs(s)',
                'CREATE INDEX IF NOT EXISTS i_strs_cat ON strs(cat)',
                'CREATE INDEX IF NOT EXISTS i_libs_lib ON libs(lib)',
                'CREATE INDEX IF NOT EXISTS i_libs_bin ON libs(bin)',
                'CREATE INDEX IF NOT EXISTS i_pers_class ON personalities(ioclass)',
                'CREATE INDEX IF NOT EXISTS i_ms_name ON mach_services(name)'):
        con.execute(sql)
    con.commit()
    con.execute('ANALYZE')
    con.commit()


def main():
    con = sqlite3.connect(DB)
    con.executescript(SCHEMA)
    con.execute('PRAGMA journal_mode=WAL')
    con.execute('PRAGMA synchronous=OFF')
    for src in sys.argv[1:]:
        t = time.time()
        if src == 'kext':
            do_kext(con)
        elif src == 'plist':
            do_plist(con)
        elif src == 'final':
            final(con)
        elif src in ('fs', 'dsc'):
            kcu = kc_class_universe(con)
            print('class universe', len(kcu))
            items = fs_items() if src == 'fs' else dsc_items()
            print(src, 'candidates', len(items), flush=True)
            build_macho(con, src, items, kcu)
        print('==', src, '%.0fs' % (time.time() - t), flush=True)


if __name__ == "__main__":
    main()
