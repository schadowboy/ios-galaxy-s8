#!/usr/bin/env python3
"""emu-root.py ROOT PRISTINE_CACHE: give an emulator copy of the root all of Apple's launch daemons again.

ROOT is the root mounted read-write (an emulator-only copy), PRISTINE_CACHE the /System/Library/xpc/launchd.plist of the untouched
Apple root. Jobs the bring-up left out of the cache are copied back as Apple had them; entries the root already has are kept. Left
out on purpose: CommCenter (without a baseband it panics the system). _PanicOnCrash is renamed as for every job in this port.
"""
import os, plistlib, sys

root, pristine = sys.argv[1], sys.argv[2]
cp = os.path.join(root, "System/Library/xpc/launchd.plist")
st = os.stat(cp)
cache = plistlib.load(open(cp, "rb"))
stock = plistlib.load(open(pristine, "rb"))
jobs = cache["LaunchDaemons"]
before, added, skipped, noprog = len(jobs), [], [], []
for key, job in stock["LaunchDaemons"].items():
    if key in jobs:
        continue
    if job.get("Label", "").startswith("com.apple.CommCenter"):
        skipped.append(job["Label"])
        continue
    program = job.get("Program") or (job.get("ProgramArguments") or [None])[0]
    if program and program.startswith("/") and not os.path.exists(root + program):
        noprog.append(job.get("Label", key))
        continue
    if "_PanicOnCrash" in job:
        job["_PanicOnCrasX"] = job.pop("_PanicOnCrash")
    jobs[key] = job
    added.append(job.get("Label", key))
with open(cp, "wb") as f:
    plistlib.dump(cache, f, fmt=plistlib.FMT_BINARY)
os.chown(cp, st.st_uid, st.st_gid)
os.chmod(cp, st.st_mode & 0o7777)
print("launch cache: %d -> %d jobs; added %d, left out %d (%s), program missing on this root %d" %
      (before, len(jobs), len(added), len(skipped), " ".join(skipped), len(noprog)))
print("\n".join(sorted(added)), file=open("/tmp/emu-root-added.txt", "w"))
for n in noprog[:20]:
    print("  no program: " + n)
