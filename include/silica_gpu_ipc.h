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

typedef struct silica_gpu_device silica_gpu_device_t;
typedef struct silica_gpu_ctx silica_gpu_ctx_t;
typedef struct silica_gpu_buf silica_gpu_buf_t;
typedef struct silica_frame silica_frame_t;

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

silica_gpu_device_t *silica_gpu_open(uint64_t cap_slot);
void silica_gpu_close(silica_gpu_device_t *dev);

int silica_gpu_get_info(silica_gpu_device_t *dev, silica_gpu_device_info_t *out_info);
int silica_gpu_get_capsets(silica_gpu_device_t *dev, silica_gpu_capset_info_t *out_list, size_t cap, size_t *out_count);
int silica_gpu_get_capset(silica_gpu_device_t *dev, uint32_t capset_id, uint32_t capset_version, void *out_buf, size_t cap, size_t *out_len);

silica_gpu_ctx_t *silica_gpu_ctx_create(silica_gpu_device_t *dev, uint32_t capset_id, uint32_t flags, const char *name);
void silica_gpu_ctx_destroy(silica_gpu_ctx_t *ctx);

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

int silica_gpu_ctx_submit(
    silica_gpu_ctx_t *ctx,
    const void *commands,
    size_t len,
    uint8_t ring_idx,
    bool finish
);

int silica_gpu_buf_export_to_surface(
    silica_gpu_buf_t *buf,
    uint64_t surface_cap_slot,
    uint32_t width,
    uint32_t height,
    uint32_t stride_bytes,
    uint32_t format,
    uint32_t slot
);

int silica_gpu_buf_export(
    silica_gpu_buf_t *buf,
    uint32_t width,
    uint32_t height,
    uint32_t stride_bytes,
    uint32_t format,
    uint64_t *out_cap_slot
);

void silica_gpu_cap_release(uint64_t cap_slot);

silica_frame_t *silica_frame_create(uint64_t size, void **out_ptr);
uint64_t silica_frame_lend(const silica_frame_t *frame);
void silica_frame_destroy(silica_frame_t *frame);

uint32_t silica_gpu_buf_res_id(const silica_gpu_buf_t *buf);
void *silica_gpu_buf_map_ptr(const silica_gpu_buf_t *buf);
uint64_t silica_gpu_buf_size(const silica_gpu_buf_t *buf);
void silica_gpu_buf_destroy(silica_gpu_buf_t *buf);

#ifdef __cplusplus
}
#endif

#endif
