use silica_gpu_ipc::{SilicaGpuDeviceInfo, get_info, open_device};

fn main() {
    let Some(dev) = open_device(0) else {
        eprintln!(
            "gpu-check: no silica.gpu.Device grant present (expected inside Silica QEMU with gpu:render)"
        );
        return;
    };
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
    let rc = get_info(&dev, &mut info);
    assert_eq!(rc, 0, "get_info failed: {rc}");
    let name = core::ffi::CStr::from_bytes_until_nul(&info.name)
        .ok()
        .and_then(|s| s.to_str().ok())
        .unwrap_or("unknown");
    println!(
        "gpu-check: device='{name}' vendor={:#x} device={:#x} 3d={} blob={} venus={}",
        info.vendor_id, info.device_id, info.supports_3d, info.supports_blob, info.supports_venus
    );
}
