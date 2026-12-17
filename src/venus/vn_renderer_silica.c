/*
 * Capability-native Silica OS renderer backend for Mesa Venus Vulkan ICD.
 *
 * Speaks `silica.gpu.{Device,Context,Buffer,Fence}` directly via `silica_gpu_ipc.h`
 * (zero Linux DRM, zero `/dev/dri`, zero ioctls, zero DMA-BUF file descriptors).
 *
 * SPDX-License-Identifier: MIT
 */

#include "virtio/virtio-gpu/venus_hw.h"
#include "util/os_misc.h"
#include "util/simple_mtx.h"
#include "util/sparse_array.h"
#include "util/u_process.h"

#include "vn_renderer_internal.h"
#include "silica_gpu_ipc.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

struct silica_renderer;

struct silica_shmem {
   struct vn_renderer_shmem base;
   silica_gpu_buf_t *buf;
};

struct silica_bo {
   struct vn_renderer_bo base;
   silica_gpu_buf_t *buf;
   uint32_t blob_flags;
};

struct silica_sync {
   struct vn_renderer_sync base;
   pthread_mutex_t lock;
   pthread_cond_t cond;
   uint64_t value;
   uint64_t pending_value;
   silica_gpu_fence_t *pending_fence;
};

struct silica_renderer {
   struct vn_renderer base;
   struct vn_instance *instance;

   simple_mtx_t lock;
   silica_gpu_device_t *dev;
   silica_gpu_ctx_t *ctx;
   silica_gpu_device_info_t dev_info;

   struct {
      uint32_t id;
      uint32_t version;
      struct virgl_renderer_capset_venus data;
   } capset;

   struct util_sparse_array shmem_array;
   struct util_sparse_array bo_array;
   struct vn_renderer_shmem_cache shmem_cache;
   bool shmem_cache_inited;
};

/* -------------------------------------------------------------------------
 * Sync (timeline counter backed by real Virtio-GPU hardware fences)
 * ------------------------------------------------------------------------- */

static VkResult
silica_sync_create(struct vn_renderer *renderer,
                   uint64_t initial_val,
                   uint32_t flags,
                   struct vn_renderer_sync **out_sync)
{
   (void)renderer;
   (void)flags;
   struct silica_sync *sync = calloc(1, sizeof(*sync));
   if (!sync)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   pthread_mutex_init(&sync->lock, NULL);
   pthread_cond_init(&sync->cond, NULL);
   sync->value = initial_val;
   sync->pending_value = initial_val;
   sync->pending_fence = NULL;
   sync->base.sync_id = (uint32_t)(uintptr_t)sync;
   *out_sync = &sync->base;
   return VK_SUCCESS;
}

static void
silica_sync_destroy(struct vn_renderer *renderer,
                    struct vn_renderer_sync *_sync)
{
   (void)renderer;
   struct silica_sync *sync = (struct silica_sync *)_sync;
   if (!sync)
      return;
   pthread_mutex_lock(&sync->lock);
   if (sync->pending_fence) {
      silica_gpu_fence_destroy(sync->pending_fence);
      sync->pending_fence = NULL;
   }
   pthread_mutex_unlock(&sync->lock);
   pthread_cond_destroy(&sync->cond);
   pthread_mutex_destroy(&sync->lock);
   free(sync);
}

static VkResult
silica_sync_reset(struct vn_renderer *renderer,
                  struct vn_renderer_sync *_sync,
                  uint64_t initial_val)
{
   (void)renderer;
   struct silica_sync *sync = (struct silica_sync *)_sync;
   pthread_mutex_lock(&sync->lock);
   if (sync->pending_fence) {
      silica_gpu_fence_destroy(sync->pending_fence);
      sync->pending_fence = NULL;
   }
   sync->value = initial_val;
   sync->pending_value = initial_val;
   pthread_mutex_unlock(&sync->lock);
   return VK_SUCCESS;
}

static VkResult
silica_sync_read(struct vn_renderer *renderer,
                 struct vn_renderer_sync *_sync,
                 uint64_t *val)
{
   (void)renderer;
   struct silica_sync *sync = (struct silica_sync *)_sync;
   pthread_mutex_lock(&sync->lock);
   if (sync->pending_fence) {
      if (silica_gpu_fence_wait(sync->pending_fence, 1) == SILICA_GPU_OK) {
         silica_gpu_fence_destroy(sync->pending_fence);
         sync->pending_fence = NULL;
         if (sync->pending_value > sync->value)
            sync->value = sync->pending_value;
      }
   }
   *val = sync->value;
   pthread_mutex_unlock(&sync->lock);
   return VK_SUCCESS;
}

static VkResult
silica_sync_write(struct vn_renderer *renderer,
                  struct vn_renderer_sync *_sync,
                  uint64_t val)
{
   (void)renderer;
   struct silica_sync *sync = (struct silica_sync *)_sync;
   pthread_mutex_lock(&sync->lock);
   if (val > sync->value)
      sync->value = val;
   if (val > sync->pending_value)
      sync->pending_value = val;
   pthread_cond_broadcast(&sync->cond);
   pthread_mutex_unlock(&sync->lock);
   return VK_SUCCESS;
}

/* -------------------------------------------------------------------------
 * BO (device memory allocations)
 * ------------------------------------------------------------------------- */

static VkResult
silica_bo_create_from_device_memory(
   struct vn_renderer *renderer,
   VkDeviceSize size,
   vn_object_id mem_id,
   VkMemoryPropertyFlags flags,
   VkExternalMemoryHandleTypeFlags external_handles,
   struct vn_renderer_bo **out_bo)
{
   struct silica_renderer *sr = (struct silica_renderer *)renderer;
   const bool mappable = (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
   const bool shareable = external_handles != 0;
   uint32_t blob_mem = SILICA_GPU_BLOB_MEM_HOST3D;
   uint32_t blob_flags = 0;
   if (mappable)
      blob_flags |= SILICA_GPU_BLOB_FLAG_MAPPABLE;
   if (shareable)
      blob_flags |= SILICA_GPU_BLOB_FLAG_SHAREABLE;

   silica_gpu_buf_t *buf = NULL;
   uint32_t res_id = 0;
   void *map_ptr = NULL;
   simple_mtx_lock(&sr->lock);
   int rc = silica_gpu_ctx_create_blob(sr->ctx, size, mem_id, blob_mem, blob_flags, &buf, &res_id, &map_ptr);
   simple_mtx_unlock(&sr->lock);
   if (rc != SILICA_GPU_OK || !buf || res_id == 0)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   struct silica_bo *bo = util_sparse_array_get(&sr->bo_array, res_id);
   *bo = (struct silica_bo){
      .base = {
         .refcount = VN_REFCOUNT_INIT(1),
         .res_id = res_id,
         .mmap_size = (size_t)size,
         .mmap_ptr = map_ptr,
      },
      .buf = buf,
      .blob_flags = blob_flags,
   };
   *out_bo = &bo->base;
   return VK_SUCCESS;
}

static bool
silica_bo_destroy(struct vn_renderer *renderer, struct vn_renderer_bo *_bo)
{
   struct silica_renderer *sr = (struct silica_renderer *)renderer;
   struct silica_bo *bo = (struct silica_bo *)_bo;
   if (bo->buf) {
      simple_mtx_lock(&sr->lock);
      silica_gpu_buf_destroy(bo->buf);
      simple_mtx_unlock(&sr->lock);
      bo->buf = NULL;
   }
   bo->base.mmap_ptr = NULL;
   return true;
}

VkResult
vn_renderer_silica_export_bo(struct vn_renderer_bo *_bo,
                             uint32_t rows,
                             silica_window_image_t *image)
{
   struct silica_bo *bo = (struct silica_bo *)_bo;
   const int rc =
      silica_gpu_buf_export(bo->buf, image->size.width, rows, image->stride,
                            image->format, &image->buffer);
   return rc == SILICA_GPU_OK ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static void *
silica_bo_map(struct vn_renderer *renderer, struct vn_renderer_bo *_bo)
{
   (void)renderer;
   struct silica_bo *bo = (struct silica_bo *)_bo;
   if (!bo->base.mmap_ptr && bo->buf)
      bo->base.mmap_ptr = silica_gpu_buf_map_ptr(bo->buf);
   return bo->base.mmap_ptr;
}

static void
silica_bo_flush(struct vn_renderer *renderer,
                struct vn_renderer_bo *bo,
                VkDeviceSize offset,
                VkDeviceSize size)
{
   (void)renderer;
   (void)bo;
   (void)offset;
   (void)size;
   __atomic_thread_fence(__ATOMIC_RELEASE);
}

static void
silica_bo_invalidate(struct vn_renderer *renderer,
                     struct vn_renderer_bo *bo,
                     VkDeviceSize offset,
                     VkDeviceSize size)
{
   (void)renderer;
   (void)bo;
   (void)offset;
   (void)size;
   __atomic_thread_fence(__ATOMIC_ACQUIRE);
}

/* -------------------------------------------------------------------------
 * Shmem (Venus command rings and reply buffers, holder-paid Guest blobs)
 * ------------------------------------------------------------------------- */

static void
silica_shmem_destroy_now(struct vn_renderer *renderer,
                         struct vn_renderer_shmem *_shmem)
{
   struct silica_renderer *sr = (struct silica_renderer *)renderer;
   struct silica_shmem *shmem = (struct silica_shmem *)_shmem;
   if (shmem->buf) {
      simple_mtx_lock(&sr->lock);
      silica_gpu_buf_destroy(shmem->buf);
      simple_mtx_unlock(&sr->lock);
      shmem->buf = NULL;
   }
   shmem->base.mmap_ptr = NULL;
}

static void
silica_shmem_destroy(struct vn_renderer *renderer,
                     struct vn_renderer_shmem *shmem)
{
   struct silica_renderer *sr = (struct silica_renderer *)renderer;
   if (vn_renderer_shmem_cache_add(&sr->shmem_cache, shmem))
      return;
   silica_shmem_destroy_now(renderer, shmem);
}

static struct vn_renderer_shmem *
silica_shmem_create(struct vn_renderer *renderer, size_t size)
{
   struct silica_renderer *sr = (struct silica_renderer *)renderer;

   struct vn_renderer_shmem *cached =
      vn_renderer_shmem_cache_get(&sr->shmem_cache, size);
   if (cached) {
      cached->refcount = VN_REFCOUNT_INIT(1);
      return cached;
   }

   silica_gpu_buf_t *buf = NULL;
   uint32_t res_id = 0;
   void *ptr = NULL;
   simple_mtx_lock(&sr->lock);
   int rc = silica_gpu_ctx_create_blob(
      sr->ctx, size, 0, SILICA_GPU_BLOB_MEM_HOST3D, SILICA_GPU_BLOB_FLAG_MAPPABLE,
      &buf, &res_id, &ptr);
   simple_mtx_unlock(&sr->lock);
   if (rc != SILICA_GPU_OK || !buf || !ptr || res_id == 0) {
      fprintf(stderr, "vn_silica: shmem_create(size=%zu) failed rc=%d res_id=%u ptr=%p\n", size, rc, res_id, ptr);
      return NULL;
   }

   struct silica_shmem *shmem = util_sparse_array_get(&sr->shmem_array, res_id);
   *shmem = (struct silica_shmem){
      .base = {
         .refcount = VN_REFCOUNT_INIT(1),
         .res_id = res_id,
         .mmap_size = size,
         .mmap_ptr = ptr,
      },
      .buf = buf,
   };
   return &shmem->base;
}

/* -------------------------------------------------------------------------
 * Command Submit & Wait
 * ------------------------------------------------------------------------- */

static VkResult
silica_submit(struct vn_renderer *renderer,
              const struct vn_renderer_submit *submit)
{
   struct silica_renderer *sr = (struct silica_renderer *)renderer;
   for (uint32_t i = 0; i < submit->batch_count; i++) {
      const struct vn_renderer_submit_batch *b = &submit->batches[i];
      if (b->cs_size == 0) {
         for (uint32_t s = 0; s < b->sync_count; s++)
            silica_sync_write(renderer, b->syncs[s], b->sync_values[s]);
         continue;
      }
      const bool want_fence = b->sync_count > 0;
      silica_gpu_fence_t *fence = NULL;
      uint64_t seq = 0;
      simple_mtx_lock(&sr->lock);
      int rc = silica_gpu_ctx_submit_3d(
         sr->ctx, b->cs_data, (uint32_t)b->cs_size, (uint8_t)b->ring_idx,
         want_fence, want_fence ? &fence : NULL, &seq);
      simple_mtx_unlock(&sr->lock);
      if (rc != SILICA_GPU_OK) {
         if (fence)
            silica_gpu_fence_destroy(fence);
         return VK_ERROR_DEVICE_LOST;
      }
      if (want_fence && fence) {
         if (b->sync_count == 1) {
            struct silica_sync *sy = (struct silica_sync *)b->syncs[0];
            pthread_mutex_lock(&sy->lock);
            if (sy->pending_fence)
               silica_gpu_fence_destroy(sy->pending_fence);
            sy->pending_fence = fence;
            sy->pending_value = b->sync_values[0];
            pthread_mutex_unlock(&sy->lock);
         } else {
            /* Multiple sync targets share one submission fence: wait via kernel Notification and advance all. */
            int wrc = silica_gpu_fence_wait(fence, 0);
            silica_gpu_fence_destroy(fence);
            if (wrc != SILICA_GPU_OK)
               return VK_ERROR_DEVICE_LOST;
            for (uint32_t s = 0; s < b->sync_count; s++)
               silica_sync_write(renderer, b->syncs[s], b->sync_values[s]);
         }
      }
   }
   return VK_SUCCESS;
}

static VkResult
silica_wait(struct vn_renderer *renderer, const struct vn_renderer_wait *wait)
{
   (void)renderer;
   for (uint32_t i = 0; i < wait->sync_count; i++) {
      struct silica_sync *sy = (struct silica_sync *)wait->syncs[i];
      const uint64_t target = wait->sync_values[i];
      pthread_mutex_lock(&sy->lock);
      if (sy->value >= target) {
         pthread_mutex_unlock(&sy->lock);
         if (wait->wait_any)
            return VK_SUCCESS;
         continue;
      }
      silica_gpu_fence_t *fence = sy->pending_fence;
      sy->pending_fence = NULL;
      uint64_t pval = sy->pending_value;
      pthread_mutex_unlock(&sy->lock);

      if (fence) {
         uint64_t tmo = (wait->timeout == UINT64_MAX) ? 0 : wait->timeout;
         int rc = silica_gpu_fence_wait(fence, tmo);
         if (rc == SILICA_GPU_OK) {
            silica_gpu_fence_destroy(fence);
            pthread_mutex_lock(&sy->lock);
            if (pval > sy->value)
               sy->value = pval;
            bool met = sy->value >= target;
            pthread_cond_broadcast(&sy->cond);
            pthread_mutex_unlock(&sy->lock);
            if (met && wait->wait_any)
               return VK_SUCCESS;
         } else {
            pthread_mutex_lock(&sy->lock);
            if (!sy->pending_fence)
               sy->pending_fence = fence;
            else
               silica_gpu_fence_destroy(fence);
            pthread_mutex_unlock(&sy->lock);
            return (rc == SILICA_GPU_ERR_TIMEOUT) ? VK_TIMEOUT : VK_ERROR_DEVICE_LOST;
         }
      }
   }
   return VK_SUCCESS;
}

/* -------------------------------------------------------------------------
 * Lifecycle
 * ------------------------------------------------------------------------- */

static void
silica_destroy(struct vn_renderer *renderer, const VkAllocationCallbacks *alloc)
{
   struct silica_renderer *sr = (struct silica_renderer *)renderer;
   if (sr->shmem_cache_inited)
      vn_renderer_shmem_cache_fini(&sr->shmem_cache);
   if (sr->ctx)
      silica_gpu_ctx_destroy(sr->ctx);
   if (sr->dev)
      silica_gpu_close(sr->dev);
   util_sparse_array_finish(&sr->shmem_array);
   util_sparse_array_finish(&sr->bo_array);
   simple_mtx_destroy(&sr->lock);
   vk_free(alloc, sr);
}

static void
silica_init_renderer_info(struct silica_renderer *sr)
{
   struct vn_renderer_info *info = &sr->base.info;
   info->pci.vendor_id = (uint16_t)sr->dev_info.vendor_id;
   info->pci.device_id = (uint16_t)sr->dev_info.device_id;
   info->has_dma_buf_import = false;
   info->has_external_sync = false;
   info->has_implicit_fencing = false;
   const struct virgl_renderer_capset_venus *cap = &sr->capset.data;
   info->has_guest_vram = cap->use_guest_vram != 0;
   info->max_timeline_count = 64;
   info->wire_format_version = cap->wire_format_version;
   info->vk_xml_version = cap->vk_xml_version;
   info->vk_ext_command_serialization_spec_version =
      cap->vk_ext_command_serialization_spec_version;
   info->vk_mesa_venus_protocol_spec_version =
      cap->vk_mesa_venus_protocol_spec_version;

   STATIC_ASSERT(sizeof(info->vk_extension_mask) >= sizeof(cap->vk_extension_mask1));
   memcpy(info->vk_extension_mask, cap->vk_extension_mask1, sizeof(cap->vk_extension_mask1));
}

VkResult
vn_renderer_create_silica(struct vn_instance *instance,
                          const VkAllocationCallbacks *alloc,
                          struct vn_renderer **renderer)
{
   struct silica_renderer *sr = vk_zalloc(
      alloc, sizeof(*sr), VN_DEFAULT_ALIGN, VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
   if (!sr)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   sr->instance = instance;
   simple_mtx_init(&sr->lock, mtx_plain);
   util_sparse_array_init(&sr->shmem_array, sizeof(struct silica_shmem), 1024);
   util_sparse_array_init(&sr->bo_array, sizeof(struct silica_bo), 1024);

   sr->dev = silica_gpu_open(0);
   if (!sr->dev) {
      fprintf(stderr, "vn_silica: no silica.gpu.Device capability available\n");
      silica_destroy(&sr->base, alloc);
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   int info_rc = silica_gpu_get_info(sr->dev, &sr->dev_info);
   if (info_rc != SILICA_GPU_OK || !sr->dev_info.supports_venus) {
      fprintf(stderr, "vn_silica: get_info rc=%d supports_venus=%d\n", info_rc, sr->dev_info.supports_venus);
      silica_destroy(&sr->base, alloc);
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   sr->capset.id = SILICA_GPU_CAPSET_VENUS;
   sr->capset.version = 0;
   size_t got = 0;
   int cs_rc = silica_gpu_get_capset(sr->dev, sr->capset.id, sr->capset.version, &sr->capset.data,
                                     sizeof(sr->capset.data), &got);
   if (cs_rc != SILICA_GPU_OK || got == 0) {
      fprintf(stderr, "vn_silica: get_capset rc=%d got=%zu\n", cs_rc, got);
      silica_destroy(&sr->base, alloc);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const char *proc = util_get_process_name();
   sr->ctx = silica_gpu_ctx_create(sr->dev, SILICA_GPU_CAPSET_VENUS, 0, proc ? proc : "venus");
   if (!sr->ctx) {
      fprintf(stderr, "vn_silica: ctx_create failed\n");
      silica_destroy(&sr->base, alloc);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   vn_renderer_shmem_cache_init(&sr->shmem_cache, &sr->base, silica_shmem_destroy_now);
   sr->shmem_cache_inited = true;
   silica_init_renderer_info(sr);

   sr->base.ops.destroy = silica_destroy;
   sr->base.ops.submit = silica_submit;
   sr->base.ops.wait = silica_wait;

   sr->base.shmem_ops.create = silica_shmem_create;
   sr->base.shmem_ops.destroy = silica_shmem_destroy;

   sr->base.bo_ops.create_from_device_memory = silica_bo_create_from_device_memory;
   sr->base.bo_ops.create_from_dma_buf = NULL;
   sr->base.bo_ops.destroy = silica_bo_destroy;
   sr->base.bo_ops.export_dma_buf = NULL;
   sr->base.bo_ops.map = silica_bo_map;
   sr->base.bo_ops.flush = silica_bo_flush;
   sr->base.bo_ops.invalidate = silica_bo_invalidate;

   sr->base.sync_ops.create = silica_sync_create;
   sr->base.sync_ops.create_from_syncobj = NULL;
   sr->base.sync_ops.destroy = silica_sync_destroy;
   sr->base.sync_ops.export_syncobj = NULL;
   sr->base.sync_ops.reset = silica_sync_reset;
   sr->base.sync_ops.read = silica_sync_read;
   sr->base.sync_ops.write = silica_sync_write;

   *renderer = &sr->base;
   return VK_SUCCESS;
}
