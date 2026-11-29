#!/bin/bash
# ents_of.sh PATH-SUFFIX... : entitlement keys of the given binaries (quick view)
cd /root/work/re
for b in "$@"; do
  echo "== $b"
  sqlite3 index.sqlite "select distinct e.key from ents e join binaries x on x.id=e.bin where x.path like '%$b' order by 1" | grep -v -E 'application-identifier|team-identifier|^keychain-access|security.exception' | tr '\n' ' ' | cut -c1-1800
  echo
done
