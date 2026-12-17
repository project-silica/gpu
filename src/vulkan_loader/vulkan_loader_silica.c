/*
 * Capability-native Vulkan 1.3 loader (`libvulkan.so.1`) for Silica OS.
 *
 * Unlike desktop Vulkan loaders that scan ambient filesystem paths
 * (`/usr/share/vulkan/icd.d`), Silica processes receive GPU access purely
 * through capabilities (`SLOT_GPU` + capability-scoped `rtld` library namespace).
 * This loader opens one driver via `dlopen`, negotiates ICD interface v7, and
 * forwards Vulkan global/instance/device entrypoints directly without handle
 * wrapping overhead. The driver is the first of `drivers` that has a device:
 * the GPU's where there is one to draw with, else the software one.
 */

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define VK_EXPORT __attribute__((visibility("default")))

typedef int32_t VkResult;
typedef uint32_t VkFlags;
typedef void (*PFN_vkVoidFunction)(void);

typedef struct VkInstance_T *VkInstance;
typedef struct VkPhysicalDevice_T *VkPhysicalDevice;
typedef struct VkDevice_T *VkDevice;
typedef struct VkInstanceCreateInfo VkInstanceCreateInfo;
typedef struct VkAllocationCallbacks VkAllocationCallbacks;
typedef struct VkExtensionProperties VkExtensionProperties;
typedef struct VkLayerProperties VkLayerProperties;
typedef struct VkDeviceCreateInfo VkDeviceCreateInfo;

#define VK_SUCCESS 0
#define VK_ERROR_INITIALIZATION_FAILED (-3)
#define VK_ERROR_INCOMPATIBLE_DRIVER (-9)
#define VK_MAKE_API_VERSION(variant, major, minor, patch) \
    ((((uint32_t)(variant)) << 29U) | (((uint32_t)(major)) << 22U) | \
     (((uint32_t)(minor)) << 12U) | ((uint32_t)(patch)))

typedef VkResult (*PFN_vk_icdNegotiateLoaderICDInterfaceVersion)(uint32_t *pVersion);
typedef PFN_vkVoidFunction (*PFN_vk_icdGetInstanceProcAddr)(VkInstance instance, const char *pName);
typedef PFN_vkVoidFunction (*PFN_vkGetDeviceProcAddr)(VkDevice device, const char *pName);
typedef VkResult (*PFN_vkEnumerateInstanceVersion)(uint32_t *pApiVersion);
typedef VkResult (*PFN_vkEnumerateInstanceExtensionProperties)(
    const char *pLayerName, uint32_t *pPropertyCount, VkExtensionProperties *pProperties);
typedef VkResult (*PFN_vkEnumerateInstanceLayerProperties)(
    uint32_t *pPropertyCount, VkLayerProperties *pProperties);
typedef VkResult (*PFN_vkCreateInstance)(
    const VkInstanceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkInstance *pInstance);
typedef void (*PFN_vkDestroyInstance)(
    VkInstance instance, const VkAllocationCallbacks *pAllocator);
typedef VkResult (*PFN_vkEnumeratePhysicalDevices)(
    VkInstance instance, uint32_t *pPhysicalDeviceCount, VkPhysicalDevice *pPhysicalDevices);
typedef VkResult (*PFN_vkCreateDevice)(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkDevice *pDevice);
typedef void (*PFN_vkDestroyDevice)(
    VkDevice device, const VkAllocationCallbacks *pAllocator);

static pthread_once_t g_icd_once = PTHREAD_ONCE_INIT;
static void *g_icd_dl = NULL;
static PFN_vk_icdGetInstanceProcAddr g_icd_gipa = NULL;
static PFN_vkGetDeviceProcAddr g_icd_gdpa = NULL;

static const char *const drivers[] = {
    "libvulkan_silica.so",
    "libvulkan_lvp.so",
};

/* What the probe asks an instance for: nothing. */
struct VkInstanceCreateInfo {
    int32_t sType;
    const void *pNext;
    VkFlags flags;
    const void *pApplicationInfo;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
};
#define VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO 1

static int
has_device(PFN_vk_icdGetInstanceProcAddr gipa)
{
    PFN_vkCreateInstance create =
        (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    const VkInstanceCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
    };
    VkInstance instance = NULL;
    if (!create || create(&info, NULL, &instance) != VK_SUCCESS || !instance)
        return 0;

    PFN_vkEnumeratePhysicalDevices enumerate =
        (PFN_vkEnumeratePhysicalDevices)gipa(instance, "vkEnumeratePhysicalDevices");
    uint32_t count = 0;
    const int found =
        enumerate && enumerate(instance, &count, NULL) == VK_SUCCESS && count > 0;

    PFN_vkDestroyInstance destroy =
        (PFN_vkDestroyInstance)gipa(instance, "vkDestroyInstance");
    if (destroy)
        destroy(instance, NULL);
    return found;
}

static int
open_driver(const char *name)
{
    g_icd_dl = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    if (!g_icd_dl)
        return 0;

    PFN_vk_icdNegotiateLoaderICDInterfaceVersion negotiate =
        (PFN_vk_icdNegotiateLoaderICDInterfaceVersion)dlsym(
            g_icd_dl, "vk_icdNegotiateLoaderICDInterfaceVersion");
    if (negotiate) {
        uint32_t ver = 7;
        (void)negotiate(&ver);
    }

    g_icd_gipa = (PFN_vk_icdGetInstanceProcAddr)dlsym(
        g_icd_dl, "vk_icdGetInstanceProcAddr");
    if (g_icd_gipa && has_device(g_icd_gipa))
        return 1;

    g_icd_gipa = NULL;
    dlclose(g_icd_dl);
    g_icd_dl = NULL;
    return 0;
}

static void
silica_vk_loader_init(void)
{
    for (size_t i = 0; i < sizeof(drivers) / sizeof(drivers[0]); i++) {
        if (open_driver(drivers[i]))
            return;
    }
}

static inline PFN_vk_icdGetInstanceProcAddr
ensure_icd(void)
{
    pthread_once(&g_icd_once, silica_vk_loader_init);
    return g_icd_gipa;
}

VK_EXPORT VkResult vkEnumerateInstanceVersion(uint32_t *pApiVersion);
VK_EXPORT VkResult vkEnumerateInstanceExtensionProperties(
    const char *pLayerName, uint32_t *pPropertyCount, VkExtensionProperties *pProperties);
VK_EXPORT VkResult vkEnumerateInstanceLayerProperties(
    uint32_t *pPropertyCount, VkLayerProperties *pProperties);
VK_EXPORT VkResult vkCreateInstance(
    const VkInstanceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkInstance *pInstance);

VK_EXPORT PFN_vkVoidFunction
vkGetInstanceProcAddr(VkInstance instance, const char *pName)
{
    if (!pName)
        return NULL;

    if (strcmp(pName, "vkGetInstanceProcAddr") == 0)
        return (PFN_vkVoidFunction)vkGetInstanceProcAddr;

    if (!instance) {
        if (strcmp(pName, "vkCreateInstance") == 0)
            return (PFN_vkVoidFunction)vkCreateInstance;
        if (strcmp(pName, "vkEnumerateInstanceVersion") == 0)
            return (PFN_vkVoidFunction)vkEnumerateInstanceVersion;
        if (strcmp(pName, "vkEnumerateInstanceExtensionProperties") == 0)
            return (PFN_vkVoidFunction)vkEnumerateInstanceExtensionProperties;
        if (strcmp(pName, "vkEnumerateInstanceLayerProperties") == 0)
            return (PFN_vkVoidFunction)vkEnumerateInstanceLayerProperties;
    }

    PFN_vk_icdGetInstanceProcAddr gipa = ensure_icd();
    if (!gipa)
        return NULL;

    if (instance && !__atomic_load_n(&g_icd_gdpa, __ATOMIC_ACQUIRE)) {
        PFN_vkGetDeviceProcAddr gdpa =
            (PFN_vkGetDeviceProcAddr)gipa(instance, "vkGetDeviceProcAddr");
        if (gdpa)
            __atomic_store_n(&g_icd_gdpa, gdpa, __ATOMIC_RELEASE);
    }

    if (instance && strcmp(pName, "vkGetDeviceProcAddr") == 0) {
        PFN_vkGetDeviceProcAddr gdpa =
            __atomic_load_n(&g_icd_gdpa, __ATOMIC_ACQUIRE);
        if (!gdpa) {
            gdpa = (PFN_vkGetDeviceProcAddr)gipa(instance, pName);
            if (gdpa)
                __atomic_store_n(&g_icd_gdpa, gdpa, __ATOMIC_RELEASE);
        }
        return (PFN_vkVoidFunction)gdpa;
    }

    return gipa(instance, pName);
}

VK_EXPORT PFN_vkVoidFunction
vkGetDeviceProcAddr(VkDevice device, const char *pName)
{
    if (!device || !pName)
        return NULL;
    if (strcmp(pName, "vkGetDeviceProcAddr") == 0)
        return (PFN_vkVoidFunction)vkGetDeviceProcAddr;
    PFN_vkGetDeviceProcAddr gdpa = __atomic_load_n(&g_icd_gdpa, __ATOMIC_ACQUIRE);
    if (!gdpa)
        return NULL;
    return gdpa(device, pName);
}

VK_EXPORT VkResult
vkEnumerateInstanceVersion(uint32_t *pApiVersion)
{
    if (!pApiVersion)
        return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vk_icdGetInstanceProcAddr gipa = ensure_icd();
    if (!gipa) {
        *pApiVersion = VK_MAKE_API_VERSION(0, 1, 0, 0);
        return VK_SUCCESS;
    }
    PFN_vkEnumerateInstanceVersion fn =
        (PFN_vkEnumerateInstanceVersion)gipa(NULL, "vkEnumerateInstanceVersion");
    if (!fn) {
        *pApiVersion = VK_MAKE_API_VERSION(0, 1, 0, 0);
        return VK_SUCCESS;
    }
    return fn(pApiVersion);
}

VK_EXPORT VkResult
vkEnumerateInstanceExtensionProperties(
    const char *pLayerName,
    uint32_t *pPropertyCount,
    VkExtensionProperties *pProperties)
{
    if (!pPropertyCount)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (pLayerName && pLayerName[0]) {
        *pPropertyCount = 0;
        return VK_SUCCESS;
    }
    PFN_vk_icdGetInstanceProcAddr gipa = ensure_icd();
    if (!gipa) {
        *pPropertyCount = 0;
        return VK_SUCCESS;
    }
    PFN_vkEnumerateInstanceExtensionProperties fn =
        (PFN_vkEnumerateInstanceExtensionProperties)gipa(
            NULL, "vkEnumerateInstanceExtensionProperties");
    if (!fn) {
        *pPropertyCount = 0;
        return VK_SUCCESS;
    }
    return fn(pLayerName, pPropertyCount, pProperties);
}

VK_EXPORT VkResult
vkEnumerateInstanceLayerProperties(
    uint32_t *pPropertyCount,
    VkLayerProperties *pProperties)
{
    (void)pProperties;
    if (!pPropertyCount)
        return VK_ERROR_INITIALIZATION_FAILED;
    *pPropertyCount = 0;
    return VK_SUCCESS;
}

VK_EXPORT VkResult
vkCreateInstance(
    const VkInstanceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkInstance *pInstance)
{
    PFN_vk_icdGetInstanceProcAddr gipa = ensure_icd();
    if (!gipa)
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    PFN_vkCreateInstance fn =
        (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    if (!fn)
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    VkResult r = fn(pCreateInfo, pAllocator, pInstance);
    if (r == VK_SUCCESS && pInstance && *pInstance) {
        PFN_vkGetDeviceProcAddr gdpa =
            (PFN_vkGetDeviceProcAddr)gipa(*pInstance, "vkGetDeviceProcAddr");
        if (gdpa)
            __atomic_store_n(&g_icd_gdpa, gdpa, __ATOMIC_RELEASE);
    }
    return r;
}

VK_EXPORT void
vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks *pAllocator)
{
    if (!instance)
        return;
    PFN_vk_icdGetInstanceProcAddr gipa = ensure_icd();
    if (!gipa)
        return;
    PFN_vkDestroyInstance fn =
        (PFN_vkDestroyInstance)gipa(instance, "vkDestroyInstance");
    if (fn)
        fn(instance, pAllocator);
}

VK_EXPORT VkResult
vkEnumeratePhysicalDevices(
    VkInstance instance,
    uint32_t *pPhysicalDeviceCount,
    VkPhysicalDevice *pPhysicalDevices)
{
    PFN_vk_icdGetInstanceProcAddr gipa = ensure_icd();
    if (!gipa || !instance)
        return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkEnumeratePhysicalDevices fn =
        (PFN_vkEnumeratePhysicalDevices)gipa(instance, "vkEnumeratePhysicalDevices");
    if (!fn)
        return VK_ERROR_INITIALIZATION_FAILED;
    return fn(instance, pPhysicalDeviceCount, pPhysicalDevices);
}

VK_EXPORT VkResult
vkCreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkDevice *pDevice)
{
    (void)physicalDevice;
    (void)pCreateInfo;
    (void)pAllocator;
    (void)pDevice;
    /* Callers resolve vkCreateDevice via vkGetInstanceProcAddr(instance, "vkCreateDevice"). */
    return VK_ERROR_INITIALIZATION_FAILED;
}

VK_EXPORT void
vkDestroyDevice(VkDevice device, const VkAllocationCallbacks *pAllocator)
{
    PFN_vkGetDeviceProcAddr gdpa = __atomic_load_n(&g_icd_gdpa, __ATOMIC_ACQUIRE);
    if (!device || !gdpa)
        return;
    PFN_vkDestroyDevice fn =
        (PFN_vkDestroyDevice)gdpa(device, "vkDestroyDevice");
    if (fn)
        fn(device, pAllocator);
}
