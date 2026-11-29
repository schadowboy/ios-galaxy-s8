#!/bin/bash
# waitbatch.sh [MAXSEC]: block until decomp_batch.sh has exited (or MAXSEC passed); prints the last log lines
n=${1:-540}
t=0
while pgrep -f decomp_batch.sh >/dev/null && [ $t -lt $n ]; do sleep 10; t=$((t+10)); done
pgrep -f decomp_batch.sh >/dev/null && echo "batch still running" || echo "batch finished"
grep -E 'START|END|LOW' /root/work/re/logs/decomp-batch.log | tail -3
grep -c END /root/work/re/logs/decomp-batch.log
