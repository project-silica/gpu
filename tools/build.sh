#!/usr/bin/env bash
# Offline cross-build of Silica's capability-native graphics userspace stack:
#   - `libsilica_gpu_ipc.a`   (Rust C-ABI client for `silica.gpu.*` + `Surface::attach_gpu_buffer`)
#   - `libvulkan_silica.so`   (Mesa 25.3.6 Venus Vulkan 1.3 ICD over `silica.gpu.*`)
#   - `libvulkan_lvp.so`      (Mesa 25.3.6 software Vulkan driver, for machines without a 3D GPU)
#   - `libvulkan.so.1`        (Capability-native Silica Vulkan 1.3 loader)
#   - `libgallium-25.3.6.so`  (Mesa 25.3.6 Zink OpenGL ES 3.2 -> Vulkan driver)
#   - `libEGL.so.1`           (Mesa EGL 1.5 with native Silica surfaceless/Zink platform)
#   - `libGLESv2.so.2`        (OpenGL ES 3.0 / 3.2 dispatch library)
#   - `gpu-e2e-test`          (Dynamic PIE in-OS Vulkan + OpenGL ES 3.0+ E2E test)
#
# Usage:
#   gpu/tools/build.sh [--bundle]
set -euo pipefail

GPU_DIR=$(cd "$(dirname "$0")/.." && pwd)
WS=${SILICA_WS:-$(cd "$GPU_DIR/.." && pwd)}
LLVM_BIN=${SILICA_LLVM_BIN:-$WS/target/llvm-silica/bin}
SYSROOT=${SILICA_SYSROOT:-$WS/target/sysroot-x86_64-unknown-silica}
OUT_DIR=${SILICA_GPU_DIST:-$WS/target/gpu-dist}
BUILD_ROOT=${SILICA_GPU_BUILD:-$WS/target/gpu-build}
PYTHON_BIN=${SILICA_GPU_PYTHON:-}
LLVM_SRC=$WS/llvm-project
LLVM_HOST_BUILD=${SILICA_LLVM_BUILD:-$WS/target/llvm-build}
LLVM_LIBS=${SILICA_LLVM_LIBS:-$WS/target/llvm-libs-silica}

BUNDLE=0
for arg in "$@"; do
  case "$arg" in
    --bundle) BUNDLE=1 ;;
    *) echo "usage: $0 [--bundle]" >&2; exit 2 ;;
  esac
done

[ -x "$LLVM_BIN/clang" ] || { echo "error: missing $LLVM_BIN/clang (run ./tools/toolchain.sh first)" >&2; exit 1; }
[ -f "$SYSROOT/lib/ld-silica.so" ] || { echo "error: missing $SYSROOT/lib/ld-silica.so (run ./tools/toolchain.sh first)" >&2; exit 1; }
[ -d "$GPU_DIR/third_party/mesa/src" ] || { echo "error: missing $GPU_DIR/third_party/mesa (run git submodule update --init)" >&2; exit 1; }

if [ -z "$PYTHON_BIN" ]; then
  if [ -x "$WS/target/gpu-pyvenv/bin/python" ]; then
    PYTHON_BIN="$WS/target/gpu-pyvenv/bin/python"
  else
    PYTHON_BIN=$(command -v python3)
  fi
fi

"$PYTHON_BIN" -c 'import mako, yaml, packaging' 2>/dev/null || {
  echo "error: $PYTHON_BIN lacks mako/yaml/packaging required by Mesa Meson codegen" >&2
  exit 1
}

echo "[gpu] 1/5 building silica-gpu-ipc (x86_64-unknown-silica)..."
(
  cd "$GPU_DIR"
  CARGO_TARGET_DIR="$BUILD_ROOT/cargo-target" \
    "$WS/os/tools/silica-cargo.sh" build --release --target x86_64-unknown-silica -p silica-gpu-ipc
)
IPC_LIBDIR="$BUILD_ROOT/cargo-target/x86_64-unknown-silica/release"
[ -f "$IPC_LIBDIR/libsilica_gpu_ipc.a" ] || { echo "error: missing $IPC_LIBDIR/libsilica_gpu_ipc.a" >&2; exit 1; }

echo "[gpu] 2/5 preparing patched Mesa 25.3.6 source tree..."
MESA_SRC="$BUILD_ROOT/mesa-src"
MESA_BUILD="$BUILD_ROOT/mesa-build"
MESA_SOFTWARE_BUILD="$BUILD_ROOT/mesa-software-build"
rm -rf "$MESA_SRC" "$MESA_BUILD" "$MESA_SOFTWARE_BUILD"
mkdir -p "$BUILD_ROOT"
cp -a "$GPU_DIR/third_party/mesa" "$MESA_SRC"
git -C "$MESA_SRC" apply "$GPU_DIR/patches/mesa/0001-silica-venus-and-zink-support.patch"
cp "$GPU_DIR/src/venus/vn_renderer_silica.c" "$MESA_SRC/src/virtio/vulkan/vn_renderer_silica.c"

# LLVM's x86 code generator as a library for Silica: what the software driver
# turns shaders into machine code with. Built once for each revision of LLVM and
# of the C library.
LLVM_KEY="$(git -C "$LLVM_SRC" rev-parse HEAD) $(git -C "$LLVM_SRC" diff HEAD | sha256sum | cut -d' ' -f1) $(sha256sum <"$SYSROOT/lib/libc.so" | cut -d' ' -f1)"
if [ "$(cat "$LLVM_LIBS/built-from" 2>/dev/null)" = "$LLVM_KEY" ]; then
  echo "[gpu] 3/5 LLVM for Silica is up to date"
else
  echo "[gpu] 3/5 building LLVM for Silica..."
  [ -x "$LLVM_HOST_BUILD/bin/llvm-tblgen" ] || { echo "error: missing $LLVM_HOST_BUILD/bin/llvm-tblgen (run ./tools/toolchain.sh first)" >&2; exit 1; }
  rm -rf "${LLVM_LIBS:?}"
  cmake -G Ninja -S "$LLVM_SRC/llvm" -B "$BUILD_ROOT/llvm" \
    -DCMAKE_TOOLCHAIN_FILE="$LLVM_SRC/silica/cmake/silica-x86_64.cmake" \
    -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DCMAKE_INSTALL_PREFIX="$LLVM_LIBS" \
    -DLLVM_HOST_TRIPLE=x86_64-unknown-silica \
    -DLLVM_TARGETS_TO_BUILD=X86 \
    -DLLVM_TABLEGEN="$LLVM_HOST_BUILD/bin/llvm-tblgen" \
    -DLLVM_INCLUDE_{TOOLS,UTILS,TESTS,EXAMPLES,BENCHMARKS,DOCS}=OFF \
    -DLLVM_ENABLE_{ZLIB,ZSTD,LIBXML2,LIBEDIT,LIBPFM,CURL,HTTPLIB}=OFF
  ninja -C "$BUILD_ROOT/llvm" install >"$BUILD_ROOT/llvm.log" || { tail -40 "$BUILD_ROOT/llvm.log" >&2; exit 1; }
  echo "$LLVM_KEY" >"$LLVM_LIBS/built-from"
fi

CROSS_FILE="$BUILD_ROOT/mesa-silica-x86_64.cross"
cat >"$CROSS_FILE" <<EOF
[constants]
target = ['--target=x86_64-unknown-silica', '--sysroot=$SYSROOT']
compile = ['-march=x86-64-v3', '-fPIC', '-I$GPU_DIR/include']
link = ['-fuse-ld=lld', '-L$IPC_LIBDIR', '-lsilica_gpu_ipc', '$SYSROOT/lib/ld-silica.so']

[binaries]
c = ['$LLVM_BIN/clang'] + target
cpp = ['$LLVM_BIN/clang++'] + target
ar = '$LLVM_BIN/llvm-ar'
strip = '$LLVM_BIN/llvm-strip'
cmake = 'cmake'
pkg-config = '/usr/bin/false'
python3 = '$PYTHON_BIN'

[built-in options]
c_args = compile
cpp_args = compile
c_link_args = link
cpp_link_args = link
cmake_prefix_path = ['$LLVM_LIBS']

[properties]
cmake_toolchain_file = '$LLVM_SRC/silica/cmake/silica-x86_64.cmake'

[cmake]
CMAKE_FIND_ROOT_PATH = '$LLVM_LIBS'

[host_machine]
system = 'silica'
cpu_family = 'x86_64'
cpu = 'x86-64-v3'
endian = 'little'
EOF

setup_mesa() { # <build directory> <options that differ>...
  local build=$1; shift
  meson setup "$build" "$MESA_SRC" \
    --cross-file "$CROSS_FILE" \
    --wrap-mode=nodownload \
    --buildtype=minsize \
    -Dplatforms=silica \
    -Dgles1=disabled \
    -Dopengl=false \
    -Dglx=disabled \
    -Dglvnd=disabled \
    -Dgbm=disabled \
    -Dexpat=disabled \
    -Dshared-llvm=disabled \
    -Dzstd=disabled \
    -Dzlib=disabled \
    -Dxmlconfig=disabled \
    -Dlibunwind=disabled \
    -Dlmsensors=disabled \
    -Dvalgrind=disabled \
    -Dselinux=false \
    -Dshader-cache=enabled \
    -Dshader-cache-max-size=256M \
    -Dbuild-tests=false \
    -Dcpp_rtti=false \
    "$@"
}

echo "[gpu] 4/5 building Mesa: Venus, Zink, EGL, GLESv2, and the software driver (offline)..."
setup_mesa "$MESA_BUILD" \
  -Dvulkan-drivers=virtio -Dgallium-drivers=zink -Degl=enabled -Dgles2=enabled -Dllvm=disabled
# The software driver is a library of its own, so that LLVM is in no program
# that draws with a GPU.
setup_mesa "$MESA_SOFTWARE_BUILD" \
  -Dvulkan-drivers=swrast -Dgallium-drivers=llvmpipe -Degl=disabled -Dgles2=disabled \
  -Dllvm=enabled -Dllvm-orcjit=true
ninja -C "$MESA_BUILD"
ninja -C "$MESA_SOFTWARE_BUILD" src/gallium/targets/lavapipe/libvulkan_lvp.so

echo "[gpu] 5/5 installing libraries, building libvulkan.so.1 & gpu-e2e-test..."
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"
DESTDIR="$OUT_DIR" meson install -C "$MESA_BUILD" --no-rebuild >/dev/null
cp "$MESA_SOFTWARE_BUILD/src/gallium/targets/lavapipe/libvulkan_lvp.so" "$OUT_DIR/usr/local/lib/"

"$LLVM_BIN/clang" --target=x86_64-unknown-silica \
  --sysroot="$SYSROOT" \
  -march=x86-64-v3 -O2 -fPIC -fvisibility=hidden -shared \
  -Wl,-soname,libvulkan.so.1 -Wl,--no-undefined -fuse-ld=lld \
  "$GPU_DIR/src/vulkan_loader/vulkan_loader_silica.c" \
  -lc "$SYSROOT/lib/ld-silica.so" \
  -o "$OUT_DIR/usr/local/lib/libvulkan.so.1"
ln -sf libvulkan.so.1 "$OUT_DIR/usr/local/lib/libvulkan.so"

"$LLVM_BIN/clang" --target=x86_64-unknown-silica \
  --sysroot="$SYSROOT" \
  -march=x86-64-v3 -O2 -fPIE -pie -fuse-ld=lld \
  -I "$OUT_DIR/usr/local/include" \
  -L "$OUT_DIR/usr/local/lib" \
  "$GPU_DIR/tests/gpu_e2e_test.c" \
  -lEGL -lGLESv2 \
  -o "$OUT_DIR/gpu-e2e-test"

for f in "$OUT_DIR/usr/local/lib/"*.so* "$OUT_DIR/gpu-e2e-test"; do
  [ -f "$f" ] && [ ! -L "$f" ] && "$LLVM_BIN/llvm-strip" --strip-unneeded "$f"
done

if [ "$BUNDLE" = 1 ]; then
  PKGMAKE=""
  for cand in "$WS/target/host-tools/release/pkgmake" "$WS/target/host-tools/debug/pkgmake"; do
    if [ -x "$cand" ]; then
      PKGMAKE="$cand"
      break
    fi
  done
  SEED="${SILICA_BOOT_SEED:-$WS/target/keys/boot.seed}"
  if [ -x "$PKGMAKE" ] && [ -f "$SEED" ]; then
    BUNDLE_DIR="$WS/target/bundles/silica-gpu.pkg"
    STAGE="$BUILD_ROOT/bundle-stage"
    rm -rf "$STAGE" "$BUNDLE_DIR"
    mkdir -p "$STAGE" "$BUNDLE_DIR/files"
    cp "$OUT_DIR/usr/local/lib/libvulkan.so.1" "$STAGE/libvulkan.so.1"
    cp "$OUT_DIR/usr/local/lib/libvulkan_silica.so" "$STAGE/libvulkan_silica.so"
    cp "$OUT_DIR/usr/local/lib/libvulkan_lvp.so" "$STAGE/libvulkan_lvp.so"
    cp "$OUT_DIR/usr/local/lib/libEGL.so.1.0.0" "$STAGE/libEGL.so.1"
    cp "$OUT_DIR/usr/local/lib/libGLESv2.so.2.0.0" "$STAGE/libGLESv2.so.2"
    cp "$OUT_DIR/usr/local/lib/libgallium-25.3.6.so" "$STAGE/libgallium-25.3.6.so"
    cp -a "$STAGE/." "$BUNDLE_DIR/files/"
    "$PKGMAKE" keys "$SEED" "$BUNDLE_DIR/pkg.keys"
    "$PKGMAKE" bundle "$SEED" silica-gpu "$STAGE" "$BUNDLE_DIR/manifest" "$BUNDLE_DIR/sig"
    echo "[gpu] signed pkgstore bundle written to $BUNDLE_DIR"
  else
    echo "warning: skipping --bundle (pkgmake or boot.seed not built yet)" >&2
  fi
fi

echo "[gpu] done -> $OUT_DIR/usr/local/lib"
ls -lh "$OUT_DIR/usr/local/lib/"
