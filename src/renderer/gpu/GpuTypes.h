#pragma once

#include "scene/Types.h"

#include <vulkan/vulkan.h>

#include <cstdint>

namespace vke {

// 通用 GPU 缓冲 / 纹理句柄，供各渲染通道共享。
struct GpuBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
};

struct GpuTexture {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t mipLevels = 1;
};

// 批量纹理上传请求：源数据 + 是否按 sRGB 采样。
struct TextureUploadRequest {
    const TextureData* data = nullptr;
    bool srgb = false;
};

} // namespace vke
