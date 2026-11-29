#!/bin/bash
# Sequential priority decompilation (one Ghidra job at a time). Logs: /root/work/re/logs/decomp-batch.log
# usage: decomp_batch.sh [LIST_FILE]   (default list below; one binary per line, optional 2nd column = max seconds)
R=/root/work/re
D="$(dirname "$(readlink -f "$0")")"
LIST=${1:-$D/decomp_priority.txt}
while read -r bin secs; do
  case "$bin" in ''|\#*) continue;; esac
  secs=${secs:-1500}
  avail=$(awk '/MemAvailable/{print int($2/1024)}' /proc/meminfo)
  if [ "$avail" -lt 7000 ]; then echo "$(date +%T) LOW MEMORY ($avail MiB available), stopping before $bin"; exit 9; fi
  echo "$(date +%T) START $bin ($secs s)"
  t0=$(date +%s)
  bash $D/decomp.sh --all $secs "$bin" 2>&1 | tail -3
  echo "$(date +%T) END $bin after $(( $(date +%s) - t0 )) s"
done < "$LIST"
