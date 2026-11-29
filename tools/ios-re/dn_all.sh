#!/bin/bash
# dn_all.sh : IOKit strings of the main hardware daemons (used while writing the hardware map)
cd /root/work/re
for b in /usr/libexec/backboardd /usr/libexec/thermalmonitord /powerd.bundle/powerd /usr/sbin/wifid /usr/sbin/bluetoothd /Support/CommCenter /usr/sbin/mediaserverd /usr/libexec/configd /usr/libexec/locationd /usr/libexec/lockdownd /usr/libexec/nfcd; do
  echo "== $b"
  sqlite3 index.sqlite "select distinct s from v_strs where cat in ('iokit-class','iokit-name?') and path like '%$b' order by s" | tr '\n' ' ' | cut -c1-1500
  echo
done
