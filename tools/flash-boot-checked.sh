#!/bin/bash
# flash-boot-checked.sh <image name without .img>: flash images/<name>.img to BOOT only when the file exists, is not empty and is not the
# image of a failed build; then reboot is up to the caller (and only after "FLASH VERIFIED"). Wraps /c/github/ios-s8/tools/flash-boot.sh.
# Why: 2026-11-28 a failed kernel build led to a flash attempt with no image (nothing was written: dd could not read its input, BOOT kept the
# previous image) and a reboot of the phone anyway.
N=${1:?image name}
IMG="/c/github/ios-s8/images/$N.img"
if [ ! -s "$IMG" ]; then
  echo "FLASH REFUSED: $IMG is missing or empty"
  exit 1
fi
# The ramdisk of the boot image (our kernel payload, XNU's device tree is at its END) is loaded at 0x11000000; what the bootloader loads at
# 0x12000000 overwrites everything past 16 MiB. gl29 (2026-11-29) had 0x1002440 bytes: "Device tree pointer outside of device tree region"
# at arm_init, a panic before any of our reset-to-recovery code, so the phone does not come back by itself. Refuse anything near the limit.
RD=$(od -An -tu4 -j16 -N4 "$IMG" | tr -d ' ')
if [ -z "$RD" ] || [ "$RD" -gt 16773120 ]; then
  echo "FLASH REFUSED: the ramdisk (kernel payload) of $IMG is ${RD:-unreadable} bytes; it must stay below 16773120 (hard limit 16777216)"
  exit 1
fi
echo "ramdisk (kernel payload) $RD bytes, limit 16777216: ok"
OUT=$(bash /c/github/ios-s8/tools/flash-boot.sh "$N" 2>&1)
echo "$OUT" | tail -3
case "$OUT" in
  *"FLASH VERIFIED"*) exit 0 ;;
  *) echo "FLASH NOT VERIFIED: do not reboot into this"; exit 2 ;;
esac
