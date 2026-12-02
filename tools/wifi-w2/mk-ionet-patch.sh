#!/bin/bash
# Build patch xnu/patches/0241-ionetworkingfamily.patch: Apple's open-source IONetworkingFamily (APSL 2.0) as built-in IOKit sources.
# usage (WSL): mk-ionet-patch.sh <extracted IONetworkingFamily-170.140.2> <patched xnu source tree> <output patch>
# Source: https://github.com/apple-oss-distributions/IONetworkingFamily tag IONetworkingFamily-170.140.2 (the macOS 13.5 set).
# Changes to Apple's files: one include line on top of each .cpp (s8_ionet_prefix.h), and <TargetConditionals.h> taken from this directory.
set -e
S=${1:?family source}
X=${2:?xnu tree}
OUT=${3:?patch}
T=$(mktemp -d)
mkdir -p $T/a/iokit/conf $T/b/iokit/conf $T/b/iokit/IOKit/network $T/b/iokit/net/classq $T/a/iokit
D=$T/b/iokit/IOKit/network
cp $S/*.h $D/
cp $S/*.cpp $D/
cp $S/APPLE_LICENSE $D/
cat > $D/s8_ionet_prefix.h <<'EOF'
/* First include of every IONetworkingFamily source built into this kernel (and of drivers on top of it): the options the family's own Xcode
 * project sets, and two headers whose C++ declarations must be seen outside an extern "C" block. */
#ifndef S8_IONET_PREFIX_H
#define S8_IONET_PREFIX_H
#ifndef __PRIVATE_SPI__
#define __PRIVATE_SPI__ 1
#endif
#pragma clang diagnostic ignored "-Weverything"	/* Apple builds this as a kext with its own warning set */
#include <libkern/c++/OSMetaClass.h>
#include <kern/startup.h>
#endif
EOF
cat > $D/TargetConditionals.h <<'EOF'
/* stand-in for the SDK header the kernel build does not have: arm64 iPhoneOS target */
#ifndef S8_TARGET_CONDITIONALS_H
#define S8_TARGET_CONDITIONALS_H
#define TARGET_OS_MAC 1
#define TARGET_OS_OSX 0
#define TARGET_OS_IPHONE 1
#define TARGET_OS_IOS 1
#define TARGET_OS_EMBEDDED 1
#define TARGET_OS_SIMULATOR 0
#define TARGET_IPHONE_SIMULATOR 0
#define TARGET_OS_WATCH 0
#define TARGET_OS_TV 0
#define TARGET_OS_BRIDGE 0
#define TARGET_CPU_ARM64 1
#endif
EOF
for f in $D/*.cpp; do
	sed -i -e 's|#include <TargetConditionals.h>|#include "TargetConditionals.h"|' \
		-e 's|#include <IOEthernetInterface.h>|#include <IOKit/network/IOEthernetInterface.h>|' \
		-e 's|#include <IOEthernetController.h>|#include <IOKit/network/IOEthernetController.h>|' $f
	sed -i '1i #include "s8_ionet_prefix.h"' $f
done
cat > $T/b/iokit/net/classq/classq.h <<'EOF'
/* <net/classq/classq.h> is not among the headers exported to IOKit: bsd/net/dlil.h, which the networking family includes, needs it */
#include "../../../bsd/net/classq/classq.h"
EOF
cat > $T/b/iokit/net/flowadv.h <<'EOF'
/* <net/flowadv.h>: the same (bsd/net/dlil.h includes it) */
#include "../../bsd/net/flowadv.h"
EOF
# build list
cp $X/iokit/conf/files $T/a/iokit/conf/files
cp $X/iokit/conf/files $T/b/iokit/conf/files
{
	echo ""
	echo "# S8: Apple's IONetworkingFamily, built in"
	for f in $(cd $D && ls *.cpp | sort); do
		printf 'iokit/IOKit/network/%s\t\toptional iokitcpp\n' $f
	done
} >> $T/b/iokit/conf/files
# the family's own boot personality: the network stack object that userland (configd) names interfaces through
cp $X/iokit/KernelConfigTables.cpp $T/a/iokit/KernelConfigTables.cpp
awk '/IOClass.*= IOPanicPlatform;/ && !done { for (i = 1; i < n; i++) print l[i];
	print "    \"   {\"";
	print "    \"     \x27IOClass\x27         = IONetworkStack;\"";
	print "    \"     \x27IOProviderClass\x27 = IOResources;\"";
	print "    \"     \x27IOMatchCategory\x27 = IONetworkStack;\"";
	print "    \"     \x27IOResourceMatch\x27 = IOBSD;\"";
	print "    \"   },\"";
	print l[n]; print; done = 1; n = 0; next }
     !done { l[++n] = $0; if (n > 1) { print l[1]; l[1] = l[2]; n = 1 } next }
     { print }' $X/iokit/KernelConfigTables.cpp > $T/b/iokit/KernelConfigTables.cpp
: > $OUT
cd $T
for f in iokit/conf/files iokit/KernelConfigTables.cpp; do
	diff -u --label a/$f --label b/$f a/$f b/$f >> $OUT || true
done
for f in $(cd b && find iokit/IOKit iokit/net -type f | sort); do
	diff -u --label /dev/null --label b/$f /dev/null b/$f >> $OUT || true
done
echo "wrote $OUT: $(wc -l < $OUT) lines, $(grep -c '^+++ ' $OUT) files"
diff a/iokit/KernelConfigTables.cpp b/iokit/KernelConfigTables.cpp
rm -rf $T
