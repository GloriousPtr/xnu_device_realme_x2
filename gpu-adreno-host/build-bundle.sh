#!/bin/bash
# MappleMTLDriver.bundle for the phone (iOS 16, arm64) on Mesa's freedreno: cross-builds Mesa and the msm libdrm stand-in,
# compiles the Mali tree's Metal driver (after tools/prepare-driver.py) and links the bundle, as the Mali tree's ios/build.sh does.
#   MALI=mapple_gpu_mali checkout  SRC=Mesa source with the patches applied  OUT=output dir
set -euo pipefail
: "${MALI:?}" "${SRC:?}" "${OUT:?}"
HERE="$(cd "$(dirname "$0")" && pwd)"
SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
CC="$(xcrun --sdk iphoneos -f clang)"
TARGET="-target arm64-apple-ios16.0 -isysroot $SDK"
B="$OUT/build-ios"
OBJ="$OUT/obj"
DRM="$OUT/libdrm"
mkdir -p "$OBJ" "$DRM" "$OUT/pc" "$OUT/dist/tests"
log() { printf '\033[1;34m==>\033[0m %s\n' "$*"; }

log "driver sources"
python3 "$HERE/tools/prepare-driver.py" "$MALI"

# ---------------------------------------------------------------- libdrm-xnu (msm) for iOS
log "libdrm-xnu for iOS"
# the iOS SDK has no IOKit headers: msm_gpu.c gets the Mali tree's compat declarations instead
sed 's|#include <IOKit/IOKitLib.h>|#include "iokit_ios.h"|' "$HERE/libdrm/msm_gpu.c" > "$DRM/msm_gpu_ios.c"
grep -q iokit_ios.h "$DRM/msm_gpu_ios.c"
DRMCF="-I$MALI/libdrm-xnu/include -I$MALI/libdrm-xnu/include/libdrm -I$HERE/libdrm -I$MALI/vgpu"
for f in "$HERE/libdrm/xf86drm_msm.c" "$DRM/msm_gpu_ios.c"; do
  $CC $TARGET -O2 -g -Wall -Wno-unused-parameter -fPIC $DRMCF -c "$f" -o "$DRM/$(basename "${f%.c}").o"
done
rm -f "$DRM/libdrm-xnu.a"
xcrun --sdk iphoneos libtool -static -o "$DRM/libdrm-xnu.a" "$DRM/xf86drm_msm.o" "$DRM/msm_gpu_ios.o"
cat > "$OUT/pc/libdrm.pc" <<EOT
prefix=$MALI/libdrm-xnu
includedir=\${prefix}/include

Name: libdrm
Description: libdrm-xnu (msm) for iOS
Version: 2.4.134
Libs: -L$DRM -ldrm-xnu
Cflags: -I\${includedir} -I\${includedir}/libdrm
EOT

# ---------------------------------------------------------------- Mesa (freedreno) for iOS
log "Mesa cross file"
cat > "$OUT/ios-arm64.ini" <<EOT
[constants]
sdk = '$SDK'
arch_flags = ['-arch', 'arm64', '-isysroot', sdk, '-mios-version-min=16.0']

[binaries]
c = ['xcrun', '--sdk', 'iphoneos', 'clang']
cpp = ['xcrun', '--sdk', 'iphoneos', 'clang++']
objc = ['xcrun', '--sdk', 'iphoneos', 'clang']
objcpp = ['xcrun', '--sdk', 'iphoneos', 'clang++']
ar = ['xcrun', '--sdk', 'iphoneos', 'ar']
strip = ['xcrun', '--sdk', 'iphoneos', 'strip']
pkg-config = '$(command -v pkg-config)'

[built-in options]
c_args = arch_flags + ['-target', 'arm64-apple-ios16.0', '-g0', '-include', 'dlfcn.h', '-DUTIL_ARCH_LITTLE_ENDIAN=1', '-DUTIL_ARCH_BIG_ENDIAN=0']
cpp_args = arch_flags + ['-target', 'arm64-apple-ios16.0', '-g0']
objc_args = arch_flags + ['-target', 'arm64-apple-ios16.0', '-g0']
objcpp_args = arch_flags + ['-target', 'arm64-apple-ios16.0', '-g0']
c_link_args = arch_flags + ['-target', 'arm64-apple-ios16.0']
cpp_link_args = arch_flags + ['-target', 'arm64-apple-ios16.0']
objc_link_args = arch_flags + ['-target', 'arm64-apple-ios16.0']
objcpp_link_args = arch_flags + ['-target', 'arm64-apple-ios16.0']
default_library = 'static'
buildtype = 'release'

[properties]
pkg_config_libdir = ['$OUT/pc']
needs_exe_wrapper = true

[host_machine]
system = 'darwin'
subsystem = 'ios'
kernel = 'xnu'
cpu_family = 'aarch64'
cpu = 'arm64'
endian = 'little'
EOT

if [ ! -f "$B/.mesa-built" ]; then
  log "configure Mesa"
  meson setup "$B" "$SRC" --cross-file "$OUT/ios-arm64.ini" -Db_ndebug=false \
    -Dplatforms= -Dgallium-drivers=freedreno -Dvulkan-drivers= -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Degl=disabled \
    -Dglx=disabled -Dgbm=disabled -Dllvm=disabled -Ddraw-use-llvm=false -Dexpat=disabled -Dvalgrind=disabled \
    -Dlibunwind=disabled -Dlmsensors=disabled -Dbuild-tests=false -Dtools= -Dvideo-codecs= -Dgallium-va=disabled -Dperfetto=false \
    -Dhtml-docs=disabled -Dzstd=disabled -Dshader-cache=disabled

  log "build Mesa archives"
  T=$(ninja -C "$B" -t targets all | sed -n 's/^\(src\/.*\.a\): .*/\1/p')
  ninja -C "$B" -k 0 $T 2>&1 | tee "$OUT/mesa-build.log"
  test "${PIPESTATUS[0]}" -eq 0
  touch "$B/.mesa-built"
else
  log "using cached Mesa build"
  T=$(ninja -C "$B" -t targets all | sed -n 's/^\(src\/.*\.a\): .*/\1/p')
fi
LIBS=$(cd "$B" && for t in $T; do echo "$B/$t"; done)

# ---------------------------------------------------------------- the driver
log "driver objects"
# The driver includes Mesa's headers: it must be compiled with the very flags Meson used for Mesa itself (struct layouts
# depend on them), taken from the build's compile_commands.json.
MESA_CF=()
while IFS= read -r l; do [ -n "$l" ] && MESA_CF+=("$l"); done < <(python3 "$HERE/tools/mesa_cflags.py" "$B")
echo "driver compile flags from Meson: ${#MESA_CF[@]} words"
[ "${#MESA_CF[@]}" -gt 20 ] || { echo "mesa_cflags.py produced too few flags" >&2; exit 1; }

cat > "$OUT/layout_check.c" <<'EOT'
#include <stddef.h>
#include "nir.h"
#include "nir_builder.h"

#define EMIT(name, val) \
  __attribute__((used)) const size_t check_##name = (val)

EMIT(sizeof_nir_builder, sizeof(nir_builder));
EMIT(offsetof_nir_builder_cursor, offsetof(nir_builder, cursor));
EMIT(offsetof_nir_builder_shader, offsetof(nir_builder, shader));
EMIT(offsetof_nir_builder_impl, offsetof(nir_builder, impl));

EMIT(sizeof_nir_shader, sizeof(nir_shader));
EMIT(offsetof_nir_shader_info, offsetof(nir_shader, info));

EMIT(sizeof_nir_function_impl, sizeof(nir_function_impl));
EMIT(offsetof_nir_function_impl_body, offsetof(nir_function_impl, body));

EMIT(sizeof_nir_instr, sizeof(nir_instr));
EMIT(offsetof_nir_instr_block, offsetof(nir_instr, block));

EMIT(sizeof_nir_deref_instr, sizeof(nir_deref_instr));
EMIT(offsetof_nir_deref_instr_def, offsetof(nir_deref_instr, def));
EMIT(offsetof_nir_deref_instr_deref_type, offsetof(nir_deref_instr, deref_type));

EMIT(sizeof_nir_variable, sizeof(nir_variable));
EMIT(sizeof_nir_cursor, sizeof(nir_cursor));
EOT

I="$SRC"
CF="-D__APPLE__ -include dlfcn.h
 -I$I/include -I$I/src -I$B/src -I$B/include
 -I$I/src/gallium/include -I$I/src/gallium/auxiliary -I$B/src/gallium/auxiliary
 -I$I/src/gallium/drivers -I$I/src/gallium/winsys
 -I$I/src/compiler -I$B/src/compiler -I$I/src/compiler/nir -I$B/src/compiler/nir
 -I$I/src/freedreno -I$B/src/freedreno -I$I/src/freedreno/common -I$B/src/freedreno/registers"

$CC $TARGET -std=gnu11 -O0 -S "${MESA_CF[@]}" "$OUT/layout_check.c" -o "$OUT/layout_mesa.s"
$CC $TARGET -std=gnu11 -O0 -S -DVMG_HAVE_LLVMPIPE=0 -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 "${MESA_CF[@]}" $CF "$OUT/layout_check.c" -o "$OUT/layout_driver.s"

diff -u <(grep -E 'check_|\.quad|\.xword' "$OUT/layout_mesa.s") \
        <(grep -E 'check_|\.quad|\.xword' "$OUT/layout_driver.s") || {
  echo "ERROR: NIR struct layout mismatch between Mesa flags and driver flags!" >&2
  exit 1
}
echo "NIR struct layout check PASSED"


for f in vmg_air vmg_screen vmg_exec vmg_bounds; do
  $CC $TARGET -std=gnu11 -O2 -g -DVMG_HAVE_LLVMPIPE=0 -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 "${MESA_CF[@]}" $CF -I"$MALI/driver" -I"$MALI/driver/isa" -c "$MALI/driver/$f.c" -o "$OBJ/$f.o"
done
for f in "$MALI"/driver/isa/*.c; do
  $CC $TARGET -std=gnu11 -O2 -g -DVMG_HAVE_LLVMPIPE=0 -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 "${MESA_CF[@]}" $CF -I"$MALI/driver" -I"$MALI/driver/isa" -c "$f" -o "$OBJ/isa_$(basename "${f%.c}").o"
done
$CC $TARGET -fobjc-arc -O2 -g -DVMG_HAVE_LLVMPIPE=0 -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 "${MESA_CF[@]}" $CF -c "$MALI/driver/vmg_formats.m" -o "$OBJ/vmg_formats.o"
$CC $TARGET -O2 -g -Wall -Wno-unused-parameter $DRMCF -c "$HERE/libdrm/vgpu_compat.c" -o "$OBJ/vgpu_compat.o"

log "link bundle"
BUNDLE="$OUT/dist/MappleMTLDriver.bundle"
rm -rf "$BUNDLE"; mkdir -p "$BUNDLE"
$CC $TARGET -fobjc-arc -O2 -g -bundle -Wno-deprecated-declarations -I"$MALI/driver/metal" -I"$MALI/driver" \
    "$MALI"/driver/metal/*.m "$OBJ"/*.o "$DRM/libdrm-xnu.a" $LIBS -lz -lc++ \
    -framework Foundation -framework Metal -framework IOSurface -framework IOKit -framework QuartzCore -framework CoreGraphics \
    -o "$BUNDLE/MappleMTLDriver" 2>&1 | tee "$OUT/link.log"
test "${PIPESTATUS[0]}" -eq 0
sed "s/BUILD_VERSION/$(date +%Y%m%d.%H%M)/" "$MALI/ios/Info.plist" > "$BUNDLE/Info.plist"
xcrun --sdk iphoneos nm -n "$BUNDLE/MappleMTLDriver" > "$OUT/dist/symbols.txt" || true
rm -rf "$BUNDLE/MappleMTLDriver.dSYM"
rm -rf "$BUNDLE/_CodeSignature"
codesign -s - -f "$BUNDLE/MappleMTLDriver"

# the probe that checks the bundle on the phone (ios/mkuserdata.sh copies tests/ next to it)
$CC $TARGET -fobjc-arc -O1 -g "$MALI/ios/vmprobe.m" -framework Foundation -framework Metal -o "$OUT/dist/tests/vmprobe"
codesign -s - -f "$OUT/dist/tests/vmprobe"
log "bundle: $BUNDLE"
