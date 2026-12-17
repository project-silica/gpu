//! Capability-native C-ABI client library for Silica OS `silica.gpu.{Device,Context,Buffer,Fence}`
//! and `silica.ui.Surface::attach_gpu_buffer`.
//!
//! Exposes a clean C ABI (`include/silica_gpu_ipc.h`) consumed directly by Mesa Venus
//! (`vn_renderer_silica.c`) and ANGLE Vulkan (`DisplayVkSilica.cpp`) — zero Linux DRM,
//! zero `/dev/dri`, zero ioctls, zero DMA-BUF file descriptors.

#![allow(unexpected_cfgs, clippy::missing_safety_doc, clippy::boxed_local)]

use core::ffi::{c_char, c_int, c_void};
use core::ptr;
use core::slice;
#[cfg(target_os = "silica")]
use silica_pkg::app::SLOT_GPU;
#[cfg(target_os = "silica")]
use std::sync::Mutex;

pub const SILICA_GPU_OK: c_int = 0;
pub const SILICA_GPU_ERR_INVALID: c_int = -22;
pub const SILICA_GPU_ERR_NOMEM: c_int = -12;
pub const SILICA_GPU_ERR_REFUSED: c_int = -13;
pub const SILICA_GPU_ERR_IO: c_int = -5;
pub const SILICA_GPU_ERR_UNSUPPORTED: c_int = -95;
pub const SILICA_GPU_ERR_TIMEOUT: c_int = -110;

pub const SILICA_GPU_BLOB_MEM_GUEST: u32 = 1;
pub const SILICA_GPU_BLOB_MEM_HOST3D: u32 = 2;
pub const SILICA_GPU_BLOB_MEM_HOST3D_GUEST: u32 = 3;
pub const SILICA_GPU_BLOB_FLAG_MAPPABLE: u32 = 0x1;

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct SilicaGpuDeviceInfo {
    pub name: [u8; 64],
    pub vendor_id: u32,
    pub device_id: u32,
    pub max_contexts_per_client: u32,
    pub blob_alignment: u32,
    pub max_buffer_bytes: u64,
    pub host_visible_bytes: u64,
    pub supports_3d: bool,
    pub supports_blob: bool,
    pub supports_venus: bool,
    pub supports_context_init: bool,
    pub supports_edid: bool,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct SilicaGpuCapsetInfo {
    pub capset_id: u32,
    pub max_version: u32,
    pub max_size: u32,
}

/// Power-of-two Frame size order (`bits >= 12`) large enough to hold `size` bytes.
pub fn frame_bits_for_size(size: u64) -> Option<u8> {
    if size == 0 || size > (1u64 << 32) {
        return None;
    }
    let rounded = size.max(4096).next_power_of_two();
    Some(rounded.trailing_zeros() as u8)
}

#[cfg(target_os = "silica")]
mod imp {
    use super::*;
    use silica_native::{
        CapHandle, NativeChannel, ObjectType, OwnedMem, OwnedObject, PeerMem, WaitMode, grant_slot,
        rights, wait_notification,
    };
    use silica_protocols::gpu::buffer as gpu_buf;
    use silica_protocols::gpu::context as gpu_ctx;
    use silica_protocols::gpu::device as gpu_dev;
    use silica_protocols::gpu::fence as gpu_fence;
    use silica_protocols::ui::surface as ui_surf;

    pub struct SilicaGpuDevice {
        pub client: Mutex<gpu_dev::Client<NativeChannel, CapHandle>>,
    }

    pub struct SilicaGpuCtx {
        pub client: Mutex<gpu_ctx::Client<NativeChannel, CapHandle>>,
        pub cmd_mem: Mutex<OwnedMem>,
    }

    pub struct SilicaGpuBuf {
        pub client: Mutex<gpu_buf::Client<NativeChannel, CapHandle>>,
        pub res_id: u32,
        pub size: u64,
        pub backing: Option<OwnedMem>,
        pub peer_map: Option<PeerMem>,
    }

    pub struct SilicaGpuFence {
        pub client: Mutex<gpu_fence::Client<NativeChannel, CapHandle>>,
    }

    pub fn open_device(cap_slot: u64) -> Option<Box<SilicaGpuDevice>> {
        let slot = if cap_slot == 0 {
            grant_slot(SLOT_GPU)
        } else {
            cap_slot
        };
        let cap = CapHandle::derive(slot, rights::WRITE | rights::GRANT, 0)?;
        let client = gpu_dev::Client::from(NativeChannel::owned(cap));
        Some(Box::new(SilicaGpuDevice {
            client: Mutex::new(client),
        }))
    }

    pub fn get_info(dev: &SilicaGpuDevice, out: &mut SilicaGpuDeviceInfo) -> c_int {
        let mut guard = match dev.client.lock() {
            Ok(g) => g,
            Err(_) => return SILICA_GPU_ERR_IO,
        };
        let rep = match guard.info() {
            Ok(r) => r,
            Err(_) => return SILICA_GPU_ERR_IO,
        };
        out.name.fill(0);
        let nb = rep.info.name.as_bytes();
        let copy = nb.len().min(out.name.len() - 1);
        out.name[..copy].copy_from_slice(&nb[..copy]);
        out.vendor_id = rep.info.vendor_id;
        out.device_id = rep.info.device_id;
        out.max_contexts_per_client = rep.info.max_contexts_per_client;
        out.blob_alignment = rep.info.blob_alignment;
        out.max_buffer_bytes = rep.info.max_buffer_bytes;
        out.host_visible_bytes = rep.info.host_visible_bytes;
        out.supports_3d = rep.info.supports_3d;
        out.supports_blob = rep.info.supports_blob;
        out.supports_venus = rep.info.supports_venus;
        out.supports_context_init = rep.info.supports_context_init;
        out.supports_edid = rep.info.supports_edid;
        SILICA_GPU_OK
    }

    pub fn get_capsets(
        dev: &SilicaGpuDevice,
        out: &mut [SilicaGpuCapsetInfo],
    ) -> Result<usize, c_int> {
        let mut guard = dev.client.lock().map_err(|_| SILICA_GPU_ERR_IO)?;
        let rep = guard.capsets().map_err(|_| SILICA_GPU_ERR_IO)?;
        let mut n = 0usize;
        for cs in rep.capsets.iter() {
            if n < out.len() {
                out[n] = SilicaGpuCapsetInfo {
                    capset_id: cs.capset_id,
                    max_version: cs.max_version,
                    max_size: cs.max_size,
                };
            }
            n += 1;
        }
        Ok(n)
    }

    pub fn get_capset(
        dev: &SilicaGpuDevice,
        capset_id: u32,
        ver: u32,
        dst: &mut [u8],
    ) -> Result<usize, c_int> {
        let mut guard = dev.client.lock().map_err(|_| SILICA_GPU_ERR_IO)?;
        let rep = guard
            .get_capset(capset_id, ver)
            .map_err(|_| SILICA_GPU_ERR_IO)?;
        let take = rep.data.len().min(dst.len());
        dst[..take].copy_from_slice(&rep.data[..take]);
        Ok(rep.data.len())
    }

    pub fn ctx_create(
        dev: &SilicaGpuDevice,
        capset_id: u32,
        flags: u32,
        name: &str,
    ) -> Option<Box<SilicaGpuCtx>> {
        let mut guard = dev.client.lock().ok()?;
        let rep = guard.create_context(capset_id, flags, name).ok()?;
        // 256 KiB reusable caller-paid command submission Frame (`2^18`).
        let cmd_mem = OwnedMem::new(18)?;
        let client = gpu_ctx::Client::from(NativeChannel::owned(rep.context));
        Some(Box::new(SilicaGpuCtx {
            client: Mutex::new(client),
            cmd_mem: Mutex::new(cmd_mem),
        }))
    }

    pub fn ctx_create_blob(
        ctx: &SilicaGpuCtx,
        size: u64,
        blob_id: u64,
        blob_mem: u32,
        blob_flags: u32,
    ) -> Result<Box<SilicaGpuBuf>, c_int> {
        let bm = match blob_mem {
            SILICA_GPU_BLOB_MEM_GUEST => gpu_ctx::BlobMem::Guest,
            SILICA_GPU_BLOB_MEM_HOST3D => gpu_ctx::BlobMem::Host3d,
            SILICA_GPU_BLOB_MEM_HOST3D_GUEST => gpu_ctx::BlobMem::Host3dGuest,
            _ => return Err(SILICA_GPU_ERR_INVALID),
        };
        let needs_backing = matches!(bm, gpu_ctx::BlobMem::Guest | gpu_ctx::BlobMem::Host3dGuest);
        let (backing, cap_opt) = if needs_backing {
            let bits = frame_bits_for_size(size).ok_or(SILICA_GPU_ERR_INVALID)?;
            let mem = OwnedMem::new(bits).ok_or(SILICA_GPU_ERR_NOMEM)?;
            let cap = mem.derive_frame(true).ok_or(SILICA_GPU_ERR_NOMEM)?;
            (Some(mem), Some(cap))
        } else {
            (None, None)
        };
        let mut guard = ctx.client.lock().map_err(|_| SILICA_GPU_ERR_IO)?;
        let rep = guard
            .create_blob(size, blob_id, bm, blob_flags, cap_opt)
            .map_err(|_| SILICA_GPU_ERR_IO)?;
        drop(guard);
        let mut client = gpu_buf::Client::from(NativeChannel::owned(rep.buffer));
        let peer_map = if matches!(bm, gpu_ctx::BlobMem::Host3d)
            && (blob_flags & SILICA_GPU_BLOB_FLAG_MAPPABLE) != 0
        {
            let mrep = client.map().map_err(|_| SILICA_GPU_ERR_IO)?;
            let mapped = PeerMem::map(mrep.frame, true).ok_or(SILICA_GPU_ERR_NOMEM)?;
            Some(mapped)
        } else {
            None
        };
        Ok(Box::new(SilicaGpuBuf {
            client: Mutex::new(client),
            res_id: rep.res_id,
            size,
            backing,
            peer_map,
        }))
    }

    pub fn ctx_submit_3d(
        ctx: &SilicaGpuCtx,
        cmd_bytes: &[u8],
        ring_idx: u8,
        want_fence: bool,
    ) -> Result<(Option<Box<SilicaGpuFence>>, u64), c_int> {
        let cmd_mem = ctx.cmd_mem.lock().map_err(|_| SILICA_GPU_ERR_IO)?;
        if cmd_bytes.is_empty() || cmd_bytes.len() > cmd_mem.len() {
            return Err(SILICA_GPU_ERR_INVALID);
        }
        unsafe {
            ptr::copy_nonoverlapping(cmd_bytes.as_ptr(), cmd_mem.as_mut_ptr(), cmd_bytes.len());
        }
        let frame_cap = cmd_mem.derive_frame(false).ok_or(SILICA_GPU_ERR_NOMEM)?;
        let mut guard = ctx.client.lock().map_err(|_| SILICA_GPU_ERR_IO)?;
        let rep = guard
            .submit_3d(
                frame_cap,
                0,
                cmd_bytes.len() as u32,
                ring_idx,
                want_fence,
                None,
            )
            .map_err(|_| SILICA_GPU_ERR_IO)?;
        let fence = rep.fence.map(|f| {
            Box::new(SilicaGpuFence {
                client: Mutex::new(gpu_fence::Client::from(NativeChannel::owned(f))),
            })
        });
        Ok((fence, rep.fence_seq))
    }

    pub fn ctx_completed_fence(ctx: &SilicaGpuCtx, ring_idx: u8) -> Result<u64, c_int> {
        let mut guard = ctx.client.lock().map_err(|_| SILICA_GPU_ERR_IO)?;
        guard
            .completed_fence(ring_idx)
            .map(|r| r.seq)
            .map_err(|_| SILICA_GPU_ERR_IO)
    }

    pub fn fence_wait(fence: &SilicaGpuFence, timeout_ns: u64) -> c_int {
        let note = match OwnedObject::new(ObjectType::Notification, 0) {
            Some(n) => n,
            None => return SILICA_GPU_ERR_NOMEM,
        };
        let note_cap = match note.derive(rights::WRITE, 1) {
            Some(c) => c,
            None => return SILICA_GPU_ERR_NOMEM,
        };
        let already = {
            let mut guard = match fence.client.lock() {
                Ok(g) => g,
                Err(_) => return SILICA_GPU_ERR_IO,
            };
            match guard.signal_on(note_cap) {
                Ok(r) => r.already_signaled,
                Err(_) => return SILICA_GPU_ERR_IO,
            }
        };
        if already {
            return SILICA_GPU_OK;
        }
        let mode = if timeout_ns == 0 {
            WaitMode::Forever
        } else {
            WaitMode::TimeoutNs(timeout_ns)
        };
        match wait_notification(note.slot(), mode) {
            Some(bits) if bits != 0 => SILICA_GPU_OK,
            _ => SILICA_GPU_ERR_TIMEOUT,
        }
    }

    pub fn buf_export(
        buf: &SilicaGpuBuf,
        width: u32,
        height: u32,
        stride_bytes: u32,
        format: u32,
    ) -> Result<u64, c_int> {
        let mut guard = buf.client.lock().map_err(|_| SILICA_GPU_ERR_IO)?;
        guard
            .export(width, height, stride_bytes, format)
            .map(|r| r.shared.into_raw())
            .map_err(|_| SILICA_GPU_ERR_IO)
    }

    pub fn cap_release(slot: u64) {
        drop(CapHandle::from_raw(slot));
    }

    pub fn buf_export_to_surface(
        buf: &SilicaGpuBuf,
        surface_cap_slot: u64,
        width: u32,
        height: u32,
        stride_bytes: u32,
        format: u32,
        slot: u32,
    ) -> c_int {
        let shared = match buf_export(buf, width, height, stride_bytes, format) {
            Ok(slot) => CapHandle::from_raw(slot),
            Err(rc) => return rc,
        };
        let Some(surf_cap) = CapHandle::derive(surface_cap_slot, rights::WRITE | rights::GRANT, 0)
        else {
            return SILICA_GPU_ERR_INVALID;
        };
        let mut surf =
            ui_surf::Client::<NativeChannel, CapHandle>::from(NativeChannel::owned(surf_cap));
        match surf.attach_gpu_buffer(shared, width, height, stride_bytes, format, slot) {
            Ok(_) => SILICA_GPU_OK,
            Err(_) => SILICA_GPU_ERR_IO,
        }
    }

    pub fn buf_map_ptr(buf: &SilicaGpuBuf) -> *mut c_void {
        if let Some(ref pm) = buf.peer_map {
            return pm.as_mut_ptr() as *mut c_void;
        }
        buf.backing
            .as_ref()
            .map_or(ptr::null_mut(), |m| m.as_mut_ptr() as *mut c_void)
    }

    pub fn buf_destroy(mut buf: Box<SilicaGpuBuf>) {
        // Drop CPU mapping BEFORE telling virtio-gpu to revoke/unmap the SHM sub-Frame.
        buf.peer_map = None;
        if let Ok(mut guard) = buf.client.lock() {
            let _ = guard.destroy();
        }
    }

    pub fn ctx_destroy(ctx: Box<SilicaGpuCtx>) {
        if let Ok(mut guard) = ctx.client.lock() {
            let _ = guard.destroy();
        }
    }

    pub fn fence_destroy(fence: Box<SilicaGpuFence>) {
        if let Ok(mut guard) = fence.client.lock() {
            let _ = guard.destroy();
        }
    }
}

#[cfg(not(target_os = "silica"))]
mod imp {
    use super::*;

    pub struct SilicaGpuDevice;
    pub struct SilicaGpuCtx;
    pub struct SilicaGpuBuf {
        pub res_id: u32,
        pub size: u64,
    }
    pub struct SilicaGpuFence;

    pub fn open_device(_cap_slot: u64) -> Option<Box<SilicaGpuDevice>> {
        None
    }
    pub fn get_info(_dev: &SilicaGpuDevice, _out: &mut SilicaGpuDeviceInfo) -> c_int {
        SILICA_GPU_ERR_UNSUPPORTED
    }
    pub fn get_capsets(
        _dev: &SilicaGpuDevice,
        _out: &mut [SilicaGpuCapsetInfo],
    ) -> Result<usize, c_int> {
        Err(SILICA_GPU_ERR_UNSUPPORTED)
    }
    pub fn get_capset(
        _dev: &SilicaGpuDevice,
        _capset_id: u32,
        _ver: u32,
        _dst: &mut [u8],
    ) -> Result<usize, c_int> {
        Err(SILICA_GPU_ERR_UNSUPPORTED)
    }
    pub fn ctx_create(
        _dev: &SilicaGpuDevice,
        _capset_id: u32,
        _flags: u32,
        _name: &str,
    ) -> Option<Box<SilicaGpuCtx>> {
        None
    }
    pub fn ctx_create_blob(
        _ctx: &SilicaGpuCtx,
        _size: u64,
        _blob_id: u64,
        _blob_mem: u32,
        _blob_flags: u32,
    ) -> Result<Box<SilicaGpuBuf>, c_int> {
        Err(SILICA_GPU_ERR_UNSUPPORTED)
    }
    pub fn ctx_submit_3d(
        _ctx: &SilicaGpuCtx,
        _cmd_bytes: &[u8],
        _ring_idx: u8,
        _want_fence: bool,
    ) -> Result<(Option<Box<SilicaGpuFence>>, u64), c_int> {
        Err(SILICA_GPU_ERR_UNSUPPORTED)
    }
    pub fn ctx_completed_fence(_ctx: &SilicaGpuCtx, _ring_idx: u8) -> Result<u64, c_int> {
        Err(SILICA_GPU_ERR_UNSUPPORTED)
    }
    pub fn fence_wait(_fence: &SilicaGpuFence, _timeout_ns: u64) -> c_int {
        SILICA_GPU_ERR_UNSUPPORTED
    }
    pub fn buf_export(
        _buf: &SilicaGpuBuf,
        _width: u32,
        _height: u32,
        _stride_bytes: u32,
        _format: u32,
    ) -> Result<u64, c_int> {
        Err(SILICA_GPU_ERR_UNSUPPORTED)
    }
    pub fn cap_release(_slot: u64) {}
    pub fn buf_export_to_surface(
        _buf: &SilicaGpuBuf,
        _surface_cap_slot: u64,
        _width: u32,
        _height: u32,
        _stride_bytes: u32,
        _format: u32,
        _slot: u32,
    ) -> c_int {
        SILICA_GPU_ERR_UNSUPPORTED
    }
    pub fn buf_map_ptr(_buf: &SilicaGpuBuf) -> *mut c_void {
        ptr::null_mut()
    }
    pub fn buf_destroy(_buf: Box<SilicaGpuBuf>) {}
    pub fn ctx_destroy(_ctx: Box<SilicaGpuCtx>) {}
    pub fn fence_destroy(_fence: Box<SilicaGpuFence>) {}
}

pub use imp::{SilicaGpuBuf, SilicaGpuCtx, SilicaGpuDevice, SilicaGpuFence};

#[unsafe(no_mangle)]
pub extern "C" fn silica_gpu_open(cap_slot: u64) -> *mut SilicaGpuDevice {
    match imp::open_device(cap_slot) {
        Some(b) => Box::into_raw(b),
        None => ptr::null_mut(),
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_close(dev: *mut SilicaGpuDevice) {
    if !dev.is_null() {
        drop(unsafe { Box::from_raw(dev) });
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_get_info(
    dev: *mut SilicaGpuDevice,
    out_info: *mut SilicaGpuDeviceInfo,
) -> c_int {
    if dev.is_null() || out_info.is_null() {
        return SILICA_GPU_ERR_INVALID;
    }
    imp::get_info(unsafe { &*dev }, unsafe { &mut *out_info })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_get_capsets(
    dev: *mut SilicaGpuDevice,
    out_list: *mut SilicaGpuCapsetInfo,
    cap: usize,
    out_count: *mut usize,
) -> c_int {
    if dev.is_null() || out_count.is_null() || (cap > 0 && out_list.is_null()) {
        return SILICA_GPU_ERR_INVALID;
    }
    let slice = if cap == 0 {
        &mut []
    } else {
        unsafe { slice::from_raw_parts_mut(out_list, cap) }
    };
    match imp::get_capsets(unsafe { &*dev }, slice) {
        Ok(n) => {
            unsafe { *out_count = n };
            SILICA_GPU_OK
        }
        Err(e) => e,
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_get_capset(
    dev: *mut SilicaGpuDevice,
    capset_id: u32,
    capset_version: u32,
    out_buf: *mut c_void,
    cap: usize,
    out_len: *mut usize,
) -> c_int {
    if dev.is_null() || out_len.is_null() || (cap > 0 && out_buf.is_null()) {
        return SILICA_GPU_ERR_INVALID;
    }
    let dst = if cap == 0 {
        &mut []
    } else {
        unsafe { slice::from_raw_parts_mut(out_buf as *mut u8, cap) }
    };
    match imp::get_capset(unsafe { &*dev }, capset_id, capset_version, dst) {
        Ok(n) => {
            unsafe { *out_len = n };
            SILICA_GPU_OK
        }
        Err(e) => e,
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_ctx_create(
    dev: *mut SilicaGpuDevice,
    capset_id: u32,
    flags: u32,
    name: *const c_char,
) -> *mut SilicaGpuCtx {
    if dev.is_null() {
        return ptr::null_mut();
    }
    let name_str = if name.is_null() {
        "silica-gpu"
    } else {
        unsafe { core::ffi::CStr::from_ptr(name) }
            .to_str()
            .unwrap_or("silica-gpu")
    };
    match imp::ctx_create(unsafe { &*dev }, capset_id, flags, name_str) {
        Some(c) => Box::into_raw(c),
        None => ptr::null_mut(),
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_ctx_destroy(ctx: *mut SilicaGpuCtx) {
    if !ctx.is_null() {
        imp::ctx_destroy(unsafe { Box::from_raw(ctx) });
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_ctx_create_blob(
    ctx: *mut SilicaGpuCtx,
    size: u64,
    blob_id: u64,
    blob_mem: u32,
    blob_flags: u32,
    out_buf: *mut *mut SilicaGpuBuf,
    out_res_id: *mut u32,
    out_map_ptr: *mut *mut c_void,
) -> c_int {
    if ctx.is_null() || out_buf.is_null() {
        return SILICA_GPU_ERR_INVALID;
    }
    match imp::ctx_create_blob(unsafe { &*ctx }, size, blob_id, blob_mem, blob_flags) {
        Ok(b) => {
            if !out_res_id.is_null() {
                unsafe { *out_res_id = b.res_id };
            }
            if !out_map_ptr.is_null() {
                unsafe { *out_map_ptr = imp::buf_map_ptr(&b) };
            }
            unsafe { *out_buf = Box::into_raw(b) };
            SILICA_GPU_OK
        }
        Err(e) => e,
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_ctx_submit_3d(
    ctx: *mut SilicaGpuCtx,
    cmd_data: *const c_void,
    cmd_len: u32,
    ring_idx: u8,
    want_fence: bool,
    out_fence: *mut *mut SilicaGpuFence,
    out_fence_seq: *mut u64,
) -> c_int {
    if ctx.is_null() || cmd_data.is_null() || cmd_len == 0 {
        return SILICA_GPU_ERR_INVALID;
    }
    let bytes = unsafe { slice::from_raw_parts(cmd_data as *const u8, cmd_len as usize) };
    match imp::ctx_submit_3d(unsafe { &*ctx }, bytes, ring_idx, want_fence) {
        Ok((fence_opt, seq)) => {
            if !out_fence_seq.is_null() {
                unsafe { *out_fence_seq = seq };
            }
            if !out_fence.is_null() {
                unsafe {
                    *out_fence = match fence_opt {
                        Some(f) => Box::into_raw(f),
                        None => ptr::null_mut(),
                    };
                }
            }
            SILICA_GPU_OK
        }
        Err(e) => e,
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_ctx_completed_fence(
    ctx: *mut SilicaGpuCtx,
    ring_idx: u8,
    out_seq: *mut u64,
) -> c_int {
    if ctx.is_null() || out_seq.is_null() {
        return SILICA_GPU_ERR_INVALID;
    }
    match imp::ctx_completed_fence(unsafe { &*ctx }, ring_idx) {
        Ok(seq) => {
            unsafe { *out_seq = seq };
            SILICA_GPU_OK
        }
        Err(e) => e,
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_fence_wait(
    fence: *mut SilicaGpuFence,
    timeout_ns: u64,
) -> c_int {
    if fence.is_null() {
        return SILICA_GPU_ERR_INVALID;
    }
    imp::fence_wait(unsafe { &*fence }, timeout_ns)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_fence_destroy(fence: *mut SilicaGpuFence) {
    if !fence.is_null() {
        imp::fence_destroy(unsafe { Box::from_raw(fence) });
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_buf_export_to_surface(
    buf: *mut SilicaGpuBuf,
    surface_cap_slot: u64,
    width: u32,
    height: u32,
    stride_bytes: u32,
    format: u32,
    slot: u32,
) -> c_int {
    if buf.is_null() {
        return SILICA_GPU_ERR_INVALID;
    }
    imp::buf_export_to_surface(
        unsafe { &*buf },
        surface_cap_slot,
        width,
        height,
        stride_bytes,
        format,
        slot,
    )
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_buf_export(
    buf: *mut SilicaGpuBuf,
    width: u32,
    height: u32,
    stride_bytes: u32,
    format: u32,
    out_cap_slot: *mut u64,
) -> c_int {
    if buf.is_null() || out_cap_slot.is_null() {
        return SILICA_GPU_ERR_INVALID;
    }
    match imp::buf_export(unsafe { &*buf }, width, height, stride_bytes, format) {
        Ok(slot) => {
            unsafe { *out_cap_slot = slot };
            SILICA_GPU_OK
        }
        Err(rc) => rc,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn silica_gpu_cap_release(cap_slot: u64) {
    if cap_slot != 0 {
        imp::cap_release(cap_slot);
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_buf_res_id(buf: *const SilicaGpuBuf) -> u32 {
    if buf.is_null() {
        0
    } else {
        unsafe { (*buf).res_id }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_buf_map_ptr(buf: *const SilicaGpuBuf) -> *mut c_void {
    if buf.is_null() {
        ptr::null_mut()
    } else {
        imp::buf_map_ptr(unsafe { &*buf })
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_buf_size(buf: *const SilicaGpuBuf) -> u64 {
    if buf.is_null() {
        0
    } else {
        unsafe { (*buf).size }
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn silica_gpu_buf_destroy(buf: *mut SilicaGpuBuf) {
    if !buf.is_null() {
        imp::buf_destroy(unsafe { Box::from_raw(buf) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn frame_bits_rounds_safely() {
        assert_eq!(frame_bits_for_size(0), None);
        assert_eq!(frame_bits_for_size(1), Some(12));
        assert_eq!(frame_bits_for_size(4096), Some(12));
        assert_eq!(frame_bits_for_size(4097), Some(13));
        assert_eq!(frame_bits_for_size(256 * 1024), Some(18));
        assert_eq!(frame_bits_for_size(1u64 << 33), None);
    }

    #[test]
    fn null_pointers_fail_closed() {
        unsafe {
            assert_eq!(
                silica_gpu_get_info(ptr::null_mut(), ptr::null_mut()),
                SILICA_GPU_ERR_INVALID
            );
            assert_eq!(
                silica_gpu_fence_wait(ptr::null_mut(), 0),
                SILICA_GPU_ERR_INVALID
            );
            assert_eq!(silica_gpu_buf_res_id(ptr::null()), 0);
            assert_eq!(silica_gpu_buf_size(ptr::null()), 0);
        }
    }
}
