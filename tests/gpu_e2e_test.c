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
 */

#include <dlfcn.h>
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
