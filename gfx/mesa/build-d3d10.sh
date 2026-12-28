#!/bin/sh
# Cross-builds pi5_d3d10.dll and its test for Windows ARM64.
# usage: build-d3d10.sh WORK_DIR KIT_INCLUDE_VERSION_DIR... (WDK, then SDK)
# Needs: python3 with ziglang, meson, ninja, mako, pyyaml, packaging; flex, bison, git.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
work=$1
shift
mkdir -p "$work/libs" "$work/out"
work=$(cd "$work" && pwd)
zig="python3 -m ziglang"
mingw=$(python3 -c 'import os,ziglang; print(os.path.dirname(ziglang.__file__))')/lib/libc/include/any-windows-any

if [ ! -d "$work/src" ]; then
    git clone -q https://github.com/arehnman/virtio-win-mesa.git "$work/src"
    git -C "$work/src" checkout -q 76c095b
    git -C "$work/src" apply --whitespace=nowarn "$here/mesa-windows-v3d.patch"
    git clone -q --depth 1 --branch v1.3.1 https://github.com/madler/zlib.git "$work/zlib"
fi
rm -rf "$work/winshim" && cp -r "$here/winshim" "$work/winshim"
cp "$work/zlib/zlib.h" "$work/zlib/zconf.h" "$work/winshim/"
rm -rf "$work/zobj" && mkdir "$work/zobj"
for f in adler32 compress crc32 deflate infback inffast inflate inftrees trees uncompr zutil; do
    $zig cc -target aarch64-windows-gnu -O2 -c "$work/zlib/$f.c" -o "$work/zobj/$f.obj"
done
$zig ar rcs "$work/libs/libz.a" "$work"/zobj/*.obj
$zig dlltool -m arm64 -d "$here/sync.def" -l "$work/libs/libsynchronization.a"
python3 "$here/wdk_headers.py" "$mingw" "$work/wdkh" "$@"

sed -e "s|/home/claude/work/mesa/winshim|$work/winshim|g" \
    -e "s|/home/claude/work/mesa/src/include|$work/src/include|g" \
    -e "s|/home/claude/work/mesa/libs|$work/libs|g" \
    -e "s|^c_args = \[|c_args = ['-idirafter$work/wdkh', |" \
    -e "s|^cpp_args = \[|cpp_args = ['-idirafter$work/wdkh', |" "$here/cross.ini" > "$work/cross.ini"
[ -d "$work/build" ] || meson setup "$work/build" "$work/src" --cross-file "$work/cross.ini" \
    --buildtype=release --wrap-mode=nodownload -Dplatforms=windows -Dgallium-drivers=v3d \
    -Dvulkan-drivers= -Dllvm=disabled -Dzlib=disabled -Dzstd=disabled -Dexpat=disabled \
    -Dbuild-tests=false -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Degl=disabled \
    -Dglx=disabled -Dgbm=disabled -Dvideo-codecs= -Dshader-cache=disabled \
    -Dmicrosoft-clc=disabled -Dgallium-d3d10umd=true

v3d=src/gallium/drivers/v3d
b=src/broadcom
libs="$v3d/libv3d.a $v3d/libv3d-v42.a $v3d/libv3d-v71.a $b/libbroadcom_v3d.a $b/libbroadcom-v42.a
 $b/libbroadcom-v71.a $b/cle/libbroadcom_cle.a $b/compiler/libbroadcom_compiler.a $b/qpu/libbroadcom_qpu.a
 $b/perfcntrs/libbroadcom_perfcntrs.a $b/perfcntrs/libv3d-perfcntrs-v42.a $b/perfcntrs/libv3d-perfcntrs-v71.a
 $b/libv3d_neon.a src/gallium/auxiliary/libgallium.a src/compiler/nir/libnir.a src/compiler/libcompiler.a
 src/util/libmesa_util.a src/util/libmesa_util_simd.a src/util/libxmlconfig.a src/util/blake3/libblake3.a
 src/c11/impl/libmesa_util_c11.a"
umd=src/gallium/frontends/d3d10umd/libd3d10umd.a
ninja -C "$work/build" -k 0 $libs $umd

# Our own C files, with the flags meson uses for the Direct3D layer's C files.
python3 - "$work" "$here" <<'PY'
import json, shlex, subprocess, sys
work, here = sys.argv[1], sys.argv[2]
db = json.load(open(work + "/build/compile_commands.json"))
entry = [e for e in db if e["file"].endswith("d3d10umd/ShaderTGSI.c")][0]
args, skip, flags = shlex.split(entry["command"]), False, []
for a in args:
    if skip:
        skip = False
    elif a in ("-o", "-MF", "-MQ"):
        skip = True
    elif a not in ("-c", "-MD") and not a.endswith("ShaderTGSI.c"):
        flags.append(a)
extra = ["-I" + here] + ["-I%s/src/src/%s" % (work, p) for p in
         ("gallium/drivers", "gallium/auxiliary", "gallium/include", "gallium/frontends/d3d10umd")]
for name in ("v3d_d3d10", "pi5_drm", "stubs"):
    subprocess.run(flags + extra + ["-c", "%s/%s.c" % (here, name), "-o", "%s/out/%s.o" % (work, name)],
                   cwd=entry["directory"], check=True)
PY

# Export list, without the 32-bit "@4" decorations.
{ echo EXPORTS; grep -v '^;' "$work/src/src/gallium/targets/d3d10umd/d3d10.def.in" | sed -n 's/@[0-9]*$//p' | grep -v '^OpenAdapter$'; } > "$work/out/pi5_d3d10.def"
cd "$work/build"
$zig c++ -target aarch64-windows-gnu -shared -o "$work/out/pi5_d3d10.dll" \
    "$work/out/v3d_d3d10.o" "$work/out/pi5_drm.o" "$work/out/stubs.o" "$work/out/pi5_d3d10.def" \
    -Wl,--whole-archive $umd -Wl,--no-whole-archive $libs "$work/libs/libz.a" \
    -L"$work/libs" -lsynchronization -lgdi32 -luser32 -lws2_32 -lversion -lshlwapi -lntdll -ladvapi32
$zig c++ -target aarch64-windows-gnu -O2 "$here/pi5_d3d.cpp" -o "$work/out/pi5_d3d.exe" -ld3d11 -ldxgi -ldxguid
$zig c++ -target aarch64-windows-gnu -O2 "$here/pi5_share.cpp" -o "$work/out/pi5_share.exe" -ld3d11 -ldxgi -ldxguid -lgdi32 -luser32
$zig cc -target aarch64-windows-gnu -O2 -s -shared "$here/umd_switch.c" -o "$work/out/Pi5D3D.dll"
cp "$here/Install-Mesa.ps1" "$here/Edge-Mesa.cmd" "$work/out/"
rm -f "$work"/out/*.o "$work"/out/*.lib
ls -l "$work/out"
