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
    git -C "$work/src" apply --whitespace=nowarn "$here/mesa-v3dv-windows.patch"
    # Linux mutexes work when zeroed; Windows critical sections must be initialised.
    sed -i 's|^   device->bo_size = 0;$|   mtx_init(\&device->bo_cache.lock, mtx_plain);\n   device->bo_size = 0;|' "$work/src/src/broadcom/vulkan/v3dv_bo.c"
    grep -q 'mtx_init(&device->bo_cache.lock' "$work/src/src/broadcom/vulkan/v3dv_bo.c"
    # Jobs finish before a submit returns and the sync objects are always signalled, so a submit
    # thread would let a fence wait return before the work has run. Submit on the caller's thread.
    sed -i 's|^   vk_device_enable_threaded_submit(&device->vk);$|   /* no threaded submit on Windows */|' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    ! grep -q '^   vk_device_enable_threaded_submit' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    sed -i 's|^   result = vk_queue_enable_submit_thread(&queue->vk);$|   result = VK_SUCCESS; /* no submit thread on Windows */|' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    ! grep -q '^   result = vk_queue_enable_submit_thread' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    # v3dv has no Windows surface extension upstream: advertise it (the common WSI code implements it).
    sed -i 's|^   .KHR_surface                         = true,$|   .KHR_surface                         = true,\n   .KHR_win32_surface                   = true,|' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    grep -q '^   .KHR_win32_surface                   = true,$' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    # Swapchain images ask for the DRM display-device allocation; there is none on Windows, so allocate normally.
    sed -i 's|^   if (wsi_info) {$|   if (0 \&\& wsi_info) {|' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    grep -q '^   if (0 && wsi_info) {$' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    # The render "fd" is a fake handle (1); closing it would close stdout, or abort in programs without one.
    sed -i 's|^   close(device->render_fd);$|   /* fake fd on Windows: nothing to close */|' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    ! grep -q '^   close(device->render_fd);' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    # V3D's only multisample mode (4x) uses a rotated grid at (0.375,0.125) (0.875,0.375) (0.125,0.625) (0.625,0.875),
    # which are exactly Vulkan's standard sample locations. v3dv leaves the flag false, and ANGLE (Chrome/Edge) then
    # refuses OpenGL ES 3.0, so report the true value.
    sed -i 's|^      .standardSampleLocations                  = false,$|      .standardSampleLocations                  = true,|' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    grep -q '^      .standardSampleLocations                  = true,$' "$work/src/src/broadcom/vulkan/v3dv_device.c"
    git clone -q --depth 1 --branch v1.619.1 https://github.com/microsoft/DirectX-Headers.git "$work/src/subprojects/DirectX-Headers-1.0"
    git clone -q --depth 1 --branch v1.3.1 https://github.com/madler/zlib.git "$work/zlib"
fi
cp "$here/pi5_drm.c" "$here/pi5_drm_rw.c" "$here/vc7_abi.h" "$here/pi5_drm_vk.c" "$here/pi5_vk_stubs.c" "$here/pi5_icd.def" "$here/mesa-abi.h" "$here/pi5_winsys.h" "$work/src/src/broadcom/vulkan/"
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
dll="$work/buildvk/src/broadcom/vulkan/libvulkan_broadcom.dll"
mkdir -p "$work/vkout"
if [ -f "$dll" ]; then
    cp "$dll" "$work/vkout/"
    cp "$work/buildvk/src/broadcom/vulkan/libvulkan_broadcom.pdb" "$work/vkout/" 2>/dev/null || true
    $zig cc -target aarch64-windows-gnu -O1 -I"$work/src/include" "$here/vktest.c" -o "$work/vkout/vktest.exe"
    $zig cc -target aarch64-windows-gnu -O1 -I"$work/src/include" "$here/vkclear.c" -o "$work/vkout/vkclear.exe"
    $zig cc -target aarch64-windows-gnu -O1 -I"$work/src/include" -I"$here" "$here/vkdraw.c" -o "$work/vkout/vkdraw.exe"
    $zig cc -target aarch64-windows-gnu -O1 -I"$work/src/include" -I"$here" "$here/vkwin.c" -o "$work/vkout/vkwin.exe" -lgdi32 -luser32
    $zig cc -target aarch64-windows-gnu -O1 "$here/dbglaunch.c" -o "$work/vkout/dbglaunch.exe"
    $zig cc -target aarch64-windows-gnu -O1 -I"$work/src/include" -I"$here" "$here/vkbench.c" -o "$work/vkout/vkbench.exe"
    $zig cc -target aarch64-windows-gnu -O1 -I"$work/src/include" -I"$here" "$here/vktex.c" -o "$work/vkout/vktex.exe"
    $zig cc -target aarch64-windows-gnu -O1 -I"$work/src/include" -I"$here" "$here/vkinfo.c" -o "$work/vkout/vkinfo.exe"
    cat > "$work/vkout/pi5_icd.json" <<'JSON'
{ "file_format_version": "1.0.0", "ICD": { "library_path": ".\\libvulkan_broadcom.dll", "api_version": "1.3.0" } }
JSON
fi
