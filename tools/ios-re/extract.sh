#!/bin/bash
# Extraction of kexts and the dyld shared cache dylibs into /root/work/re (outside git). Run as root in WSL.
set -x
R=/root/work/re
IPSW=/root/work/ipsw/iPhone10,3,iPhone10,6_16.7.16_20H392_Restore.ipsw
KC=$R/kernel/20H392__iPhone10,3_6/kernelcache.release.iPhone10,3_6
DSC=/root/work/ipsw/dsc/20H392__iPhone10,3_6/dyld_shared_cache_arm64
mkdir -p $R/logs
case "$1" in
kexts)
  cd $R && time ipsw kernel extract "$KC" --all -o $R/kexts ;;
dsc)
  cd $R && time ipsw dyld extract "$DSC" --all -o $R/dsc-dylibs ;;
esac
