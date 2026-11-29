#!/bin/bash
# decomp_stats.sh: table of what has been decompiled in full (STATUS.txt per binary) + totals
cd /root/work/re/decomp || exit 1
printf '%-90s %8s %8s %6s %s\n' binary functions decomp failed truncated
tf=0; td=0; n=0
for d in */; do
  d=${d%/}
  [ -f "$d/STATUS.txt" ] || continue
  eval "$(sed 's/ /; /g; s/=/="/g; s/; /"; /g; s/$/"/' "$d/STATUS.txt" | sed 's/^/S_/; s/; /; S_/g')"
  printf '%-90s %8s %8s %6s %s\n' "$d" "$S_functions" "$S_decompiled" "$S_failed" "$S_truncated"
  tf=$((tf+S_functions)); td=$((td+S_decompiled)); n=$((n+1))
done
echo "binaries=$n functions=$tf decompiled=$td"
du -sh /root/work/re/decomp /root/work/re/ghidra/proj /root/work/re/bins
