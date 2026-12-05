#!/bin/bash
# Emulator disk only (never the phone): copy a root image and set Apple's "run data migration" marker, then wrap it in the UFS GPT.
#   emu-migrate.sh ROOT_IN ROOT_OUT DISK_OUT        (WSL, root)
# tools/sweet-root-tweaks.py marks migration as already done, so first-boot setup never ran: no photo library, and most built-in apps
# (the staged ones) never installed. /private/var/datamigrator/migrate makes datamigrator run its plugins once. In QEMU on 4 cores this
# takes about 38 minutes of guest time before PosterBoard starts; save a snapshot afterwards (instance.sh NAME save NAME).
set -e
[ $# -eq 3 ] || { sed -n 2,6p "$0"; exit 1; }
HERE="$(cd "$(dirname "$0")" && pwd)"
IN=$1; OUT=$2; DISK=$3
M=$(mktemp -d)
bash /root/load-hfsplus.sh >/dev/null 2>&1 || true
cp --sparse=always "$IN" "$OUT"
mount -t hfsplus -o loop,force,rw "$OUT" "$M"
grep -q " $M .*[ ,(]rw[ ,)]" /proc/mounts || { umount "$M"; echo "mounted read-only"; exit 1; }
mkdir -p "$M/private/var/datamigrator"
touch "$M/private/var/datamigrator/migrate"
chown -R 501:501 "$M/private/var/datamigrator"
sync; umount "$M"; rmdir "$M"
fsck.hfsplus -f -y "$OUT" 2>&1 | tr -d '\000' | tail -1
rm -f "$DISK"
python3 -I "$HERE/docs/helpers/make_gpt.py" "$OUT" "$DISK" | tail -1
