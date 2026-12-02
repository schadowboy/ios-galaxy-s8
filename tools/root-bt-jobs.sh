#!/bin/bash
# Put Apple's own Bluetooth jobs back into launchd's cache of the PHONE'S CURRENT root (user approval 2026-12-03). The bring-up had left them out
# of the cache; the job plists themselves are untouched on the root. Same safe cycle as gl-install3.sh: base image + chunks pulled from the phone,
# repair, edit, repair, manifest, list of the chunks that differ from the phone.
# usage: root-bt-jobs.sh <base-img> <out-img> <pulled-dir> <vnew> [remove]
set -e
BASE=$1; OUT=$2; PULL=$3; V=$4; MODE=${5:-add}
MP=/mnt/bt-rw
WIN=/mnt/c/github/ios-s8
for f in "$BASE" "$PULL/changed-$V.txt" "$PULL/chunksha-$V.txt"; do
  [ -f "$f" ] || { echo "missing $f"; exit 1; }
done
/root/load-hfsplus.sh >/dev/null 2>&1
cp --sparse=always "$BASE" "$OUT"
for i in $(tr -d '\r' < "$PULL/changed-$V.txt"); do
  dd if="$PULL/chunk-$i.bin" of="$OUT" bs=33554432 seek="$i" conv=notrunc status=none
done
echo "assembled the phone's current root: $(wc -l < "$PULL/changed-$V.txt") chunks applied"
mkdir -p $MP
mountpoint -q $MP && umount $MP
fsck.hfsplus -f -y "$OUT" 2>&1 | tr -d '\000' | tail -2 || true
mount -t hfsplus -o loop,force,rw "$OUT" $MP
grep -q " $MP .*[ ,(]rw[ ,)]" /proc/mounts || { echo "STILL READ-ONLY after repair"; exit 1; }
cp $MP/System/Library/xpc/launchd.plist $WIN/images/launchd-before-$V.plist
python3 -I - "$MP" "$MODE" <<'EOF'
import os, plistlib, sys
root, mode = sys.argv[1], sys.argv[2]
names = ['com.apple.bluetoothd', 'com.apple.BlueTool', 'com.apple.BTServer.le', 'com.apple.BTServer.avrcp', 'com.apple.BTServer.map',
         'com.apple.BTServer.pbap', 'com.apple.bluetoothuserd', 'com.apple.bluetoothuiservice']
cp = os.path.join(root, 'System/Library/xpc/launchd.plist')
st = os.stat(cp)
cache = plistlib.load(open(cp, 'rb'))
jobs = cache['LaunchDaemons']
before = len(jobs)
for n in names:
    rel = '/System/Library/LaunchDaemons/%s.plist' % n
    if mode == 'remove':
        jobs.pop(rel, None)
        continue
    job = plistlib.load(open(root + rel, 'rb'))
    # as for every job in this port's cache: a crashing daemon must not panic the system
    if '_PanicOnCrash' in job:
        job['_PanicOnCrasX'] = job.pop('_PanicOnCrash')
    jobs[rel] = job
with open(cp, 'wb') as f:
    plistlib.dump(cache, f, fmt=plistlib.FMT_BINARY)
os.chown(cp, st.st_uid, st.st_gid)
os.chmod(cp, st.st_mode & 0o7777)
check = plistlib.load(open(cp, 'rb'))['LaunchDaemons']
print('launch cache jobs: %d -> %d' % (before, len(check)))
print('bluetooth entries now:', sorted(k.rsplit('/', 1)[1] for k in check if 'blue' in k.lower() or 'btserver' in k.lower()))
EOF
sync
umount $MP
fsck.hfsplus -f -y "$OUT" 2>&1 | tr -d '\000' | tail -2 || true
python3 /root/work/upstream/tools/dreamlte/chunk-manifest.py "$OUT" /root/work/ios16-root-$V.json
python3 $WIN/tools/diff-phone.py /root/work/ios16-root-$V.json "$PULL/chunksha-$V.txt" $WIN/images/ios16-root-$V.changed.txt
cp /root/work/ios16-root-$V.json $WIN/images/ios16-root-$V.json
