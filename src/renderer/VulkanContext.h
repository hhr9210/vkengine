#pragma once

#include "renderer/VulkanFunctions.h"

#include <cstdint>
#include <vector>

namespace vke {

// 启动时探测到的 GPU 能力，用于决定实验模块是否可用。
struct GpuCapabilities {
    uint32_t instanceApiVersion = VK_API_VERSION_1_0;
    uint32_t deviceApiVersion = VK_API_VERSION_1_0;
    bool compute = false;
    // 是否拥有可与图形队列真正并行的独立计算队列。
    bool asyncCompute = false;
    bool bufferDeviceAddress = false;
    bool descriptorIndexing = false;
    bool accelerationStructure = false;
    bool rayTracingPipeline = false;
    bool rayQuery = false;
    // 逻辑设备是否真正启用了光追相关扩展（加速结构 / RayQuery / BDA）。
    bool rtExtensionsEnabled = false;
    // 是否启用了完整光线追踪管线（.rgen/.rmiss/.rchit）。
    bool rayTracingPipelineEnabled = false;
};

// Vulkan 设备上下文：实例、调试回调、窗口表面、物理设备与逻辑设备。
class VulkanContext {
public:
    VulkanContext() = default;
    ~VulkanContext();

    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    bool Init(void* hwnd, void* hinstance, bool enableValidation);
    void Shutdown();

    VkInstance Instance() const { return m_instance; }
    VkSurfaceKHR Surface() const { return m_surface; }
    VkPhysicalDevice PhysicalDevice() const { return m_physicalDevice; }
    VkDevice Device() const { return m_device; }
    VkQueue GraphicsQueue() const { return m_graphicsQueue; }
    VkQueue PresentQueue() const { return m_presentQueue; }
    VkQueue ComputeQueue() const { return m_computeQueue; }
    uint32_t GraphicsFamily() const { return m_graphicsFamily; }
    uint32_t PresentFamily() const { return m_presentFamily; }
    uint32_t ComputeFamily() const { return m_computeFamily; }
    // 计算队列是否独立于图形队列（可在同一帧与图形工作重叠执行）。
    bool AsyncComputeAvailable() const {
        return m_computeQueue != VK_NULL_HANDLE && m_computeQueue != m_graphicsQueue;
    }
    bool ValidationEnabled() const { return m_validationEnabled; }
    const VkPhysicalDeviceProperties& PhysicalDeviceProperties() const { return m_deviceProperties; }
    const GpuCapabilities& Capabilities() const { return m_capabilities; }

private:
    bool CreateInstance(bool enableValidation);
    bool CreateDebugMessenger();
    bool CreateSurface(void* hwnd, void* hinstance);
    bool PickPhysicalDevice();
    bool CreateLogicalDevice();
    // 查询队列、扩展与特性，填充 m_capabilities。
    void ProbeCapabilities();
    // 物理设备是否暴露指定设备扩展（使用 ProbeCapabilities 缓存的列表）。
    bool HasDeviceExtension(const char* name) const;

    VkInstance m_instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT m_debugMessenger = VK_NULL_HANDLE;
    VkSurfaceKHR m_surface = VK_NULL_HANDLE;
    VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
    VkDevice m_device = VK_NULL_HANDLE;
    VkQueue m_graphicsQueue = VK_NULL_HANDLE;
    VkQueue m_presentQueue = VK_NULL_HANDLE;
    VkQueue m_computeQueue = VK_NULL_HANDLE;
    uint32_t m_graphicsFamily = UINT32_MAX;
    uint32_t m_presentFamily = UINT32_MAX;
    uint32_t m_computeFamily = UINT32_MAX;
    // 图形队列族的可用队列数，用于判断能否额外分出计算队列。
    uint32_t m_graphicsQueueCount = 1;
    VkPhysicalDeviceProperties m_deviceProperties{};
    std::vector<VkExtensionProperties> m_deviceExtensions;
    GpuCapabilities m_capabilities;
    bool m_validationEnabled = false;
};

} // namespace vke
