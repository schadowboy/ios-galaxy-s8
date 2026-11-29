#!/bin/bash
# finish.sh: detach loop device, drop the unfinished locationd import, print sizes/stats
losetup -d /dev/loop0 2>&1; losetup -a
rm -rf /root/work/re/decomp/usr_libexec_locationd /root/work/re/ghidra/done/usr_libexec_locationd
pgrep -af 'ghidra|decomp|waitbatch' | grep -v pgrep | head
bash /root/work/re/tools/decomp_stats.sh | tail -8
sqlite3 /root/work/re/index.sqlite 'pragma integrity_check; select count(*) from binaries;'
du -sh /root/work/re/* | sort -h | tail -12
df -h /root | tail -1
ls /root/work/re/ghidra/proj
