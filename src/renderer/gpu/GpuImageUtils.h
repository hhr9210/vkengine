#pragma once

#include "renderer/gpu/GpuTypes.h"

#include <vulkan/vulkan.h>

namespace vke::gpu {

// 在物理设备内存类型中查找满足要求的索引，失败返回 UINT32_MAX。
uint32_t FindMemoryType(const VkPhysicalDeviceMemoryProperties& memoryProperties,
                        uint32_t typeFilter, VkMemoryPropertyFlags properties);

// 创建 DEVICE_LOCAL 图像并绑定内存。
bool CreateImage(VkDevice device, const VkPhysicalDeviceMemoryProperties& memoryProperties,
                 uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                 VkSampleCountFlagBits samples, uint32_t mipLevels, VkImage& image,
                 VkDeviceMemory& memory, uint32_t arrayLayers = 1, VkImageCreateFlags flags = 0);

VkImageView CreateImageView(VkDevice device, VkImage image, VkFormat format,
                            VkImageAspectFlags aspect,
                            VkImageViewType viewType = VK_IMAGE_VIEW_TYPE_2D,
                            uint32_t baseLayer = 0, uint32_t layerCount = 1,
                            uint32_t mipLevels = 1);

// concurrentFamilies 非空时使用并发共享模式（例如图形 / compute 队列跨族访问）。
bool CreateBuffer(VkDevice device, const VkPhysicalDeviceMemoryProperties& memoryProperties,
                  VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties,
                  GpuBuffer& outBuffer, const uint32_t* concurrentFamilies = nullptr,
                  uint32_t concurrentFamilyCount = 0);

// 通过暂存缓冲上传数据，并等待一次性提交完成。
bool UploadBuffer(VkDevice device, const VkPhysicalDeviceMemoryProperties& memoryProperties,
                  VkCommandPool commandPool, VkQueue queue, const void* data, VkDeviceSize size,
                  VkBufferUsageFlags usage, GpuBuffer& outBuffer);

bool BeginSingleTimeCommands(VkDevice device, VkCommandPool commandPool,
                             VkCommandBuffer& outCommandBuffer);
bool EndSingleTimeCommands(VkDevice device, VkQueue queue, VkCommandPool commandPool,
                           VkCommandBuffer commandBuffer);

// 查询缓冲的设备地址（光追 / GPU-driven 使用）。
uint64_t BufferDeviceAddress(VkDevice device, VkBuffer buffer);

// 单张图像布局/访问同步：默认覆盖整个 mip 链的第一层。
void ImageBarrier(VkCommandBuffer commandBuffer, VkImage image, VkImageAspectFlags aspect,
                  VkImageLayout oldLayout, VkImageLayout newLayout, VkAccessFlags srcAccess,
                  VkAccessFlags dstAccess, VkPipelineStageFlags srcStage,
                  VkPipelineStageFlags dstStage, uint32_t mipLevels = 1,
                  uint32_t layerCount = 1, uint32_t baseMipLevel = 0,
                  uint32_t baseArrayLayer = 0);

// 统一销毁入口：销毁后把句柄重置为 VK_NULL_HANDLE，可安全重复调用。
void DestroyGpuImageView(VkDevice device, VkImageView& view);
// 分离句柄形式：用于按帧数组保存的 view / image / memory 三元组。
void DestroyGpuImage(VkDevice device, VkImageView& view, VkImage& image, VkDeviceMemory& memory);
void DestroyGpuBuffer(VkDevice device, GpuBuffer& buffer);
void DestroyGpuTexture(VkDevice device, GpuTexture& texture);

} // namespace vke::gpu
