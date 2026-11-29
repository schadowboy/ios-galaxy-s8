#!/bin/bash
# decomp.sh <binary-or-dylib-or-kext> <symbol-or-address>   print the C for one function (Ghidra headless, cached project)
# decomp.sh --all [MAXSEC] <binary>                          decompile every function into /root/work/re/decomp/<name>/
# decomp.sh --import <binary>                                import + analyse only
# <binary>: a path to a Mach-O, or a (partial) OS path / basename / kext bundle id known to the index.
# Runs in WSL as root; one Ghidra job at a time (flock); max 6 GiB heap; nice.
R=/root/work/re
GH=/opt/ghidra
PROJ=$R/ghidra/proj
D="$(dirname "$(readlink -f "$0")")"
SCR="$D/ghidra_scripts"
mkdir -p $R/ghidra/proj $R/ghidra/done $R/ghidra/logs $R/bins $R/decomp
MODE=one; MAXSEC=2400
if [ "$1" = "--all" ]; then MODE=all; shift; case "$1" in [0-9]*) MAXSEC=$1; shift;; esac
elif [ "$1" = "--import" ]; then MODE=import; shift; fi
BIN="$1"; SYM="$2"
[ -z "$BIN" ] && { sed -n 2,7p "$0"; exit 2; }

# resolve to a file + a stable project name
if [ -f "$BIN" ]; then FILE=$(readlink -f "$BIN"); REL=$FILE
else
  row=$(sqlite3 $R/index.sqlite "SELECT source||'|'||path FROM binaries WHERE path='$BIN' OR path LIKE '%/$BIN' OR path LIKE '%/$BIN/%/$BIN' OR path LIKE '%$BIN' ORDER BY (source='fs') DESC, length(path) LIMIT 1")
  [ -z "$row" ] && row=$(sqlite3 $R/index.sqlite "SELECT 'kext|'||bundle_id FROM kexts WHERE bundle_id='$BIN' OR bundle_id LIKE '%.$BIN' LIMIT 1")
  [ -z "$row" ] && { echo "binary not found in index: $BIN"; exit 3; }
  src=${row%%|*}; REL=${row#*|}
  case $src in
    fs) FILE=/mnt/ios$REL ;;
    dsc) FILE=$R/dsc-dylibs$REL ;;
    kext) FILE=$R/kexts/$REL.kext ;;
    kernel) FILE=$(ls $R/kernel/*/kernelcache.release.* | head -1) ;;
    *) echo "unsupported source $src"; exit 3 ;;
  esac
fi
NAME=$(echo "$REL" | sed 's#^/##; s#[/ ]#_#g')
# short alias for the common case: the basename is unique
[ -f "$FILE" ] || { echo "file missing: $FILE (is /mnt/ios mounted? mount -t hfsplus -o ro,loop,force /root/work/ios16-phone-v34.img /mnt/ios)"; exit 4; }
[ -f "$R/bins/$NAME" ] && [ ! -L "$R/bins/$NAME" ] || { rm -f "$R/bins/$NAME"; cp "$FILE" "$R/bins/$NAME"; }

export GHIDRA_HEADLESS_MAXMEM=6G
export JAVA_HOME=${JAVA_HOME:-/usr/lib/jvm/java-25-openjdk-amd64}
exec 9>$R/ghidra/lock
flock 9
AH="nice -n 10 $GH/support/analyzeHeadless $PROJ re -scriptPath $SCR"
LOG=$R/ghidra/logs/$NAME.log
if [ ! -f "$R/ghidra/done/$NAME" ]; then
  echo "[decomp] importing + analysing $NAME (first use; may take minutes)" >&2
  OUT=$R/decomp/$NAME
  EXTRA=""
  if [ "$MODE" = all ]; then EXTRA="-postScript DecompAll.java $OUT $MAXSEC 20"; fi
  $AH -import "$R/bins/$NAME" -overwrite -analysisTimeoutPerFile ${ANALYSIS_TIMEOUT:-900} -preScript SetAnalysisOpts.java $EXTRA > "$LOG" 2>&1
  if grep -q "Import succeeded\|IMPORTING" "$LOG" && ! grep -q "Import failed\|Unable to import" "$LOG"; then touch "$R/ghidra/done/$NAME"; else echo "import failed, see $LOG" >&2; tail -20 "$LOG" >&2; exit 5; fi
  [ "$MODE" = all ] && { [ "$src" = kext ] && python3 -I $D/annotate.py $OUT/decomp.c 2>/dev/null; cat $OUT/STATUS.txt 2>/dev/null; exit 0; }
  [ "$MODE" = import ] && exit 0
elif [ "$MODE" = all ]; then
  $AH -process "$NAME" -noanalysis -postScript DecompAll.java $R/decomp/$NAME $MAXSEC 20 > "$LOG.all" 2>&1
  [ "$src" = kext ] && python3 -I $D/annotate.py $R/decomp/$NAME/decomp.c 2>/dev/null
  cat $R/decomp/$NAME/STATUS.txt; exit 0
elif [ "$MODE" = import ]; then
  echo "already imported"; exit 0
fi
OUTF=$(mktemp /tmp/decomp1.XXXXXX)
$AH -process "$NAME" -noanalysis -postScript DecompOne.java "$SYM" "$OUTF" > "$LOG.one" 2>&1
if [ "$src" = kext ]; then python3 -I $D/annotate.py - < "$OUTF"; else cat "$OUTF"; fi; rm -f "$OUTF"
