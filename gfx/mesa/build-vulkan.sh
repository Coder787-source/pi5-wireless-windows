#!/bin/sh
# First try at Mesa's Pi Vulkan driver (v3dv) for Windows ARM64. Reports what fails.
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
[ -d "$work/buildvk" ] || meson setup "$work/buildvk" "$work/src" --cross-file "$work/cross.ini" \
    --buildtype=release --wrap-mode=nodownload -Dplatforms=windows -Dgallium-drivers=v3d \
    -Dvulkan-drivers=broadcom -Dllvm=disabled -Dzlib=disabled -Dzstd=disabled -Dexpat=disabled \
    -Dbuild-tests=false -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Degl=disabled \
    -Dglx=disabled -Dgbm=disabled -Dvideo-codecs= -Dshader-cache=disabled \
    -Dmicrosoft-clc=disabled -Dgallium-d3d10umd=false


# Everything that can be built; -k 0 keeps going so one run lists every failure.
ninja -C "$work/buildvk" -k 0 src/broadcom/vulkan/libvulkan_broadcom.dll || ninja -C "$work/buildvk" -k 0 || true
find "$work/buildvk" -name 'libvulkan_broadcom*' -o -name 'vulkan_broadcom*' | head
