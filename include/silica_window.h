/*
 * A window that graphics drivers present to (the EGLNativeWindowType of Silica's
 * EGL, and the window of VK_SILICA_surface).
 *
 * The program's window toolkit owns the compositor surface and provides this
 * table. The driver asks it for the size to draw, hands it the memory of each
 * image, and names the image to show. The toolkit draws the window header into
 * the rows above the picture and lends the memory to the compositor, so the
 * driver holds no window authority and no pixel is copied on the way.
 *
 * Every function may be called from any thread, and not from inside another.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef SILICA_WINDOW_H
#define SILICA_WINDOW_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SILICA_WINDOW_VERSION 2u

/* Images a driver may have at once: the one shown and the one drawn. */
#define SILICA_WINDOW_IMAGES 2u

typedef enum silica_window_result {
    SILICA_WINDOW_OK = 0,
    /* The window has another size now; this image was not shown. */
    SILICA_WINDOW_RESIZED = 1,
    /* The window is gone for good. */
    SILICA_WINDOW_GONE = 2,
} silica_window_result_t;

/* Pixels of the picture, and the rows the toolkit keeps above it. */
typedef struct silica_window_size {
    uint32_t width;
    uint32_t height;
    uint32_t top;
} silica_window_size_t;

/* What an image's memory is. */
typedef enum silica_window_memory {
    /* A silica.gpu.Buffer, which the GPU writes. */
    SILICA_WINDOW_GPU_BUFFER = 1,
    /* A frame of this program's, which a software device writes. */
    SILICA_WINDOW_FRAME = 2,
} silica_window_memory_t;

/* One image: `top + height` rows of `stride` bytes, BGRA, 8 bits each,
 * premultiplied, first row at the top. */
typedef struct silica_window_image {
    silica_window_size_t size;
    uint32_t stride;
    /* Virtio format of the pixels (VIRTIO_GPU_FORMAT_*). */
    uint32_t format;
    /* Slot of a capability for the memory, to lend; the toolkit owns it. */
    uint64_t buffer;
    /* silica_window_memory_t */
    uint32_t kind;
    /* The same memory in this program, until the images are released. */
    void *pixels;
} silica_window_image_t;

typedef struct silica_window_rect {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
} silica_window_rect_t;

typedef struct silica_window {
    uint32_t version;
    void *data;
    /* The size the next image must have. */
    silica_window_result_t (*size)(void *data, silica_window_size_t *out);
    /* Replace the window's images. The picture shown stays until `present`.
     * Returns the name `present` uses, or 0 when the window is gone. */
    uint64_t (*set_images)(void *data, const silica_window_image_t *images, uint32_t count);
    /* Release the images `set_images` named, unless newer ones took their place. */
    void (*release_images)(void *data, uint64_t images);
    /* Show image `index`, which is finished. `damage` (picture pixels)
     * is what changed since the image shown before; none means all of it. When
     * this returns, the other image is the driver's to draw into. */
    silica_window_result_t (*present)(void *data, uint64_t images, uint32_t index,
                                      const silica_window_rect_t *damage, uint32_t damage_count);
} silica_window_t;

#ifdef __cplusplus
}
#endif

#endif
