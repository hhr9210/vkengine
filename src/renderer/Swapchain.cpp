#include "renderer/Swapchain.h"

#include "core/Log.h"

#include <algorithm>
#include <limits>

namespace vke {
namespace {

VkSurfaceFormatKHR ChooseSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& formats) {
    // 优先 8 位 sRGB，保证颜色输出正确。
    for (const auto& format : formats) {
        if (format.format == VK_FORMAT_B8G8R8A8_SRGB &&
            format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            return format;
        }
    }
    return formats.front();
}

VkPresentModeKHR ChoosePresentMode(const std::vector<VkPresentModeKHR>& modes) {
    // MAILBOX 延迟更低且不会撕裂；不可用时回退到规范保证支持的 FIFO。
    for (VkPresentModeKHR mode : modes) {
        if (mode == VK_PRESENT_MODE_MAILBOX_KHR) {
            return mode;
        }
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

VkExtent2D ChooseExtent(const VkSurfaceCapabilitiesKHR& capabilities, uint32_t width, uint32_t height) {
    if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max()) {
        return capabilities.currentExtent;
    }
    VkExtent2D extent{width, height};
    extent.width = std::clamp(extent.width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
    extent.height = std::clamp(extent.height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);
    return extent;
}

} // namespace

Swapchain::~Swapchain() {
    Shutdown();
}

bool Swapchain::Init(const VulkanContext& context, uint32_t width, uint32_t height) {
    m_device = context.Device();
    m_physicalDevice = context.PhysicalDevice();
    m_surface = context.Surface();
    return Create(width, height, VK_NULL_HANDLE);
}

bool Swapchain::Recreate(uint32_t width, uint32_t height) {
    // 先创建新交换链并把旧交换链交给驱动退役，成功后再销毁旧资源，
    // 避免驱动在旧交换链仍被呈现引擎引用时出错。
    VkSwapchainKHR previous = m_swapchain;
    std::vector<VkImage> previousImages = std::move(m_images);
    std::vector<VkImageView> previousViews = std::move(m_imageViews);
    m_swapchain = VK_NULL_HANDLE;
    m_images.clear();
    m_imageViews.clear();

    const bool created = Create(width, height, previous);
    for (VkImageView view : previousViews) {
        vk::vkDestroyImageView(m_device, view, nullptr);
    }
    if (previous != VK_NULL_HANDLE) {
        vk::vkDestroySwapchainKHR(m_device, previous, nullptr);
    }
    return created;
}

bool Swapchain::Create(uint32_t width, uint32_t height, VkSwapchainKHR oldSwapchain) {
    VkSurfaceCapabilitiesKHR capabilities{};
    VKE_VK_CHECK(vk::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_physicalDevice, m_surface, &capabilities));

    uint32_t formatCount = 0;
    vk::vkGetPhysicalDeviceSurfaceFormatsKHR(m_physicalDevice, m_surface, &formatCount, nullptr);
    if (formatCount == 0) {
        VKE_ERROR("表面没有可用的格式");
        return false;
    }
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    vk::vkGetPhysicalDeviceSurfaceFormatsKHR(m_physicalDevice, m_surface, &formatCount, formats.data());

    uint32_t presentModeCount = 0;
    vk::vkGetPhysicalDeviceSurfacePresentModesKHR(m_physicalDevice, m_surface, &presentModeCount, nullptr);
    if (presentModeCount == 0) {
        VKE_ERROR("表面没有可用的呈现模式");
        return false;
    }
    std::vector<VkPresentModeKHR> presentModes(presentModeCount);
    vk::vkGetPhysicalDeviceSurfacePresentModesKHR(m_physicalDevice, m_surface, &presentModeCount,
                                                  presentModes.data());

    const VkSurfaceFormatKHR surfaceFormat = ChooseSurfaceFormat(formats);
    const VkPresentModeKHR presentMode = ChoosePresentMode(presentModes);
    m_extent = ChooseExtent(capabilities, width, height);
    m_format = surfaceFormat.format;

    uint32_t imageCount = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0 && imageCount > capabilities.maxImageCount) {
        imageCount = capabilities.maxImageCount;
    }

    VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) {
        if (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
            compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
        } else if (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) {
            compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
        } else {
            compositeAlpha = VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
        }
    }

    VkSwapchainCreateInfoKHR createInfo{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    createInfo.surface = m_surface;
    createInfo.minImageCount = imageCount;
    createInfo.imageFormat = surfaceFormat.format;
    createInfo.imageColorSpace = surfaceFormat.colorSpace;
    createInfo.imageExtent = m_extent;
    createInfo.imageArrayLayers = 1;
    createInfo.imageUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    createInfo.preTransform = capabilities.currentTransform;
    createInfo.compositeAlpha = compositeAlpha;
    createInfo.presentMode = presentMode;
    createInfo.clipped = VK_TRUE;
    createInfo.oldSwapchain = oldSwapchain;

    VKE_VK_CHECK(vk::vkCreateSwapchainKHR(m_device, &createInfo, nullptr, &m_swapchain));

    uint32_t actualImageCount = 0;
    vk::vkGetSwapchainImagesKHR(m_device, m_swapchain, &actualImageCount, nullptr);
    m_images.resize(actualImageCount);
    vk::vkGetSwapchainImagesKHR(m_device, m_swapchain, &actualImageCount, m_images.data());

    m_imageViews.resize(actualImageCount);
    for (uint32_t i = 0; i < actualImageCount; ++i) {
        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = m_images[i];
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = m_format;
        viewInfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;
        VKE_VK_CHECK(vk::vkCreateImageView(m_device, &viewInfo, nullptr, &m_imageViews[i]));
    }

    VKE_LOG("交换链就绪: %ux%u, %u 张图像, 格式 %d", m_extent.width, m_extent.height, actualImageCount,
            static_cast<int>(m_format));
    return true;
}

void Swapchain::DestroyResources() {
    for (VkImageView view : m_imageViews) {
        vk::vkDestroyImageView(m_device, view, nullptr);
    }
    m_imageViews.clear();
    m_images.clear();
}

void Swapchain::Shutdown() {
    if (m_device == VK_NULL_HANDLE) {
        return;
    }
    DestroyResources();
    if (m_swapchain != VK_NULL_HANDLE) {
        vk::vkDestroySwapchainKHR(m_device, m_swapchain, nullptr);
        m_swapchain = VK_NULL_HANDLE;
    }
}

} // namespace vke
