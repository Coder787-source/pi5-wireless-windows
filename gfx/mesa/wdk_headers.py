"""Copy the driver-kit headers Mesa needs, and only those MinGW lacks.

usage: wdk_headers.py MINGW_INCLUDE_DIR OUTPUT_DIR KIT_INCLUDE_VERSION_DIR...

Earlier kit directories win.
"""
import os
import re
import shutil
import sys

mingw, out, kits = sys.argv[1], sys.argv[2], sys.argv[3:]
have = {f.lower() for f in os.listdir(mingw)}
found = {}
for kit in kits:
    for sub in ("um", "shared", "km"):
        folder = os.path.join(kit, sub)
        for name in os.listdir(folder) if os.path.isdir(folder) else []:
            found.setdefault(name.lower(), os.path.join(folder, name))
os.makedirs(out, exist_ok=True)
queue, seen = ["d3d10umddi.h", "d3dumddi.h", "d3dkmthk.h"], set()
while queue:
    name = queue.pop()
    low = name.lower()
    if low in seen:
        continue
    seen.add(low)
    if low in have:
        continue
    if low not in found:
        print("not in the kits:", low)
        continue
    text = open(found[low], "rb").read().decode("latin-1")
    for spelling in {low, name, os.path.basename(found[low])}:
        shutil.copyfile(found[low], os.path.join(out, spelling))
    print("header:", low)
    queue += re.findall(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', text, re.M)
