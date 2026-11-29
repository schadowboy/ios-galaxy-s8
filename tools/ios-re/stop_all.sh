#!/bin/bash
# stop_all.sh: stop the decompile batch cleanly (let a running Ghidra job finish up to 150 s), unmount /mnt/ios
pkill -f decomp_batch.sh
for i in $(seq 1 15); do pgrep -f GhidraClassLoader >/dev/null || break; sleep 10; done
if pgrep -f GhidraClassLoader >/dev/null; then pkill -TERM -f GhidraClassLoader; sleep 10; echo "ghidra job stopped (unfinished)"; fi
pkill -f waitbatch.sh; pkill -f waitfor.sh
cat /root/work/re/decomp/usr_libexec_locationd/STATUS.txt 2>/dev/null
tail -3 /root/work/re/logs/decomp-batch.log
rm -f /root/work/re/ghidra/proj/*.lock* /root/work/re/ghidra/proj/re.rep/*.lock 2>/dev/null
sync
umount /mnt/ios && echo unmounted
losetup -a
mount | grep -c ios16
