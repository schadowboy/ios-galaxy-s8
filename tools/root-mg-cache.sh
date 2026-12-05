#!/bin/bash
# Remove iOS's saved device-capability answers (the MobileGestalt cache) from the PHONE'S CURRENT root, so iOS computes them again. The saved
# copy said "no Bluetooth", made on a boot before the kernel gave the device a Bluetooth address (2026-12-03). The removed file is backed up.
# Same safe cycle as root-bt-jobs.sh: base image + chunks pulled from the phone, repair, edit, repair, manifest, list of differing chunks.
# usage: root-mg-cache.sh <base-img> <out-img> <pulled-dir> <vnew> <backup-dir>
set -e
BASE=$1; OUT=$2; PULL=$3; V=$4; BK=$5
MP=/mnt/mg-rw
WIN=/mnt/c/github/ios-s8
CACHE=private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist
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
if [ -f "$MP/$CACHE" ]; then
  cp -p "$MP/$CACHE" "$BK/mobilegestalt-before-$V.plist"
  cp "$MP/$CACHE" /tmp/mg-live.plist
  rm "$MP/$CACHE"
  echo "cache removed, backup in $BK/mobilegestalt-before-$V.plist"
else
  echo "no cache file on the phone's root"
fi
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
echo "chunks to write to the phone: $(grep -c . "$BK/ios16-root-$V.changed.txt")"
