#pragma once

#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <vulkan/vulkan.h>

#include "core/Log.h"

// 引擎不链接 vulkan-1.lib，而是运行时从 vulkan-1.dll 动态加载入口函数。
// 这样只要装了显卡驱动就能运行，无需安装 Vulkan SDK。
#define VKE_VK_INSTANCE_FUNCTIONS(X)                    \
    X(vkCreateInstance)                                 \
    X(vkEnumerateInstanceExtensionProperties)           \
    X(vkEnumerateInstanceLayerProperties)               \
    X(vkDestroyInstance)                                \
    X(vkEnumeratePhysicalDevices)                       \
    X(vkEnumerateDeviceExtensionProperties)             \
    X(vkGetPhysicalDeviceProperties)                    \
    X(vkGetPhysicalDeviceFeatures)                      \
    X(vkGetPhysicalDeviceFormatProperties)              \
    X(vkGetPhysicalDeviceImageFormatProperties)         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)         \
    X(vkGetPhysicalDeviceMemoryProperties)              \
    X(vkGetPhysicalDeviceSurfaceSupportKHR)             \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)        \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)             \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)        \
    X(vkCreateDevice)                                   \
    X(vkGetDeviceProcAddr)                              \
    X(vkDestroySurfaceKHR)                              \
    X(vkCreateWin32SurfaceKHR)                          \
    X(vkCreateDebugUtilsMessengerEXT)                   \
    X(vkDestroyDebugUtilsMessengerEXT)

#define VKE_VK_DEVICE_FUNCTIONS(X)          \
    X(vkDestroyDevice)                      \
    X(vkGetDeviceQueue)                     \
    X(vkDeviceWaitIdle)                     \
    X(vkCreateSwapchainKHR)                 \
    X(vkDestroySwapchainKHR)                \
    X(vkGetSwapchainImagesKHR)              \
    X(vkAcquireNextImageKHR)                \
    X(vkQueuePresentKHR)                    \
    X(vkQueueSubmit)                        \
    X(vkQueueWaitIdle)                      \
    X(vkCreateImageView)                    \
    X(vkDestroyImageView)                   \
    X(vkCreateRenderPass)                   \
    X(vkDestroyRenderPass)                  \
    X(vkCreateFramebuffer)                  \
    X(vkDestroyFramebuffer)                 \
    X(vkCreateShaderModule)                 \
    X(vkDestroyShaderModule)                \
    X(vkCreatePipelineLayout)               \
    X(vkDestroyPipelineLayout)              \
    X(vkCreateGraphicsPipelines)            \
    X(vkCreateComputePipelines)             \
    X(vkDestroyPipeline)                    \
    X(vkCreatePipelineCache)                \
    X(vkDestroyPipelineCache)               \
    X(vkGetPipelineCacheData)               \
    X(vkCreateCommandPool)                  \
    X(vkDestroyCommandPool)                 \
    X(vkAllocateCommandBuffers)             \
    X(vkResetCommandBuffer)                 \
    X(vkBeginCommandBuffer)                 \
    X(vkEndCommandBuffer)                   \
    X(vkCmdBeginRenderPass)                 \
    X(vkCmdNextSubpass)                     \
    X(vkCmdEndRenderPass)                   \
    X(vkCmdBindPipeline)                    \
    X(vkCmdSetViewport)                     \
    X(vkCmdSetScissor)                      \
    X(vkCmdDraw)                            \
    X(vkCmdDrawIndexedIndirect)             \
    X(vkCmdFillBuffer)                      \
    X(vkCmdDispatch)                        \
    X(vkCmdDispatchIndirect)                \
    X(vkCreateSemaphore)                    \
    X(vkDestroySemaphore)                   \
    X(vkCreateFence)                        \
    X(vkDestroyFence)                       \
    X(vkWaitForFences)                      \
    X(vkResetFences)                        \
    X(vkCreateImage)                        \
    X(vkDestroyImage)                       \
    X(vkGetImageMemoryRequirements)         \
    X(vkCreateBuffer)                       \
    X(vkDestroyBuffer)                      \
    X(vkGetBufferMemoryRequirements)        \
    X(vkAllocateMemory)                     \
    X(vkFreeMemory)                         \
    X(vkBindImageMemory)                    \
    X(vkBindBufferMemory)                   \
    X(vkMapMemory)                          \
    X(vkUnmapMemory)                        \
    X(vkCmdBindVertexBuffers)               \
    X(vkCmdBindIndexBuffer)                 \
    X(vkCmdDrawIndexed)                     \
    X(vkCmdCopyBuffer)                      \
    X(vkCmdCopyBufferToImage)               \
    X(vkCmdCopyImage)                       \
    X(vkCmdCopyImageToBuffer)               \
    X(vkCmdBlitImage)                       \
    X(vkCmdPipelineBarrier)                 \
    X(vkCreateSampler)                      \
    X(vkDestroySampler)                     \
    X(vkCreateQueryPool)                    \
    X(vkDestroyQueryPool)                   \
    X(vkCmdResetQueryPool)                  \
    X(vkCmdWriteTimestamp)                  \
    X(vkGetQueryPoolResults)                \
    X(vkFreeDescriptorSets)                 \
    X(vkFlushMappedMemoryRanges)            \
    X(vkResetCommandPool)                   \
    X(vkFreeCommandBuffers)                 \
    X(vkCreateDescriptorSetLayout)          \
    X(vkDestroyDescriptorSetLayout)         \
    X(vkCreateDescriptorPool)               \
    X(vkDestroyDescriptorPool)              \
    X(vkAllocateDescriptorSets)             \
    X(vkUpdateDescriptorSets)               \
    X(vkCmdBindDescriptorSets)              \
    X(vkCmdPushConstants)

// 扩展 / 高版本核心函数：按需探测，缺失时允许引擎继续以光栅模式运行。
#define VKE_VK_OPTIONAL_GLOBAL_FUNCTIONS(X) \
    X(vkEnumerateInstanceVersion)

#define VKE_VK_OPTIONAL_INSTANCE_FUNCTIONS(X) \
    X(vkGetPhysicalDeviceFeatures2)           \
    X(vkGetPhysicalDeviceProperties2)

#define VKE_VK_OPTIONAL_DEVICE_FUNCTIONS(X)               \
    X(vkGetBufferDeviceAddress)                           \
    X(vkCreateAccelerationStructureKHR)                   \
    X(vkDestroyAccelerationStructureKHR)                  \
    X(vkGetAccelerationStructureBuildSizesKHR)            \
    X(vkCmdBuildAccelerationStructuresKHR)                \
    X(vkGetAccelerationStructureDeviceAddressKHR)         \
    X(vkCreateRayTracingPipelinesKHR)                     \
    X(vkGetRayTracingShaderGroupHandlesKHR)               \
    X(vkCmdTraceRaysKHR)

namespace vke::vk {

#define VKE_DECLARE_VK_FN(name) extern PFN_##name name;
VKE_VK_INSTANCE_FUNCTIONS(VKE_DECLARE_VK_FN)
VKE_VK_DEVICE_FUNCTIONS(VKE_DECLARE_VK_FN)
VKE_VK_OPTIONAL_GLOBAL_FUNCTIONS(VKE_DECLARE_VK_FN)
VKE_VK_OPTIONAL_INSTANCE_FUNCTIONS(VKE_DECLARE_VK_FN)
VKE_VK_OPTIONAL_DEVICE_FUNCTIONS(VKE_DECLARE_VK_FN)
#undef VKE_DECLARE_VK_FN

// 加载 vulkan-1.dll 与实例创建前的全局函数。
bool LoadGlobalFunctions();
// 加载实例级函数（需要已创建 VkInstance）。
bool LoadInstanceFunctions(VkInstance instance);
// 加载设备级函数（需要已创建 VkDevice）。
bool LoadDeviceFunctions(VkDevice device);

} // namespace vke::vk

#define VKE_VK_CHECK(expr)                                                     \
    do {                                                                       \
        VkResult vke_result = (expr);                                          \
        if (vke_result != VK_SUCCESS) {                                        \
            VKE_ERROR("Vulkan 调用失败 (%s) -> %d", #expr, (int)vke_result);   \
            return false;                                                      \
        }                                                                      \
    } while (0)
