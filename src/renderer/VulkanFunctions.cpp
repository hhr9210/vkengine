#include "renderer/VulkanFunctions.h"

#include "core/Log.h"

#include <windows.h>

namespace vke::vk {

#define VKE_DEFINE_VK_FN(name) PFN_##name name = nullptr;
VKE_VK_INSTANCE_FUNCTIONS(VKE_DEFINE_VK_FN)
VKE_VK_DEVICE_FUNCTIONS(VKE_DEFINE_VK_FN)
VKE_VK_OPTIONAL_GLOBAL_FUNCTIONS(VKE_DEFINE_VK_FN)
VKE_VK_OPTIONAL_INSTANCE_FUNCTIONS(VKE_DEFINE_VK_FN)
VKE_VK_OPTIONAL_DEVICE_FUNCTIONS(VKE_DEFINE_VK_FN)
#undef VKE_DEFINE_VK_FN

namespace {

HMODULE g_vulkanModule = nullptr;
PFN_vkGetInstanceProcAddr g_getInstanceProcAddr = nullptr;

} // namespace

bool LoadGlobalFunctions() {
    if (g_vulkanModule != nullptr) {
        return true;
    }

    g_vulkanModule = LoadLibraryW(L"vulkan-1.dll");
    if (!g_vulkanModule) {
        VKE_ERROR("无法加载 vulkan-1.dll，请确认已安装显卡驱动");
        return false;
    }

    g_getInstanceProcAddr =
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(g_vulkanModule, "vkGetInstanceProcAddr"));
    if (!g_getInstanceProcAddr) {
        VKE_ERROR("无法获取 vkGetInstanceProcAddr");
        return false;
    }

#define VKE_LOAD_GLOBAL(name)                                                                 \
    name = reinterpret_cast<PFN_##name>(g_getInstanceProcAddr(VK_NULL_HANDLE, #name));         \
    if (!name) {                                                                              \
        VKE_ERROR("缺少 Vulkan 全局函数: %s", #name);                                          \
        return false;                                                                         \
    }
    VKE_LOAD_GLOBAL(vkCreateInstance)
    VKE_LOAD_GLOBAL(vkEnumerateInstanceExtensionProperties)
    VKE_LOAD_GLOBAL(vkEnumerateInstanceLayerProperties)
#undef VKE_LOAD_GLOBAL

    // 1.1+ 才提供实例版本查询，缺失时按 1.0 处理。
    vkEnumerateInstanceVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        g_getInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    return true;
}

bool LoadInstanceFunctions(VkInstance instance) {
    if (!g_getInstanceProcAddr) {
        VKE_ERROR("Vulkan 动态库尚未加载");
        return false;
    }

#define VKE_LOAD_INSTANCE(name)                                                               \
    name = reinterpret_cast<PFN_##name>(g_getInstanceProcAddr(instance, #name));              \
    if (!name) {                                                                              \
        VKE_ERROR("缺少 Vulkan 实例函数: %s", #name);                                           \
        return false;                                                                         \
    }
    VKE_LOAD_INSTANCE(vkDestroyInstance)
    VKE_LOAD_INSTANCE(vkEnumeratePhysicalDevices)
    VKE_LOAD_INSTANCE(vkEnumerateDeviceExtensionProperties)
    VKE_LOAD_INSTANCE(vkGetPhysicalDeviceProperties)
    VKE_LOAD_INSTANCE(vkGetPhysicalDeviceFeatures)
    VKE_LOAD_INSTANCE(vkGetPhysicalDeviceFormatProperties)
    VKE_LOAD_INSTANCE(vkGetPhysicalDeviceImageFormatProperties)
    VKE_LOAD_INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties)
    VKE_LOAD_INSTANCE(vkGetPhysicalDeviceMemoryProperties)
    VKE_LOAD_INSTANCE(vkGetPhysicalDeviceSurfaceSupportKHR)
    VKE_LOAD_INSTANCE(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)
    VKE_LOAD_INSTANCE(vkGetPhysicalDeviceSurfaceFormatsKHR)
    VKE_LOAD_INSTANCE(vkGetPhysicalDeviceSurfacePresentModesKHR)
    VKE_LOAD_INSTANCE(vkCreateDevice)
    VKE_LOAD_INSTANCE(vkGetDeviceProcAddr)
    VKE_LOAD_INSTANCE(vkDestroySurfaceKHR)
    VKE_LOAD_INSTANCE(vkCreateWin32SurfaceKHR)
#undef VKE_LOAD_INSTANCE

    // 调试回调依赖 VK_EXT_debug_utils，缺失时允许降级运行。
    vkCreateDebugUtilsMessengerEXT = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        g_getInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
    vkDestroyDebugUtilsMessengerEXT = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
        g_getInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));

    // 高版本 / 扩展查询函数：仅探测，不要求存在。
#define VKE_LOAD_OPTIONAL_INSTANCE(name) \
    name = reinterpret_cast<PFN_##name>(g_getInstanceProcAddr(instance, #name));
    VKE_VK_OPTIONAL_INSTANCE_FUNCTIONS(VKE_LOAD_OPTIONAL_INSTANCE)
#undef VKE_LOAD_OPTIONAL_INSTANCE
    return true;
}

bool LoadDeviceFunctions(VkDevice device) {
    if (!vkGetDeviceProcAddr) {
        VKE_ERROR("vkGetDeviceProcAddr 尚未加载");
        return false;
    }

#define VKE_LOAD_DEVICE(name)                                                                 \
    name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));                  \
    if (!name) {                                                                              \
        VKE_ERROR("缺少 Vulkan 设备函数: %s", #name);                                          \
        return false;                                                                         \
    }
    VKE_VK_DEVICE_FUNCTIONS(VKE_LOAD_DEVICE)
#undef VKE_LOAD_DEVICE

    // 光追 / 设备地址等扩展函数：即使未启用扩展也尝试加载，供能力探测使用。
#define VKE_LOAD_OPTIONAL_DEVICE(name) \
    name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));
    VKE_VK_OPTIONAL_DEVICE_FUNCTIONS(VKE_LOAD_OPTIONAL_DEVICE)
#undef VKE_LOAD_OPTIONAL_DEVICE

    return true;
}

} // namespace vke::vk
