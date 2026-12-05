#!/bin/bash
# Run and drive a named s8-qemu instance (WSL, root). Several can run side by side: each has its own work dir, overlay and QMP socket.
#   instance.sh NAME start DISK CPUS [boot-args...]   foreground until the emulator ends (S8_MINUTES, default 230)
#   instance.sh NAME shot OUT.png                     screenshot, prints how much of the screen is lit
#   instance.sh NAME tap X Y [HOLD_MS]                coordinates in the 360x740 screenshot
#   instance.sh NAME swipe X0 Y0 X1 Y1
#   instance.sh NAME key p|h|pgup|pgdn
#   instance.sh NAME log OUT                          kernel message buffer
#   instance.sh NAME stop
# Env: KERNEL (kernel Mach-O). iOS draws on the CPU and the touch controller is on.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
BUILD=${S8_QEMU_BUILD:-/root/work/s8-qemu/qemu-build}
KERNEL=${KERNEL:-/mnt/c/github/ios-s8/upstream/xnu/out-v287/xnu-kernel/kernel.development.a5xelte}
[ $# -ge 2 ] || { sed -n 2,11p "$0"; exit 1; }
NAME=$1; CMD=$2; shift 2
export S8_WORK=/root/work/s8-emu-$NAME OUT=/root/work/s8-emu-$NAME/boot-out
Q="python3 -I $HERE/devices/qmp.py -s $S8_WORK/run/qmp.sock"
px() { echo $(( $1 * 32767 / 360 )); }
py() { echo $(( $1 * 32767 / 740 )); }
case $CMD in
start)
	DISK=$1; CPUS=$2; shift 2
	mkdir -p $S8_WORK/run $OUT
	export S8_DISK_BASE=$DISK QCPUS=$CPUS KERNEL S8_AGXARGS="" S8_TOUCH="" S8_QEMU=$BUILD/qemu-system-aarch64 PATH="$PATH:$BUILD"
	# S8_SNAP=name resumes a saved snapshot (instance.sh NAME save name) instead of booting a fresh disk overlay
	DISKMODE=--fresh
	[ -n "${S8_SNAP:-}" ] && DISKMODE="--snapshot $S8_SNAP"
	cd $HERE && exec timeout $(( ${S8_MINUTES:-230} * 60 )) bash run.sh --headless $DISKMODE --smp 4 --bootargs "msgbuf=1048576 s8touch2=2 slto_us=5000000 tlto_us=5000000 $*" -- -action reboot=shutdown,shutdown=pause -machine timescale=${S8_TIMESCALE:-1} ${S8_EXTRA:-}
	;;
shot)
	$Q screendump $S8_WORK/shot.ppm && python3 -I $HERE/devices/ppm2small.py $S8_WORK/shot.ppm "$1" ;;
tap)
	$Q touch $(px $1) $(py $2) ${3:-280} ;;
swipe)
	python3 -I $HERE/devices/slowdrag.py $S8_WORK/run/qmp.sock $(px $1) $(py $2) $(px $3) $(py $4) ;;
key)
	# short press: in a slow guest a 400 ms hold reads as press-and-hold (the side button then opens Siri)
	$Q key $1 ${2:-150} ;;
log)
	python3 -I $HERE/devices/msgbuf.py $KERNEL "$1" -s $S8_WORK/run/qmp.sock ;;
save)
	$Q hmp "savevm $1" ;;
stop)
	$Q raw quit >/dev/null 2>&1 || true ;;
*)
	echo "unknown command $CMD"; exit 1 ;;
esac
