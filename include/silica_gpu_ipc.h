/*
 * Capability-native C ABI client for Silica OS `silica.gpu.{Device,Context,Buffer,Fence}`
 * and `silica.ui.Surface::attach_gpu_buffer`.
 *
 * Used by Mesa Venus (`vn_renderer_silica.c`) and ANGLE Vulkan (`DisplayVkSilica.cpp`)
 * with zero Linux DRM, zero `/dev/dri`, zero ioctls, and zero DMA-BUF file descriptors.
 */
#ifndef SILICA_GPU_IPC_H
#define SILICA_GPU_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SILICA_GPU_CAPSET_VIRGL 1u
#define SILICA_GPU_CAPSET_VIRGL2 2u
#define SILICA_GPU_CAPSET_VENUS 4u

#define SILICA_GPU_BLOB_MEM_GUEST 1u
#define SILICA_GPU_BLOB_MEM_HOST3D 2u
#define SILICA_GPU_BLOB_MEM_HOST3D_GUEST 3u

#define SILICA_GPU_BLOB_FLAG_MAPPABLE 0x1u
#define SILICA_GPU_BLOB_FLAG_SHAREABLE 0x2u
#define SILICA_GPU_BLOB_FLAG_CROSS_DEVICE 0x4u

#define SILICA_GPU_OK 0
#define SILICA_GPU_ERR_INVALID -22
#define SILICA_GPU_ERR_NOMEM -12
#define SILICA_GPU_ERR_REFUSED -13
#define SILICA_GPU_ERR_IO -5
#define SILICA_GPU_ERR_UNSUPPORTED -95
#define SILICA_GPU_ERR_TIMEOUT -110

typedef struct silica_gpu_device silica_gpu_device_t;
typedef struct silica_gpu_ctx silica_gpu_ctx_t;
typedef struct silica_gpu_buf silica_gpu_buf_t;
typedef struct silica_gpu_fence silica_gpu_fence_t;

typedef struct silica_gpu_device_info {
    char name[64];
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t max_contexts_per_client;
    uint32_t blob_alignment;
    uint64_t max_buffer_bytes;
    uint64_t host_visible_bytes;
    bool supports_3d;
    bool supports_blob;
    bool supports_venus;
    bool supports_context_init;
    bool supports_edid;
} silica_gpu_device_info_t;

typedef struct silica_gpu_capset_info {
    uint32_t capset_id;
    uint32_t max_version;
    uint32_t max_size;
} silica_gpu_capset_info_t;

/* Open the process's `silica.gpu.Device` capability (pass 0 to use canonical SLOT_GPU). */
silica_gpu_device_t *silica_gpu_open(uint64_t cap_slot);
void silica_gpu_close(silica_gpu_device_t *dev);

int silica_gpu_get_info(silica_gpu_device_t *dev, silica_gpu_device_info_t *out_info);
int silica_gpu_get_capsets(silica_gpu_device_t *dev, silica_gpu_capset_info_t *out_list, size_t cap, size_t *out_count);
int silica_gpu_get_capset(silica_gpu_device_t *dev, uint32_t capset_id, uint32_t capset_version, void *out_buf, size_t cap, size_t *out_len);

silica_gpu_ctx_t *silica_gpu_ctx_create(silica_gpu_device_t *dev, uint32_t capset_id, uint32_t flags, const char *name);
void silica_gpu_ctx_destroy(silica_gpu_ctx_t *ctx);

/*
 * Allocate a GPU blob resource. For `GUEST` and `HOST3D_GUEST`, allocates a
 * holder-paid Silica `Frame` (`OwnedMem`), lends it into `virtio-gpu` IOMMU,
 * and writes its CPU-mapped virtual address to `*out_map_ptr` (if non-NULL).
 */
int silica_gpu_ctx_create_blob(
    silica_gpu_ctx_t *ctx,
    uint64_t size,
    uint64_t blob_id,
    uint32_t blob_mem,
    uint32_t blob_flags,
    silica_gpu_buf_t **out_buf,
    uint32_t *out_res_id,
    void **out_map_ptr
);

/* Submit a 3D / Venus command stream. When `want_fence` is true, returns a hardware fence. */
int silica_gpu_ctx_submit_3d(
    silica_gpu_ctx_t *ctx,
    const void *cmd_data,
    uint32_t cmd_len,
    uint8_t ring_idx,
    bool want_fence,
    silica_gpu_fence_t **out_fence,
    uint64_t *out_fence_seq
);

int silica_gpu_ctx_completed_fence(silica_gpu_ctx_t *ctx, uint8_t ring_idx, uint64_t *out_seq);

/* Wait on a hardware fence via kernel Notification (zero busy-waiting; timeout_ns=0 waits forever). */
int silica_gpu_fence_wait(silica_gpu_fence_t *fence, uint64_t timeout_ns);
void silica_gpu_fence_destroy(silica_gpu_fence_t *fence);

/* Export a GPU buffer and attach it zero-copy to a `silica.ui.Surface` capability slot. */
int silica_gpu_buf_export_to_surface(
    silica_gpu_buf_t *buf,
    uint64_t surface_cap_slot,
    uint32_t width,
    uint32_t height,
    uint32_t stride_bytes,
    uint32_t format,
    uint32_t slot
);

/*
 * Export a GPU buffer as `height` rows of `stride_bytes` in `format`
 * (VIRTIO_GPU_FORMAT_*). `*out_cap_slot` becomes the slot of a capability the
 * caller owns and may hand to another process.
 */
int silica_gpu_buf_export(
    silica_gpu_buf_t *buf,
    uint32_t width,
    uint32_t height,
    uint32_t stride_bytes,
    uint32_t format,
    uint64_t *out_cap_slot
);

/* Give up a capability `silica_gpu_buf_export` returned. */
void silica_gpu_cap_release(uint64_t cap_slot);

uint32_t silica_gpu_buf_res_id(const silica_gpu_buf_t *buf);
void *silica_gpu_buf_map_ptr(const silica_gpu_buf_t *buf);
uint64_t silica_gpu_buf_size(const silica_gpu_buf_t *buf);
void silica_gpu_buf_destroy(silica_gpu_buf_t *buf);

#ifdef __cplusplus
}
#endif

#endif /* SILICA_GPU_IPC_H */
