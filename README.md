# Silica Hardware GPU Userspace Stack (`project-silica/gpu`)

Capability-native hardware Vulkan 1.3 and OpenGL ES 3.0 / 3.2 shared-library stack for Silica OS — zero Linux DRM, zero `/dev/dri`, zero ioctls, zero DMA-BUF file descriptors.

## Architecture

| Artifact | Role |
| --- | --- |
| `libsilica_gpu_ipc.a` | Pure-Rust C-ABI client (`include/silica_gpu_ipc.h`) speaking `silica.gpu.{Device,Context,Buffer,Fence}` and `silica.ui.Surface::attach_gpu_buffer` over kernel `Endpoint` / `Frame` / `Notification` capabilities. |
| `libvulkan_silica.so` | Upstream Mesa 25.3.6 **Venus Vulkan 1.3 ICD** with native Silica winsys (`src/venus/vn_renderer_silica.c`), communicating directly with Silica's isolated `virtio-gpu` 3D/Venus driver. |
| `libvulkan.so.1` | Capability-native Silica Vulkan 1.3 loader (`src/vulkan_loader/vulkan_loader_silica.c`): opens `libvulkan_silica.so` strictly through the process's capability-scoped `rtld` (`SLOT_LOADER`) without scanning ambient filesystem paths. |
| `libgallium-25.3.6.so` | Upstream Mesa 25.3.6 **Zink** OpenGL ES 3.2 -> Vulkan Gallium driver running over `libvulkan.so.1`. |
| `libEGL.so.1` & `libGLESv2.so.2` | Upstream Mesa **EGL 1.5** (native Silica surfaceless/Zink default) and **OpenGL ES 3.0 / 3.2** libraries for hardware-accelerated Servo WebRender and WebGL 1 & 2. |

## Security & Resource Model

- **Zero ambient authority:** GPU access is granted exclusively through `AppCap::GpuRender` (`gpu:render` -> `SLOT_GPU`) and shared library loading strictly through `libs = ["silica-runtime", "silica-gpu"]` (`SLOT_LOADER`).
- **Holder-paid memory (Move #3):** Guest/host-visible Venus rings and blob allocations are backed by caller-allocated `Frame` capabilities lent into `virtio-gpu`'s IOMMU domain, enforced against per-client `mem_budget_bytes`.
- **O(1) live revocation (Move #2):** Revoking a client's `gpu:render` grant triggers `CapNotice` in `virtio-gpu`, tearing down its contexts/buffers/fences immediately without affecting the compositor or other apps.
- **Zero idle wakeups:** Hardware GPU fence waits block directly on kernel `Notification` objects (`silica.gpu.Fence::wait`), never polling.

## Building from Docs

Prerequisites:
1. Clone the repository in a workspace of `project-silica/workshop` (`dev sync gpu`), with the compiler for Silica in `../target/llvm-silica`, `../target/sysroot-amd64-projectsilica-silica` and the toolchain `silica-native`. `SILICA_CARGO` names the cargo that builds for Silica with it.
2. Initialize the pinned Mesa 25.3.6 submodule: `git submodule update --init --depth 1 third_party/mesa`.
3. Ensure Python 3 has `mako`, `pyyaml`, and `packaging` (for Meson codegen).
4. For signing, use the workshop key created by the first image build or set
   `SILICA_BOOT_SEED` to an existing private seed file, and name `pkgmake` in
   `SILICA_PKGMAKE`. Replacing an existing
   bundle uses GNU coreutils `mv --exchange` on the same filesystem.

The builder exports the recorded Mesa commit to a fresh directory, then
applies Silica's patches there. It checks the submodule revision and leaves
local edits and untracked files out of the build. Use `./tools/build.sh`
without `--bundle` to build the test binaries without signing.

### Host Unit Tests
```sh
cargo test --locked --offline
```

`dev test gpu` runs these and everything else a change must hold, and builds the
crates for Silica. Mesa itself is built by `tools/build.sh` only.

### Offline Cross-Build & Signed `pkgstore` Bundle (`amd64-projectsilica-silica`)
```sh
SILICA_CARGO=<cargo for Silica> SILICA_PKGMAKE=<pkgmake> ./tools/build.sh --bundle
```
Outputs stripped shared libraries (`libvulkan.so.1`, `libvulkan_silica.so`, `libEGL.so.1`, `libGLESv2.so.2`, `libgallium-25.3.6.so`), headers, and `gpu-e2e-test` to `../target/gpu-dist/` and the signed `pkgstore` bundle to `../target/bundles/silica-gpu.pkg/`.

### Live In-OS QEMU Venus Verification
```sh
cd .. && ./tools/test.sh --guest virtio_gpu_venus --guest gpu_e2e --fresh
```
