#!/bin/bash
# Install the helper daemon s8gpud into the PHONE'S CURRENT root, the safe way (see root-add-jobs.sh, which this follows step by step):
# base image + the chunks pulled from the phone, repair, install, repair, manifest, chunks that differ from the phone.
#   /usr/local/bin/s8gpud, /System/Library/LaunchDaemons/com.s8.gpud.plist (RunAtLoad, one run, IDLE_SECONDS argument) and its entry in
#   launchd's cache /System/Library/xpc/launchd.plist (the cache is what launchd reads in this port).
# usage: root-add-gpud.sh <base-img> <out-img> <pulled-dir> <vnew> <backup-dir> <s8gpud binary> [idle seconds, default 20]
set -e
BASE=$1; OUT=$2; PULL=$3; V=$4; BK=$5; BIN=$6; IDLE=${7:-20}
MP=/mnt/gpud-rw
WIN=/mnt/c/github/ios-s8
for f in "$BASE" "$BIN" "$PULL/changed-$V.txt" "$PULL/chunksha-$V.txt"; do
  [ -f "$f" ] || { echo "missing $f"; exit 1; }
done
/root/load-hfsplus.sh >/dev/null 2>&1 || true
cp --sparse=always "$BASE" "$OUT"
for i in $(tr -d '\r' < "$PULL/changed-$V.txt"); do
  dd if="$PULL/chunk-$i.bin" of="$OUT" bs=33554432 seek="$i" conv=notrunc status=none
done
echo "assembled the phone's current root: $(wc -l < "$PULL/changed-$V.txt") chunks applied"
mkdir -p $MP "$BK"
mountpoint -q $MP && umount $MP
fsck.hfsplus -f -y "$OUT" 2>&1 | tr -d '\000' | tail -2 || true
mount -t hfsplus -o loop,force,rw "$OUT" $MP
grep -q " $MP .*[ ,(]rw[ ,)]" /proc/mounts || { echo "STILL READ-ONLY after repair"; exit 1; }
cp $MP/System/Library/xpc/launchd.plist "$BK/launchd-before-$V.plist"
install -o 0 -g 0 -m 755 "$BIN" $MP/usr/local/bin/s8gpud
python3 -I - "$MP" "$IDLE" <<'EOF'
import os, plistlib, sys
root, idle = sys.argv[1], sys.argv[2]
rel = '/System/Library/LaunchDaemons/com.s8.gpud.plist'
job = {
    'Label': 'com.s8.gpud',
    'ProgramArguments': ['/usr/local/bin/s8gpud', idle],
    'RunAtLoad': True,
    'KeepAlive': False,
    'UserName': 'root',
    'ProcessType': 'Interactive',               # not throttled as a background job (bd27)
    'StandardOutPath': '/var/mobile/s8gpud.out',
    'StandardErrorPath': '/var/mobile/s8gpud.out',
}
with open(root + rel, 'wb') as f:
    plistlib.dump(job, f, fmt=plistlib.FMT_XML)
os.chown(root + rel, 0, 0)
os.chmod(root + rel, 0o644)
cp = os.path.join(root, 'System/Library/xpc/launchd.plist')
st = os.stat(cp)
cache = plistlib.load(open(cp, 'rb'))
jobs = cache['LaunchDaemons']
before = len(jobs)
jobs[rel] = job
with open(cp, 'wb') as f:
    plistlib.dump(cache, f, fmt=plistlib.FMT_BINARY)
os.chown(cp, st.st_uid, st.st_gid)
os.chmod(cp, st.st_mode & 0o7777)
check = plistlib.load(open(cp, 'rb'))['LaunchDaemons']
assert rel in check
print('launch cache jobs: %d -> %d (added com.s8.gpud)' % (before, len(check)))
EOF
ls -la $MP/usr/local/bin/s8gpud $MP/System/Library/LaunchDaemons/com.s8.gpud.plist
sync
umount $MP
fsck.hfsplus -f -y "$OUT" 2>&1 | tr -d '\000' | tail -2 || true
python3 /root/work/upstream/tools/dreamlte/chunk-manifest.py "$OUT" /root/work/ios16-root-$V.json
python3 $WIN/tools/diff-phone.py /root/work/ios16-root-$V.json "$PULL/chunksha-$V.txt" "$BK/ios16-root-$V.changed.txt"
cp /root/work/ios16-root-$V.json $WIN/images/ios16-root-$V.json
rm -rf "$BK/chunks-$V"
mkdir -p "$BK/chunks-$V"
for i in $(tr -d '\r' < "$BK/ios16-root-$V.changed.txt"); do
  dd if="$OUT" of="$BK/chunks-$V/chunk-$i.bin" bs=33554432 skip="$i" count=1 status=none
done
echo "chunks to write to the phone: $(grep -c . "$BK/ios16-root-$V.changed.txt") ($(tr '\r\n' ' ,' < "$BK/ios16-root-$V.changed.txt"))"
sha256sum "$BIN"
