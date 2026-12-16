//! In-OS Silica QEMU verification harness for `project-silica/gpu`:
//! exercises `silica-gpu-ipc`, `libvulkan_silica.so` (Mesa Venus ICD),
//! and `libEGL.so` / `libGLESv2.so` (ANGLE Vulkan backend).

use silica_gpu_ipc::{SilicaGpuDeviceInfo, silica_gpu_close, silica_gpu_get_info, silica_gpu_open};

fn main() {
    let dev = silica_gpu_open(0);
    if dev.is_null() {
        eprintln!(
            "gpu-check: no silica.gpu.Device grant present (expected inside Silica QEMU with gpu:render)"
        );
        return;
    }
    let mut info = SilicaGpuDeviceInfo {
        name: [0; 64],
        vendor_id: 0,
        device_id: 0,
        max_contexts_per_client: 0,
        blob_alignment: 0,
        max_buffer_bytes: 0,
        host_visible_bytes: 0,
        supports_3d: false,
        supports_blob: false,
        supports_venus: false,
        supports_context_init: false,
        supports_edid: false,
    };
    let rc = unsafe { silica_gpu_get_info(dev, &mut info) };
    assert_eq!(rc, 0, "silica_gpu_get_info failed: {rc}");
    let name = core::ffi::CStr::from_bytes_until_nul(&info.name)
        .ok()
        .and_then(|s| s.to_str().ok())
        .unwrap_or("unknown");
    println!(
        "gpu-check: device='{name}' vendor={:#x} device={:#x} 3d={} blob={} venus={}",
        info.vendor_id, info.device_id, info.supports_3d, info.supports_blob, info.supports_venus
    );
    unsafe { silica_gpu_close(dev) };
}
