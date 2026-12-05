#!/bin/bash
# Prepare (not flash) a phone root from the emulator's migrated disk: all of Apple's launch daemons restored and Apple's data migration
# already completed (tools/s8-qemu/emu-root.py + emu-migrate.sh). The emulator disk must descend from the phone's current state; the
# caller checks that with the chunk hashes. Writes the changed chunks AND the phone's current content of the same chunks (rollback).
#   root-from-emu.sh EMU_DISK PHONE_BASE_IMG PULL_DIR VOLD VNEW BACKUP_DIR        (WSL, root)
set -e
DISK=$1; BASE=$2; PULL=$3; VOLD=$4; V=$5; BK=$6
[ -n "$BK" ] || { sed -n 2,5p "$0"; exit 1; }
WIN=/mnt/c/github/ios-s8
CUR=/root/work/ios16-phone-$VOLD.img
OUT=/root/work/ios16-phone-$V.img
MP=/mnt/emu-root-rw
for f in "$DISK" "$BASE" "$PULL/changed-$VOLD.txt" "$PULL/chunksha-$VOLD.txt"; do
	[ -f "$f" ] || { echo "missing $f"; exit 1; }
done
bash /root/load-hfsplus.sh >/dev/null 2>&1 || true
mkdir -p $MP "$BK"

# 1. the phone as it is now: last flashed image plus what the phone wrote since
cp --sparse=always "$BASE" "$CUR"
for i in $(tr -d '\r' < "$PULL/changed-$VOLD.txt"); do
	dd if="$PULL/chunk-$i.bin" of="$CUR" bs=33554432 seek="$i" conv=notrunc status=none
done
python3 /root/work/upstream/tools/dreamlte/chunk-manifest.py "$CUR" /root/work/ios16-root-$VOLD-current.json >/dev/null
n=$(python3 $WIN/tools/diff-phone.py /root/work/ios16-root-$VOLD-current.json "$PULL/chunksha-$VOLD.txt" "$BK/verify-$VOLD.txt" >/dev/null; grep -c . "$BK/verify-$VOLD.txt" || true)
[ "$n" = 0 ] || { echo "assembled current image differs from the phone in $n chunks"; exit 1; }
echo "current phone state assembled and matches the phone's hashes"

# 2. the root partition out of the emulator disk (GPT: first block 256 of 4096 bytes)
size=$(stat -c%s "$BASE")
rm -f "$OUT"
dd if="$DISK" of="$OUT" bs=1M skip=1 count=$(( size / 1048576 )) conv=sparse status=none
truncate -s $size "$OUT"
fsck.hfsplus -f -y "$OUT" 2>&1 | tr -d '\000' | tail -2
mount -t hfsplus -o loop,force,rw "$OUT" $MP
grep -q " $MP .*[ ,(]rw[ ,)]" /proc/mounts || { umount $MP; echo "STILL READ-ONLY after repair"; exit 1; }
G=$MP/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches
# the capability cache was computed on the emulated machine (its addresses, its hardware): the phone computes its own
rm -f $G/com.apple.MobileGestalt.plist
find $MP/private/var -name '*.ips' -delete 2>/dev/null || true
[ ! -e $MP/private/var/datamigrator/migrate ] || { echo "migration marker still present: migration did not finish"; umount $MP; exit 1; }
[ -f $MP/usr/local/lib/libs8gl.dylib ] || { echo "libs8gl.dylib missing"; umount $MP; exit 1; }
python3 -I - $MP <<'EOF'
import plistlib, sys
r = sys.argv[1]
jobs = plistlib.load(open(r + "/System/Library/xpc/launchd.plist", "rb"))["LaunchDaemons"]
print("launch cache jobs: %d (assistantd %s, assetsd %s, CommCenter %s)" % (len(jobs), *["/System/Library/LaunchDaemons/com.apple.%s.plist" % n in jobs
      for n in ("assistantd", "assetsd", "CommCenter")]))
m = plistlib.load(open(r + "/private/var/mobile/Library/Preferences/com.apple.migration.plist", "rb"))
print("migration record: LastSystemVersion %s" % m.get("LastSystemVersion"))
EOF
echo "apps installed by migration: $(ls $MP/private/var/containers/Bundle/Application 2>/dev/null | wc -l) containers"
sync; umount $MP
fsck.hfsplus -f -y "$OUT" 2>&1 | tr -d '\000' | tail -1

# 3. what has to be written, and what is there now (for going back)
python3 /root/work/upstream/tools/dreamlte/chunk-manifest.py "$OUT" /root/work/ios16-root-$V.json >/dev/null
python3 $WIN/tools/diff-phone.py /root/work/ios16-root-$V.json "$PULL/chunksha-$VOLD.txt" "$BK/ios16-root-$V.changed.txt" >/dev/null
cp /root/work/ios16-root-$V.json $WIN/images/ios16-root-$V.json
cp /root/work/ios16-root-$VOLD-current.json $WIN/images/ios16-root-$VOLD-current.json
rm -rf "$BK/chunks-$V" "$BK/rollback-$VOLD"; mkdir -p "$BK/chunks-$V" "$BK/rollback-$VOLD"
for i in $(tr -d '\r' < "$BK/ios16-root-$V.changed.txt"); do
	dd if="$OUT" of="$BK/chunks-$V/chunk-$i.bin" bs=33554432 skip="$i" count=1 status=none
	dd if="$CUR" of="$BK/rollback-$VOLD/chunk-$i.bin" bs=33554432 skip="$i" count=1 status=none
done
cp "$BK/ios16-root-$V.changed.txt" "$BK/rollback-$VOLD/indexes.txt"
sync; echo 3 > /proc/sys/vm/drop_caches
echo "chunks to write: $(grep -c . "$BK/ios16-root-$V.changed.txt") of 512; rollback copies in $BK/rollback-$VOLD"
