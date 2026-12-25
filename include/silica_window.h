#ifndef SILICA_WINDOW_H
#define SILICA_WINDOW_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SILICA_WINDOW_VERSION 2u

#define SILICA_WINDOW_IMAGES 2u

typedef enum silica_window_result {
    SILICA_WINDOW_OK = 0,
    SILICA_WINDOW_RESIZED = 1,
    SILICA_WINDOW_GONE = 2,
} silica_window_result_t;

typedef struct silica_window_size {
    uint32_t width;
    uint32_t height;
    uint32_t top;
} silica_window_size_t;

typedef enum silica_window_memory {
    SILICA_WINDOW_GPU_BUFFER = 1,
    SILICA_WINDOW_FRAME = 2,
} silica_window_memory_t;

typedef struct silica_window_image {
    silica_window_size_t size;
    uint32_t stride;
    uint32_t format;
    uint64_t buffer;
    uint32_t kind;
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
    silica_window_result_t (*size)(void *data, silica_window_size_t *out);
    uint64_t (*set_images)(void *data, const silica_window_image_t *images, uint32_t count);
    void (*release_images)(void *data, uint64_t images);
    silica_window_result_t (*present)(void *data, uint64_t images, uint32_t index,
                                      const silica_window_rect_t *damage, uint32_t damage_count);
} silica_window_t;

#ifdef __cplusplus
}
#endif

#endif
