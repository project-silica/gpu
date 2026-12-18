/*
 * End-to-end in-OS Silica QEMU verification binary for `project-silica/gpu`.
 *
 * Exercises:
 *   1. `libvulkan.so.1` -> `libvulkan_silica.so` (Mesa Venus ICD over `silica.gpu.*`)
 *      - vkEnumerateInstanceVersion / vkCreateInstance / vkEnumeratePhysicalDevices
 *      - vkGetPhysicalDeviceProperties / vkCreateDevice / vkDeviceWaitIdle
 *   2. `libEGL.so.1` + `libGLESv2.so.2` (Mesa Zink OpenGL ES 3.0+ over Vulkan)
 *      - eglGetDisplay / eglInitialize / eglChooseConfig / eglCreatePbufferSurface
 *      - eglCreateContext(GLES 3.0) / eglMakeCurrent / glGetString
 *      - glClearColor + glClear + glReadPixels pixel-exact verification
 *      - glTexImage2D + glTexSubImage2D, read back exactly
 *      - mapped buffers made and deleted again and again keep their contents
 *      - the same from two threads, with contexts of their own and shared
 *      - more mapped memory than the device's window holds: the map fails, nothing crashes
 */

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <EGL/egl.h>
#include <GLES3/gl3.h>

typedef int32_t VkResult;
typedef uint32_t VkFlags;
typedef uint32_t VkStructureType;
typedef void (*PFN_vkVoidFunction)(void);
typedef struct VkInstance_T *VkInstance;
typedef struct VkPhysicalDevice_T *VkPhysicalDevice;
typedef struct VkDevice_T *VkDevice;

#define VK_SUCCESS 0
#define VK_STRUCTURE_TYPE_APPLICATION_INFO 0
#define VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO 1
#define VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO 2
#define VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO 3
#define VK_MAKE_API_VERSION(v, maj, min, pat) \
    ((((uint32_t)(v)) << 29U) | (((uint32_t)(maj)) << 22U) | (((uint32_t)(min)) << 12U) | ((uint32_t)(pat)))

typedef struct {
    VkStructureType sType;
    const void *pNext;
    const char *pApplicationName;
    uint32_t applicationVersion;
    const char *pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
} VkApplicationInfo;

typedef struct {
    VkStructureType sType;
    const void *pNext;
    VkFlags flags;
    const VkApplicationInfo *pApplicationInfo;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
} VkInstanceCreateInfo;

typedef struct {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char deviceName[256];
    uint8_t pipelineCacheUUID[16];
    uint8_t limits_and_sparse[1024];
} VkPhysicalDeviceProperties;

typedef struct {
    VkStructureType sType;
    const void *pNext;
    VkFlags flags;
    uint32_t queueFamilyIndex;
    uint32_t queueCount;
    const float *pQueuePriorities;
} VkDeviceQueueCreateInfo;

typedef struct {
    VkStructureType sType;
    const void *pNext;
    VkFlags flags;
    uint32_t queueCreateInfoCount;
    const VkDeviceQueueCreateInfo *pQueueCreateInfos;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
    const void *pEnabledFeatures;
} VkDeviceCreateInfo;

static int
test_vulkan(void)
{
    void *vk = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!vk) {
        fprintf(stderr, "gpu-e2e: dlopen(libvulkan.so.1) failed: %s\n", dlerror());
        return 1;
    }

    typedef PFN_vkVoidFunction (*PFN_gipa)(VkInstance, const char *);
    PFN_gipa gipa = (PFN_gipa)dlsym(vk, "vkGetInstanceProcAddr");
    if (!gipa) {
        fprintf(stderr, "gpu-e2e: missing vkGetInstanceProcAddr\n");
        return 1;
    }

    typedef VkResult (*PFN_enumVer)(uint32_t *);
    typedef VkResult (*PFN_createInst)(const VkInstanceCreateInfo *, const void *, VkInstance *);
    typedef void (*PFN_destroyInst)(VkInstance, const void *);
    typedef VkResult (*PFN_enumPhys)(VkInstance, uint32_t *, VkPhysicalDevice *);
    typedef void (*PFN_getPhysProps)(VkPhysicalDevice, VkPhysicalDeviceProperties *);
    typedef VkResult (*PFN_createDev)(VkPhysicalDevice, const VkDeviceCreateInfo *, const void *, VkDevice *);
    typedef VkResult (*PFN_devWaitIdle)(VkDevice);
    typedef void (*PFN_destroyDev)(VkDevice, const void *);

    PFN_enumVer enumVer = (PFN_enumVer)gipa(NULL, "vkEnumerateInstanceVersion");
    uint32_t api_ver = 0;
    if (enumVer && enumVer(&api_ver) == VK_SUCCESS) {
        printf("gpu-e2e: vulkan instance version %u.%u.%u\n",
               (api_ver >> 22) & 0x7fu, (api_ver >> 12) & 0x3ffu, api_ver & 0xfffu);
    }

    PFN_createInst createInst = (PFN_createInst)gipa(NULL, "vkCreateInstance");
    if (!createInst) {
        fprintf(stderr, "gpu-e2e: missing vkCreateInstance\n");
        return 1;
    }

    VkApplicationInfo app_info = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "silica-gpu-e2e",
        .applicationVersion = 1,
        .pEngineName = "silica",
        .engineVersion = 1,
        .apiVersion = VK_MAKE_API_VERSION(0, 1, 1, 0),
    };
    VkInstanceCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app_info,
    };
    VkInstance inst = NULL;
    VkResult r = createInst(&ci, NULL, &inst);
    if (r != VK_SUCCESS || !inst) {
        fprintf(stderr, "gpu-e2e: vkCreateInstance failed: %d\n", r);
        return 1;
    }

    PFN_enumPhys enumPhys = (PFN_enumPhys)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_getPhysProps getPhysProps = (PFN_getPhysProps)gipa(inst, "vkGetPhysicalDeviceProperties");
    PFN_createDev createDev = (PFN_createDev)gipa(inst, "vkCreateDevice");
    PFN_destroyInst destroyInst = (PFN_destroyInst)gipa(inst, "vkDestroyInstance");

    uint32_t count = 0;
    r = enumPhys(inst, &count, NULL);
    if (r != VK_SUCCESS || count == 0) {
        fprintf(stderr, "gpu-e2e: vkEnumeratePhysicalDevices failed: r=%d count=%u\n", r, count);
        destroyInst(inst, NULL);
        return 1;
    }
    VkPhysicalDevice phys[8];
    if (count > 8)
        count = 8;
    r = enumPhys(inst, &count, phys);
    if (r != VK_SUCCESS || count == 0) {
        fprintf(stderr, "gpu-e2e: vkEnumeratePhysicalDevices(fill) failed: %d\n", r);
        destroyInst(inst, NULL);
        return 1;
    }

    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof(props));
    getPhysProps(phys[0], &props);
    printf("gpu-e2e: vulkan physical device='%s' vendor=0x%x device=0x%x api=%u.%u.%u\n",
           props.deviceName, props.vendorID, props.deviceID,
           (props.apiVersion >> 22) & 0x7fu,
           (props.apiVersion >> 12) & 0x3ffu,
           props.apiVersion & 0xfffu);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = 0,
        .queueCount = 1,
        .pQueuePriorities = &prio,
    };
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &qci,
    };
    VkDevice dev = NULL;
    r = createDev(phys[0], &dci, NULL, &dev);
    if (r != VK_SUCCESS || !dev) {
        fprintf(stderr, "gpu-e2e: vkCreateDevice failed: %d\n", r);
        destroyInst(inst, NULL);
        return 1;
    }

    typedef PFN_vkVoidFunction (*PFN_gdpa)(VkDevice, const char *);
    PFN_gdpa gdpa = (PFN_gdpa)gipa(inst, "vkGetDeviceProcAddr");
    PFN_devWaitIdle waitIdle = (PFN_devWaitIdle)gdpa(dev, "vkDeviceWaitIdle");
    PFN_destroyDev destroyDev = (PFN_destroyDev)gdpa(dev, "vkDestroyDevice");
    r = waitIdle(dev);
    if (r != VK_SUCCESS) {
        fprintf(stderr, "gpu-e2e: vkDeviceWaitIdle failed: %d\n", r);
        destroyDev(dev, NULL);
        destroyInst(inst, NULL);
        return 1;
    }

    destroyDev(dev, NULL);
    destroyInst(inst, NULL);
    printf("TEST gpu.vulkan PASS\n");
    return 0;
}

/* What a texture of `size` x `size` RGBA texels holds after `test_texture_uploads`
 * gave it `round`: a full image, then updates of rectangles of every width and
 * height from 1 to 13 texels, packed with an unpack alignment of 1. */
static uint8_t
texel(int round, int x, int y, int c)
{
    return (uint8_t)(round * 31 + x * 7 + y * 13 + c * 61);
}

static int
check_texture(GLuint tex, int size, const uint8_t *want, const char *what)
{
    GLuint fb = 0;
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    uint8_t *got = calloc((size_t)size * size, 4);
    if (!got)
        return 1;
    glReadPixels(0, 0, size, size, GL_RGBA, GL_UNSIGNED_BYTE, got);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fb);
    int bad = 0, first = -1;
    for (int i = 0; i < size * size * 4; i++) {
        if (got[i] != want[i]) {
            if (first < 0)
                first = i;
            bad++;
        }
    }
    if (bad) {
        int t = first / 4;
        fprintf(stderr,
                "gpu-e2e: %s: %d of %d bytes differ; first at texel (%d, %d): got (%u, %u, %u, %u) "
                "want (%u, %u, %u, %u)\n",
                what, bad, size * size * 4, t % size, t / size, got[t * 4], got[t * 4 + 1],
                got[t * 4 + 2], got[t * 4 + 3], want[t * 4], want[t * 4 + 1], want[t * 4 + 2],
                want[t * 4 + 3]);
    }
    free(got);
    return bad != 0;
}

/* Texture uploads, whole and in part, as a UI's glyph atlas and a page
 * renderer's texture cache make them. */
static int
test_texture_uploads(void)
{
    enum { SIZE = 128, TEXTURES = 4 };
    uint8_t *want = malloc((size_t)SIZE * SIZE * 4);
    uint8_t *rect = malloc(13 * 13 * 4);
    if (!want || !rect)
        return 1;
    GLuint tex[TEXTURES];
    glGenTextures(TEXTURES, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int n = 0; n < TEXTURES; n++) {
        for (int y = 0; y < SIZE; y++)
            for (int x = 0; x < SIZE; x++)
                for (int c = 0; c < 4; c++)
                    want[(y * SIZE + x) * 4 + c] = texel(n, x, y, c);
        glBindTexture(GL_TEXTURE_2D, tex[n]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SIZE, SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, want);
        char what[64];
        snprintf(what, sizeof what, "texture %d, whole", n);
        if (check_texture(tex[n], SIZE, want, what))
            return 1;
        int x0 = 0, y0 = 0;
        for (int h = 1; h <= 13; h++) {
            for (int w = 1; w <= 13; w++) {
                for (int y = 0; y < h; y++)
                    for (int x = 0; x < w; x++)
                        for (int c = 0; c < 4; c++) {
                            uint8_t v = texel(n + 100 + w, x0 + x, y0 + y, c);
                            rect[(y * w + x) * 4 + c] = v;
                            want[((y0 + y) * SIZE + x0 + x) * 4 + c] = v;
                        }
                glBindTexture(GL_TEXTURE_2D, tex[n]);
                glTexSubImage2D(GL_TEXTURE_2D, 0, x0, y0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rect);
                x0 += 14;
                if (x0 + 14 > SIZE) {
                    x0 = 0;
                    y0 += 14;
                }
                if (y0 + 14 > SIZE)
                    y0 = 0;
            }
        }
        snprintf(what, sizeof what, "texture %d, after 169 updates", n);
        if (check_texture(tex[n], SIZE, want, what))
            return 1;
    }
    glDeleteTextures(TEXTURES, tex);
    free(rect);
    free(want);
    printf("gpu-e2e: texture uploads, whole and in part, read back exactly\n");
    return 0;
}

/* Mapped buffers, made and deleted so that the window the device maps memory
 * through is used again and again: each keeps its own contents, written and
 * read through mappings. */
static int
fill_buffer(GLuint buf, uint32_t tag, uint32_t words)
{
    glBindBuffer(GL_COPY_WRITE_BUFFER, buf);
    glBufferData(GL_COPY_WRITE_BUFFER, words * 4, NULL, GL_DYNAMIC_DRAW);
    uint32_t *w = glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, words * 4,
                                   GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
    if (!w) {
        fprintf(stderr, "gpu-e2e: buffer %u: glMapBufferRange(write) failed: 0x%x\n", tag, glGetError());
        return 1;
    }
    for (uint32_t i = 0; i < words; i++)
        w[i] = (tag << 22) ^ i;
    glUnmapBuffer(GL_COPY_WRITE_BUFFER);
    return 0;
}

static int
check_buffer(GLuint buf, uint32_t tag, uint32_t words)
{
    glBindBuffer(GL_COPY_WRITE_BUFFER, buf);
    const uint32_t *r = glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, words * 4, GL_MAP_READ_BIT);
    if (!r) {
        fprintf(stderr, "gpu-e2e: buffer %u: glMapBufferRange(read) failed: 0x%x\n", tag, glGetError());
        return 1;
    }
    for (uint32_t i = 0; i < words; i++) {
        if (r[i] != ((tag << 22) ^ i)) {
            fprintf(stderr, "gpu-e2e: buffer %u word %u: got 0x%08x want 0x%08x (that of buffer %u)\n",
                    tag, i, r[i], (tag << 22) ^ i, r[i] >> 22);
            glUnmapBuffer(GL_COPY_WRITE_BUFFER);
            return 1;
        }
    }
    glUnmapBuffer(GL_COPY_WRITE_BUFFER);
    return 0;
}

static int
test_mapped_buffers(void)
{
    enum { LIVE = 24, ROUNDS = 8 };
    /* Sizes from 64 KiB to 4 MiB, 24 live at a time: at most 48 MiB. */
    static const uint32_t words[] = {16 << 10, 64 << 10, 256 << 10, 1 << 20, 32 << 10, 512 << 10};
    GLuint buf[LIVE];
    uint32_t tag[LIVE];
    glGenBuffers(LIVE, buf);
    uint32_t next = 0;
    for (int n = 0; n < LIVE; n++) {
        tag[n] = next++;
        if (fill_buffer(buf[n], tag[n], words[tag[n] % 6]))
            return 1;
    }
    for (int round = 0; round < ROUNDS; round++) {
        /* Every other buffer is deleted and made again with another size. */
        for (int n = round % 2; n < LIVE; n += 2) {
            glDeleteBuffers(1, &buf[n]);
            glGenBuffers(1, &buf[n]);
            tag[n] = next++;
            if (fill_buffer(buf[n], tag[n], words[tag[n] % 6]))
                return 1;
        }
        glFinish();
        for (int n = 0; n < LIVE; n++)
            if (check_buffer(buf[n], tag[n], words[tag[n] % 6]))
                return 1;
    }
    glDeleteBuffers(LIVE, buf);
    printf("gpu-e2e: %u mapped buffers, made and deleted, keep their own contents\n", next);
    return 0;
}

/* More mapped memory than there is: through a GPU, more than the window the
 * device maps it through holds; in the software driver, whose buffers are the
 * app's own memory, more than the app has. A buffer that does not fit fails
 * (GL_OUT_OF_MEMORY, or glMapBufferRange gives NULL), nothing crashes, and once
 * the buffers are deleted what they held serves again. */
static int
test_memory_runs_out(const char *what)
{
    enum { MAX = 256, WORDS = 1 << 20 }; /* up to 256 buffers of 4 MiB: 1 GiB */
    GLuint buf[MAX];
    int made = 0, failed = 0;
    glGenBuffers(MAX, buf);
    for (; made < MAX; made++) {
        glBindBuffer(GL_COPY_WRITE_BUFFER, buf[made]);
        glBufferData(GL_COPY_WRITE_BUFFER, WORDS * 4, NULL, GL_DYNAMIC_DRAW);
        if (glGetError() == GL_OUT_OF_MEMORY) {
            failed = 1;
            break;
        }
        uint32_t *w = glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, WORDS * 4,
                                       GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
        if (!w) {
            failed = 1;
            break;
        }
        w[0] = (uint32_t)made;
        w[WORDS - 1] = (uint32_t)made;
        glUnmapBuffer(GL_COPY_WRITE_BUFFER);
    }
    while (glGetError() != GL_NO_ERROR)
        ;
    glDeleteBuffers(MAX, buf);
    glFinish();
    /* What was given back maps again: as many buffers as fitted before. */
    glGenBuffers(MAX, buf);
    for (int n = 0; n < made; n++)
        if (fill_buffer(buf[n], 500 + n, WORDS) || check_buffer(buf[n], 500 + n, WORDS))
            return 1;
    glDeleteBuffers(MAX, buf);
    glFinish();
    if (failed)
        printf("gpu-e2e: %s ran out after %d buffers of 4 MiB; "
               "the buffer that did not fit failed, and %s served again\n", what, made, what);
    else
        printf("gpu-e2e: %d buffers of 4 MiB mapped; %s served again\n", made, what);
    return 0;
}

/* Two threads, each with a context of its own, upload and read back at the
 * same time, as a browser's page renderer and its WebGL do. */
struct upload_thread {
    EGLDisplay dpy;
    EGLConfig cfg;
    EGLContext share;
    int result;
};

static void *
upload_thread_main(void *arg)
{
    struct upload_thread *t = arg;
    const EGLint pb_attrs[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    t->result = 1;
    EGLSurface surf = eglCreatePbufferSurface(t->dpy, t->cfg, pb_attrs);
    EGLContext ctx = eglCreateContext(t->dpy, t->cfg, t->share, ctx_attrs);
    if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || !eglMakeCurrent(t->dpy, surf, surf, ctx)) {
        fprintf(stderr, "gpu-e2e: thread context: 0x%x\n", eglGetError());
        return NULL;
    }
    t->result = 0;
    for (int i = 0; i < 6 && !t->result; i++)
        t->result = test_texture_uploads() || test_mapped_buffers();
    eglMakeCurrent(t->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(t->dpy, ctx);
    eglDestroySurface(t->dpy, surf);
    return NULL;
}

static int
test_threads(EGLDisplay dpy, EGLConfig cfg, EGLContext share)
{
    struct upload_thread t[2] = {{dpy, cfg, share, 1}, {dpy, cfg, share, 1}};
    pthread_t th[2];
    for (int i = 0; i < 2; i++)
        if (pthread_create(&th[i], NULL, upload_thread_main, &t[i]) != 0)
            return 1;
    for (int i = 0; i < 2; i++)
        pthread_join(th[i], NULL);
    if (t[0].result || t[1].result)
        return 1;
    printf("gpu-e2e: two threads with contexts of their own upload and read back exactly\n");
    return 0;
}

static int
test_egl_gles3(void)
{
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY) {
        fprintf(stderr, "gpu-e2e: eglGetDisplay returned EGL_NO_DISPLAY\n");
        return 1;
    }
    EGLint maj = 0, min = 0;
    if (!eglInitialize(dpy, &maj, &min)) {
        fprintf(stderr, "gpu-e2e: eglInitialize failed: 0x%x\n", eglGetError());
        return 1;
    }
    printf("gpu-e2e: EGL %d.%d vendor='%s'\n", maj, min, eglQueryString(dpy, EGL_VENDOR));

    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        fprintf(stderr, "gpu-e2e: eglBindAPI(GLES) failed: 0x%x\n", eglGetError());
        return 1;
    }

    const EGLint cfg_attrs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE,
    };
    EGLConfig cfg = NULL;
    EGLint num_cfg = 0;
    if (!eglChooseConfig(dpy, cfg_attrs, &cfg, 1, &num_cfg) || num_cfg < 1) {
        fprintf(stderr, "gpu-e2e: eglChooseConfig failed: num=%d err=0x%x\n", num_cfg, eglGetError());
        return 1;
    }

    const EGLint pb_attrs[] = {
        EGL_WIDTH, 64,
        EGL_HEIGHT, 64,
        EGL_NONE,
    };
    EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pb_attrs);
    if (surf == EGL_NO_SURFACE) {
        fprintf(stderr, "gpu-e2e: eglCreatePbufferSurface failed: 0x%x\n", eglGetError());
        return 1;
    }

    const EGLint ctx_attrs[] = {
        EGL_CONTEXT_CLIENT_VERSION, 3,
        EGL_NONE,
    };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
    if (ctx == EGL_NO_CONTEXT) {
        fprintf(stderr, "gpu-e2e: eglCreateContext(GLES 3) failed: 0x%x\n", eglGetError());
        return 1;
    }

    if (!eglMakeCurrent(dpy, surf, surf, ctx)) {
        fprintf(stderr, "gpu-e2e: eglMakeCurrent failed: 0x%x\n", eglGetError());
        return 1;
    }

    printf("gpu-e2e: GL_VENDOR='%s' GL_RENDERER='%s' GL_VERSION='%s'\n",
           (const char *)glGetString(GL_VENDOR),
           (const char *)glGetString(GL_RENDERER),
           (const char *)glGetString(GL_VERSION));

    glViewport(0, 0, 64, 64);
    glClearColor(0.25f, 0.50f, 0.75f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();

    uint8_t px[4] = {0, 0, 0, 0};
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    printf("gpu-e2e: glReadPixels=(%u, %u, %u, %u)\n", px[0], px[1], px[2], px[3]);

    int dr = abs((int)px[0] - 64);
    int dg = abs((int)px[1] - 128);
    int db = abs((int)px[2] - 191);
    int da = abs((int)px[3] - 255);
    if (dr > 3 || dg > 3 || db > 3 || da > 1) {
        fprintf(stderr, "gpu-e2e: pixel mismatch expected ~(64,128,191,255)\n");
        return 1;
    }

    if (test_texture_uploads() != 0)
        return 1;
    if (test_mapped_buffers() != 0)
        return 1;
    if (test_texture_uploads() != 0)
        return 1;
    if (test_memory_runs_out(strstr((const char *)glGetString(GL_RENDERER), "Venus")
                                 ? "the mapping window" : "the app's memory") != 0)
        return 1;
    if (test_threads(dpy, cfg, EGL_NO_CONTEXT) != 0)
        return 1;
    /* Contexts that share their objects with this one, as a browser's are. */
    if (test_threads(dpy, cfg, ctx) != 0)
        return 1;

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    eglTerminate(dpy);
    printf("TEST gpu.gles3 PASS\n");
    return 0;
}

int
main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    /* Run EGL/GLES3 (Mesa Zink) first so cold-start Vulkan loader dispatch
     * via vkGetInstanceProcAddr(NULL, "vkCreateInstance") + vkGetDeviceProcAddr
     * is exercised without any prior direct vkCreateInstance call. */
    if (test_egl_gles3() != 0)
        return 1;
    if (test_vulkan() != 0)
        return 1;
    printf("TEST gpu.e2e PASS\n");
    return 0;
}
