"""Copy the driver-kit headers Mesa needs, and only those MinGW lacks.

usage: wdk_headers.py WDK_INCLUDE_DIR MINGW_INCLUDE_DIR OUTPUT_DIR
"""
import os
import re
import shutil
import sys

wdk, mingw, out = sys.argv[1:4]
have = {f.lower() for f in os.listdir(mingw)}
found = {}
for sub in ("um", "shared"):
    for name in os.listdir(os.path.join(wdk, sub)):
        found.setdefault(name.lower(), os.path.join(wdk, sub, name))
os.makedirs(out, exist_ok=True)
queue, seen = ["d3d10umddi.h", "d3dumddi.h", "d3dkmthk.h"], set()
while queue:
    name = queue.pop()
    low = name.lower()
    if low in seen:
        continue
    seen.add(low)
    if low in have or low not in found:
        continue
    text = open(found[low], "rb").read().decode("latin-1")
    for spelling in {low, name, os.path.basename(found[low])}:
        shutil.copyfile(found[low], os.path.join(out, spelling))
    print("header:", low)
    queue += re.findall(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', text, re.M)
