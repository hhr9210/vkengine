#include "renderer/VulkanContext.h"

#include "core/Log.h"

#include <algorithm>
#include <cstring>

namespace vke {
namespace {

constexpr const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";

bool IsValidationLayerAvailable() {
    uint32_t count = 0;
    if (vk::vkEnumerateInstanceLayerProperties(&count, nullptr) != VK_SUCCESS || count == 0) {
        return false;
    }
    std::vector<VkLayerProperties> layers(count);
    vk::vkEnumerateInstanceLayerProperties(&count, layers.data());
    for (const auto& layer : layers) {
        if (std::strcmp(layer.layerName, kValidationLayer) == 0) {
            return true;
        }
    }
    return false;
}

VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                             VkDebugUtilsMessageTypeFlagsEXT /*types*/,
                                             const VkDebugUtilsMessengerCallbackDataEXT* data,
                                             void* /*userData*/) {
    const char* level = "INFO";
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        level = "ERROR";
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        level = "WARN";
    }
    VKE_LOG("[validation][%s] %s", level, data->pMessage);
    return VK_FALSE;
}

struct QueueFamilies {
    uint32_t graphics = UINT32_MAX;
    uint32_t present = UINT32_MAX;
    uint32_t compute = UINT32_MAX;
    uint32_t graphicsQueueCount = 1;
    bool Complete() const { return graphics != UINT32_MAX && present != UINT32_MAX; }
};

QueueFamilies QueryQueueFamilies(VkPhysicalDevice device, VkSurfaceKHR surface) {
    QueueFamilies result;

    uint32_t count = 0;
    vk::vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
    if (count == 0) {
        return result;
    }

    std::vector<VkQueueFamilyProperties> families(count);
    vk::vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families.data());

    // 优先选择不带图形能力的独立计算族，这样 compute 提交能与图形工作真正并行。
    uint32_t dedicatedCompute = UINT32_MAX;
    uint32_t anyCompute = UINT32_MAX;
    for (uint32_t i = 0; i < count; ++i) {
        VkBool32 presentSupport = VK_FALSE;
        vk::vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface, &presentSupport);

        if (result.graphics == UINT32_MAX && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            result.graphics = i;
            result.graphicsQueueCount = families[i].queueCount;
        }
        if (result.present == UINT32_MAX && presentSupport == VK_TRUE) {
            result.present = i;
        }
        if ((families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0) {
            if (anyCompute == UINT32_MAX) {
                anyCompute = i;
            }
            if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0 &&
                dedicatedCompute == UINT32_MAX) {
                dedicatedCompute = i;
            }
        }
    }
    if (dedicatedCompute != UINT32_MAX) {
        result.compute = dedicatedCompute;
    } else if (result.graphics != UINT32_MAX) {
        // 没有独立计算族时退回图形族（后续按队列数决定能否分出第二个队列）。
        result.compute = result.graphics;
    } else {
        result.compute = anyCompute;
    }
    return result;
}

} // namespace

VulkanContext::~VulkanContext() {
    Shutdown();
}

bool VulkanContext::Init(void* hwnd, void* hinstance, bool enableValidation) {
    if (!vk::LoadGlobalFunctions()) {
        return false;
    }
    if (!CreateInstance(enableValidation)) {
        return false;
    }
    if (!vk::LoadInstanceFunctions(m_instance)) {
        return false;
    }
    if (m_validationEnabled && !CreateDebugMessenger()) {
        return false;
    }
    if (!CreateSurface(hwnd, hinstance)) {
        return false;
    }
    if (!PickPhysicalDevice()) {
        return false;
    }
    if (!CreateLogicalDevice()) {
        return false;
    }
    return true;
}

bool VulkanContext::CreateInstance(bool enableValidation) {
    m_validationEnabled = enableValidation && IsValidationLayerAvailable();
    if (enableValidation && !m_validationEnabled) {
        VKE_LOG("请求了校验层，但系统未安装 VK_LAYER_KHRONOS_validation，继续以无校验模式运行");
    }

    // 驱动支持的实例版本可能高于 1.0；在 1.3 以内取最大值，便于后续
    // 使用 features2 / 光追等 1.1+ 核心接口。
    uint32_t driverApi = VK_API_VERSION_1_0;
    if (vk::vkEnumerateInstanceVersion) {
        uint32_t version = VK_API_VERSION_1_0;
        if (vk::vkEnumerateInstanceVersion(&version) == VK_SUCCESS) {
            driverApi = version;
        }
    }
    const uint32_t requestedApi = std::min(driverApi, static_cast<uint32_t>(VK_API_VERSION_1_3));
    m_capabilities.instanceApiVersion = requestedApi;

    VkApplicationInfo appInfo{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    appInfo.pApplicationName = "vkengine triangle";
    appInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.pEngineName = "vkengine";
    appInfo.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.apiVersion = requestedApi;

    std::vector<const char*> extensions{
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
    };
    if (m_validationEnabled) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    VkInstanceCreateInfo createInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    createInfo.pApplicationInfo = &appInfo;
    createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    createInfo.ppEnabledExtensionNames = extensions.data();
    if (m_validationEnabled) {
        createInfo.enabledLayerCount = 1;
        createInfo.ppEnabledLayerNames = &kValidationLayer;
    }

    VKE_VK_CHECK(vk::vkCreateInstance(&createInfo, nullptr, &m_instance));

    uint32_t extensionCount = 0;
    vk::vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, nullptr);
    VKE_LOG("Vulkan 实例创建成功（实例扩展 %u 个，API %u.%u，驱动上限 %u.%u，校验层: %s）",
            extensionCount, VK_API_VERSION_MAJOR(requestedApi), VK_API_VERSION_MINOR(requestedApi),
            VK_API_VERSION_MAJOR(driverApi), VK_API_VERSION_MINOR(driverApi),
            m_validationEnabled ? "开启" : "关闭");
    return true;
}

bool VulkanContext::CreateDebugMessenger() {
    if (!vk::vkCreateDebugUtilsMessengerEXT) {
        VKE_LOG("vkCreateDebugUtilsMessengerEXT 不可用，跳过调试回调");
        return true;
    }

    VkDebugUtilsMessengerCreateInfoEXT createInfo{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    createInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                 VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    createInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    createInfo.pfnUserCallback = &DebugCallback;

    VKE_VK_CHECK(vk::vkCreateDebugUtilsMessengerEXT(m_instance, &createInfo, nullptr, &m_debugMessenger));
    return true;
}

bool VulkanContext::CreateSurface(void* hwnd, void* hinstance) {
    VkWin32SurfaceCreateInfoKHR createInfo{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    createInfo.hinstance = static_cast<HINSTANCE>(hinstance);
    createInfo.hwnd = static_cast<HWND>(hwnd);

    VKE_VK_CHECK(vk::vkCreateWin32SurfaceKHR(m_instance, &createInfo, nullptr, &m_surface));
    return true;
}

bool VulkanContext::PickPhysicalDevice() {
    uint32_t deviceCount = 0;
    vk::vkEnumeratePhysicalDevices(m_instance, &deviceCount, nullptr);
    if (deviceCount == 0) {
        VKE_ERROR("未找到支持 Vulkan 的物理设备");
        return false;
    }

    std::vector<VkPhysicalDevice> devices(deviceCount);
    vk::vkEnumeratePhysicalDevices(m_instance, &deviceCount, devices.data());

    int bestScore = -1;
    for (VkPhysicalDevice device : devices) {
        VkPhysicalDeviceProperties properties{};
        vk::vkGetPhysicalDeviceProperties(device, &properties);

        const QueueFamilies families = QueryQueueFamilies(device, m_surface);
        if (!families.Complete()) {
            continue;
        }

        int score = 100;
        if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            score = 1000;
        } else if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
            score = 500;
        }

        if (score > bestScore) {
            bestScore = score;
            m_physicalDevice = device;
            m_deviceProperties = properties;
            m_graphicsFamily = families.graphics;
            m_presentFamily = families.present;
            m_computeFamily = families.compute;
            m_graphicsQueueCount = families.graphicsQueueCount;
        }
    }

    if (m_physicalDevice == VK_NULL_HANDLE) {
        VKE_ERROR("没有同时支持图形队列与窗口呈现的物理设备");
        return false;
    }

    VKE_LOG("选用 GPU: %s (API %u.%u.%u)", m_deviceProperties.deviceName,
            VK_VERSION_MAJOR(m_deviceProperties.apiVersion),
            VK_VERSION_MINOR(m_deviceProperties.apiVersion),
            VK_VERSION_PATCH(m_deviceProperties.apiVersion));
    ProbeCapabilities();
    return true;
}

void VulkanContext::ProbeCapabilities() {
    m_capabilities.deviceApiVersion = m_deviceProperties.apiVersion;

    // 图形队列是否同时具备 Compute 能力（几乎所有现代 GPU 都满足）。
    uint32_t familyCount = 0;
    vk::vkGetPhysicalDeviceQueueFamilyProperties(m_physicalDevice, &familyCount, nullptr);
    if (familyCount > 0 && m_graphicsFamily < familyCount) {
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vk::vkGetPhysicalDeviceQueueFamilyProperties(m_physicalDevice, &familyCount,
                                                     families.data());
        m_capabilities.compute =
            (families[m_graphicsFamily].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
    }

    // 设备扩展：缓存列表，供逻辑设备创建时决定启用哪些光追扩展。
    uint32_t extensionCount = 0;
    vk::vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &extensionCount, nullptr);
    m_deviceExtensions.resize(extensionCount);
    if (extensionCount > 0) {
        vk::vkEnumerateDeviceExtensionProperties(m_physicalDevice, nullptr, &extensionCount,
                                                 m_deviceExtensions.data());
    }
    m_capabilities.accelerationStructure =
        HasDeviceExtension(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
    m_capabilities.rayTracingPipeline =
        HasDeviceExtension(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
    m_capabilities.rayQuery = HasDeviceExtension(VK_KHR_RAY_QUERY_EXTENSION_NAME);
    const bool hasBufferAddressExtension =
        HasDeviceExtension(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
    const bool hasDescriptorIndexingExtension =
        HasDeviceExtension(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);

    // Vulkan 1.2+ 可直接查询核心特性；更老的驱动退回扩展存在性判断。
    if (m_capabilities.deviceApiVersion >= VK_API_VERSION_1_2 &&
        vk::vkGetPhysicalDeviceFeatures2 != nullptr && m_capabilities.instanceApiVersion >= VK_API_VERSION_1_1) {
        VkPhysicalDeviceVulkan12Features features12{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceFeatures2 features2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        features2.pNext = &features12;
        vk::vkGetPhysicalDeviceFeatures2(m_physicalDevice, &features2);
        m_capabilities.bufferDeviceAddress =
            features12.bufferDeviceAddress == VK_TRUE || hasBufferAddressExtension;
        m_capabilities.descriptorIndexing =
            features12.descriptorIndexing == VK_TRUE || hasDescriptorIndexingExtension;
    } else {
        m_capabilities.bufferDeviceAddress = hasBufferAddressExtension;
        m_capabilities.descriptorIndexing = hasDescriptorIndexingExtension;
    }

    VKE_LOG("GPU 能力: API %u.%u / 设备 %u.%u | Compute %s | BDA %s | DescriptorIndexing %s",
            VK_API_VERSION_MAJOR(m_capabilities.instanceApiVersion),
            VK_API_VERSION_MINOR(m_capabilities.instanceApiVersion),
            VK_API_VERSION_MAJOR(m_capabilities.deviceApiVersion),
            VK_API_VERSION_MINOR(m_capabilities.deviceApiVersion),
            m_capabilities.compute ? "支持" : "不支持",
            m_capabilities.bufferDeviceAddress ? "支持" : "不支持",
            m_capabilities.descriptorIndexing ? "支持" : "不支持");
    VKE_LOG("光追能力: RayQuery %s | RT Pipeline %s | AccelerationStructure %s（设备扩展在创建逻辑设备时启用）",
            m_capabilities.rayQuery ? "支持" : "不支持",
            m_capabilities.rayTracingPipeline ? "支持" : "不支持",
            m_capabilities.accelerationStructure ? "支持" : "不支持");
}

bool VulkanContext::HasDeviceExtension(const char* name) const {
    for (const VkExtensionProperties& extension : m_deviceExtensions) {
        if (std::strcmp(extension.extensionName, name) == 0) {
            return true;
        }
    }
    return false;
}

bool VulkanContext::CreateLogicalDevice() {
    const float queuePriorities[2] = {1.0f, 1.0f};

    // 队列请求：图形族在需要时可额外提供第二个队列作为 compute 队列，
    // 否则使用独立计算族；呈现族单独计入（与已有族去重）。
    struct QueueRequest {
        uint32_t family = UINT32_MAX;
        uint32_t count = 1;
    };
    std::vector<QueueRequest> requests;
    auto addRequest = [&requests](uint32_t family, uint32_t count) {
        if (family == UINT32_MAX) {
            return;
        }
        for (QueueRequest& request : requests) {
            if (request.family == family) {
                request.count = std::max(request.count, count);
                return;
            }
        }
        requests.push_back({family, count});
    };
    const bool sharedComputeFamily = m_computeFamily == m_graphicsFamily;
    const uint32_t graphicsCount =
        (sharedComputeFamily && m_graphicsQueueCount >= 2) ? 2u : 1u;
    addRequest(m_graphicsFamily, graphicsCount);
    addRequest(m_presentFamily, 1u);
    addRequest(m_computeFamily, 1u);

    std::vector<VkDeviceQueueCreateInfo> queueCreateInfos;
    queueCreateInfos.reserve(requests.size());
    for (const QueueRequest& request : requests) {
        VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queueInfo.queueFamilyIndex = request.family;
        queueInfo.queueCount = request.count;
        queueInfo.pQueuePriorities = queuePriorities;
        queueCreateInfos.push_back(queueInfo);
    }

    // 各向异性过滤需要显式启用设备特性。
    VkPhysicalDeviceFeatures supportedFeatures{};
    vk::vkGetPhysicalDeviceFeatures(m_physicalDevice, &supportedFeatures);

    std::vector<const char*> deviceExtensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    // 光追扩展：加速结构依赖 deferred_host_operations，BDA 使用 Vulkan 1.2 核心特性。
    const bool hasDeferredHost =
        HasDeviceExtension(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    const bool hasRayQueryExtension = HasDeviceExtension(VK_KHR_RAY_QUERY_EXTENSION_NAME);
    const bool hasRayTracingPipelineExtension =
        HasDeviceExtension(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
    bool enableRt = m_capabilities.accelerationStructure && m_capabilities.bufferDeviceAddress &&
                    hasDeferredHost && m_capabilities.deviceApiVersion >= VK_API_VERSION_1_2 &&
                    vk::vkGetPhysicalDeviceFeatures2 != nullptr;

    VkPhysicalDeviceFeatures2 features2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceVulkan12Features features12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationFeatures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceRayTracingPipelineFeaturesKHR rayTracingFeatures{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR};
    bool enableRtPipeline = false;

    if (enableRt) {
        // 先查询实际支持，避免启用未支持的特性导致设备创建失败。
        VkPhysicalDeviceVulkan12Features supported12{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceAccelerationStructureFeaturesKHR supportedAcceleration{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
        VkPhysicalDeviceRayQueryFeaturesKHR supportedRayQuery{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
        VkPhysicalDeviceRayTracingPipelineFeaturesKHR supportedRayTracing{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR};
        VkPhysicalDeviceFeatures2 supported2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        supported2.pNext = &supported12;
        supported12.pNext = &supportedAcceleration;
        supportedAcceleration.pNext = &supportedRayQuery;
        supportedRayQuery.pNext = &supportedRayTracing;
        vk::vkGetPhysicalDeviceFeatures2(m_physicalDevice, &supported2);

        enableRt = supportedAcceleration.accelerationStructure && supported12.bufferDeviceAddress;
        if (enableRt) {
            features2.features.samplerAnisotropy = supportedFeatures.samplerAnisotropy;
            // 光追着色器通过 buffer_reference 读取顶点数据，需要 64 位整数支持。
            features2.features.shaderInt64 = supportedFeatures.shaderInt64;
            features12.bufferDeviceAddress = VK_TRUE;
            accelerationFeatures.accelerationStructure = VK_TRUE;
            features2.pNext = &features12;
            features12.pNext = &accelerationFeatures;
            deviceExtensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
            deviceExtensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);

            VkBaseOutStructure* chainTail = reinterpret_cast<VkBaseOutStructure*>(&accelerationFeatures);
            if (hasRayQueryExtension && supportedRayQuery.rayQuery) {
                rayQueryFeatures.rayQuery = VK_TRUE;
                chainTail->pNext = reinterpret_cast<VkBaseOutStructure*>(&rayQueryFeatures);
                chainTail = reinterpret_cast<VkBaseOutStructure*>(&rayQueryFeatures);
                deviceExtensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
            }

            // 完整光追管线：.rgen/.rmiss/.rchit 通过 SBT 调度。
            enableRtPipeline = hasRayTracingPipelineExtension &&
                               supportedRayTracing.rayTracingPipeline &&
                               supportedFeatures.shaderInt64;
            if (enableRtPipeline) {
                rayTracingFeatures.rayTracingPipeline = VK_TRUE;
                chainTail->pNext = reinterpret_cast<VkBaseOutStructure*>(&rayTracingFeatures);
                deviceExtensions.push_back(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
                if (HasDeviceExtension(VK_KHR_SPIRV_1_4_EXTENSION_NAME)) {
                    deviceExtensions.push_back(VK_KHR_SPIRV_1_4_EXTENSION_NAME);
                }
                if (HasDeviceExtension(VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME)) {
                    deviceExtensions.push_back(VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME);
                }
            }
        }
    }

    VkPhysicalDeviceFeatures enabledFeatures{};
    enabledFeatures.samplerAnisotropy = supportedFeatures.samplerAnisotropy;

    VkDeviceCreateInfo createInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    createInfo.queueCreateInfoCount = static_cast<uint32_t>(queueCreateInfos.size());
    createInfo.pQueueCreateInfos = queueCreateInfos.data();
    createInfo.enabledExtensionCount = static_cast<uint32_t>(deviceExtensions.size());
    createInfo.ppEnabledExtensionNames = deviceExtensions.data();
    if (enableRt) {
        createInfo.pNext = &features2;
    } else {
        createInfo.pEnabledFeatures = &enabledFeatures;
    }

    VkResult result = vk::vkCreateDevice(m_physicalDevice, &createInfo, nullptr, &m_device);
    if (result != VK_SUCCESS && enableRt) {
        // 部分驱动对扩展组合较敏感，失败时退回纯光栅设备，保证引擎可运行。
        VKE_LOG("启用光追设备扩展失败 (%d)，回退到纯光栅模式", static_cast<int>(result));
        enableRt = false;
        deviceExtensions.assign(1, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        createInfo.pNext = nullptr;
        createInfo.pEnabledFeatures = &enabledFeatures;
        createInfo.enabledExtensionCount = 1;
        createInfo.ppEnabledExtensionNames = deviceExtensions.data();
        result = vk::vkCreateDevice(m_physicalDevice, &createInfo, nullptr, &m_device);
    }
    if (result != VK_SUCCESS) {
        VKE_ERROR("创建逻辑设备失败: %d", static_cast<int>(result));
        return false;
    }
    m_capabilities.rtExtensionsEnabled = enableRt;
    m_capabilities.rayTracingPipelineEnabled = enableRt && enableRtPipeline;

    if (!vk::LoadDeviceFunctions(m_device)) {
        return false;
    }

    vk::vkGetDeviceQueue(m_device, m_graphicsFamily, 0, &m_graphicsQueue);
    vk::vkGetDeviceQueue(m_device, m_presentFamily, 0, &m_presentQueue);
    if (m_computeFamily == m_graphicsFamily) {
        if (m_graphicsQueueCount >= 2) {
            vk::vkGetDeviceQueue(m_device, m_computeFamily, 1, &m_computeQueue);
        } else {
            m_computeQueue = m_graphicsQueue;
        }
    } else {
        vk::vkGetDeviceQueue(m_device, m_computeFamily, 0, &m_computeQueue);
    }
    m_capabilities.asyncCompute = AsyncComputeAvailable();
    VKE_LOG("队列分配: Graphics 族 %u / Present 族 %u / Compute 族 %u（异步计算: %s）",
            m_graphicsFamily, m_presentFamily, m_computeFamily,
            m_capabilities.asyncCompute ? "可用" : "不可用");

    VKE_LOG("光追设备扩展: %s", enableRt ? "已启用（AccelerationStructure / RayQuery）" : "未启用");
    VKE_LOG("光追管线: %s", m_capabilities.rayTracingPipelineEnabled ? "已启用" : "未启用");
    if (enableRt) {
        VKE_LOG("光追函数加载: BuildAS %s | CreateAS %s | AS Address %s",
                vk::vkCmdBuildAccelerationStructuresKHR ? "OK" : "缺失",
                vk::vkCreateAccelerationStructureKHR ? "OK" : "缺失",
                vk::vkGetAccelerationStructureDeviceAddressKHR ? "OK" : "缺失");
    }
    return true;
}

void VulkanContext::Shutdown() {
    if (m_device != VK_NULL_HANDLE) {
        vk::vkDeviceWaitIdle(m_device);
        vk::vkDestroyDevice(m_device, nullptr);
        m_device = VK_NULL_HANDLE;
    }
    if (m_debugMessenger != VK_NULL_HANDLE && vk::vkDestroyDebugUtilsMessengerEXT) {
        vk::vkDestroyDebugUtilsMessengerEXT(m_instance, m_debugMessenger, nullptr);
        m_debugMessenger = VK_NULL_HANDLE;
    }
    if (m_surface != VK_NULL_HANDLE) {
        vk::vkDestroySurfaceKHR(m_instance, m_surface, nullptr);
        m_surface = VK_NULL_HANDLE;
    }
    if (m_instance != VK_NULL_HANDLE) {
        vk::vkDestroyInstance(m_instance, nullptr);
        m_instance = VK_NULL_HANDLE;
    }
}

} // namespace vke
