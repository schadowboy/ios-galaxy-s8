#!/bin/bash
# Put Apple's own jobs back into launchd's cache of the PHONE'S CURRENT root (the job plists themselves are untouched on the root). First use:
# com.apple.assistantd, without which the keyboard's dictation check loops forever and the app showing a keyboard stops reacting (2026-12-05).
# Same safe cycle as root-mg-cache.sh: base image + chunks pulled from the phone, repair, edit, repair, manifest, chunks that differ.
# usage: root-add-jobs.sh <base-img> <out-img> <pulled-dir> <vnew> <backup-dir> <job label>...
set -e
BASE=$1; OUT=$2; PULL=$3; V=$4; BK=$5; shift 5
[ $# -gt 0 ] || { echo "no job labels"; exit 1; }
MP=/mnt/jobs-rw
WIN=/mnt/c/github/ios-s8
for f in "$BASE" "$PULL/changed-$V.txt" "$PULL/chunksha-$V.txt"; do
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
python3 -I - "$MP" "$@" <<'EOF'
import os, plistlib, sys
root, names = sys.argv[1], sys.argv[2:]
cp = os.path.join(root, 'System/Library/xpc/launchd.plist')
st = os.stat(cp)
cache = plistlib.load(open(cp, 'rb'))
jobs = cache['LaunchDaemons']
before = len(jobs)
for n in names:
    rel = '/System/Library/LaunchDaemons/%s.plist' % n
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
assert all('/System/Library/LaunchDaemons/%s.plist' % n in check for n in names)
print('launch cache jobs: %d -> %d (added: %s)' % (before, len(check), ' '.join(names)))
EOF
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
