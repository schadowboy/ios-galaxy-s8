#!/bin/bash
# waitfor.sh PROCNAME [MAXSEC]: block until no process with that name runs (or timeout); prints progress
n=${2:-540}
t=0
while pgrep -x "$1" >/dev/null && [ $t -lt $n ]; do sleep 10; t=$((t+10)); done
pgrep -x "$1" >/dev/null && echo "still running" || echo "finished"
find /root/work/re/dsc-dylibs -type f | wc -l
