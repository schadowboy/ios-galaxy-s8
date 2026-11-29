#!/bin/bash
# dn.sh BINARY-PATH-SUFFIX : IOKit class/service strings one binary references (quick view)
sqlite3 /root/work/re/index.sqlite "select s from v_strs where cat in ('iokit-class','iokit-name?','userclient') and path like '%$1' order by s" | tr '\n' ' '
echo
