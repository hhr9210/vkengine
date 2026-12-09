#pragma once

#include "renderer/VulkanContext.h"

#include <cstdint>
#include <vector>

namespace vke {

// 交换链封装：负责选择表面格式/呈现模式，并维护交换链图像与视图。
class Swapchain {
public:
    Swapchain() = default;
    ~Swapchain();

    Swapchain(const Swapchain&) = delete;
    Swapchain& operator=(const Swapchain&) = delete;

    bool Init(const VulkanContext& context, uint32_t width, uint32_t height);
    bool Recreate(uint32_t width, uint32_t height);
    void Shutdown();

    VkSwapchainKHR Handle() const { return m_swapchain; }
    VkFormat Format() const { return m_format; }
    VkExtent2D Extent() const { return m_extent; }
    const std::vector<VkImage>& Images() const { return m_images; }
    const std::vector<VkImageView>& ImageViews() const { return m_imageViews; }
    uint32_t ImageCount() const { return static_cast<uint32_t>(m_images.size()); }

private:
    bool Create(uint32_t width, uint32_t height, VkSwapchainKHR oldSwapchain);
    void DestroyResources();

    VkDevice m_device = VK_NULL_HANDLE;
    VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
    VkSurfaceKHR m_surface = VK_NULL_HANDLE;

    VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
    VkFormat m_format = VK_FORMAT_UNDEFINED;
    VkExtent2D m_extent{0, 0};
    std::vector<VkImage> m_images;
    std::vector<VkImageView> m_imageViews;
};

} // namespace vke
