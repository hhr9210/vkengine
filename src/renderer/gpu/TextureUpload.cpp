#include "renderer/Renderer.h"

#include "core/Log.h"
#include "renderer/gpu/GpuImageUtils.h"

#define STB_DXT_IMPLEMENTATION
#include <stb_dxt.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace vke {

// 纹理上传：RGBA8 直传 + mip 链，以及 BC1/BC3 压缩路径。
// 多个纹理会合并到一块 staging 与一次命令提交，减少逐张上传的队列等待。

namespace {

// 2x2 盒式滤波下采样 RGBA8。
void DownsampleRgba(const std::vector<uint8_t>& src, uint32_t width, uint32_t height,
                    std::vector<uint8_t>& dst, uint32_t& outWidth, uint32_t& outHeight) {
    outWidth = std::max(1u, width / 2);
    outHeight = std::max(1u, height / 2);
    dst.resize(static_cast<size_t>(outWidth) * outHeight * 4);
    for (uint32_t y = 0; y < outHeight; ++y) {
        for (uint32_t x = 0; x < outWidth; ++x) {
            uint32_t sum[4] = {0, 0, 0, 0};
            uint32_t count = 0;
            for (uint32_t dy = 0; dy < 2; ++dy) {
                for (uint32_t dx = 0; dx < 2; ++dx) {
                    const uint32_t sx = std::min(x * 2 + dx, width - 1);
                    const uint32_t sy = std::min(y * 2 + dy, height - 1);
                    const size_t index = (static_cast<size_t>(sy) * width + sx) * 4;
                    for (uint32_t c = 0; c < 4; ++c) {
                        sum[c] += src[index + c];
                    }
                    ++count;
                }
            }
            const size_t outIndex = (static_cast<size_t>(y) * outWidth + x) * 4;
            for (uint32_t c = 0; c < 4; ++c) {
                dst[outIndex + c] = static_cast<uint8_t>(sum[c] / count);
            }
        }
    }
}

// 把一层 RGBA8 数据压缩为 BC1 或 BC3（每 4x4 块）。
void CompressMipBc(const std::vector<uint8_t>& src, uint32_t width, uint32_t height, bool bc3,
                   std::vector<uint8_t>& out) {
    const uint32_t blockWidth = (width + 3) / 4;
    const uint32_t blockHeight = (height + 3) / 4;
    const uint32_t blockBytes = bc3 ? 16u : 8u;
    out.resize(static_cast<size_t>(blockWidth) * blockHeight * blockBytes);

    uint8_t block[64];
    for (uint32_t by = 0; by < blockHeight; ++by) {
        for (uint32_t bx = 0; bx < blockWidth; ++bx) {
            for (uint32_t py = 0; py < 4; ++py) {
                for (uint32_t px = 0; px < 4; ++px) {
                    const uint32_t sx = std::min(bx * 4 + px, width - 1);
                    const uint32_t sy = std::min(by * 4 + py, height - 1);
                    const size_t srcIndex = (static_cast<size_t>(sy) * width + sx) * 4;
                    const size_t dstIndex = (static_cast<size_t>(py) * 4 + px) * 4;
                    std::memcpy(block + dstIndex, src.data() + srcIndex, 4);
                }
            }
            const size_t blockIndex = (static_cast<size_t>(by) * blockWidth + bx) * blockBytes;
            stb_compress_dxt_block(out.data() + blockIndex, block, bc3 ? 1 : 0, STB_DXT_NORMAL);
        }
    }
}

uint32_t MipLevelCount(uint32_t width, uint32_t height) {
    uint32_t levels = 1;
    for (uint32_t dimension = std::max(width, height); dimension > 1; dimension /= 2) {
        ++levels;
    }
    return levels;
}

bool HasTransparentPixel(const std::vector<uint8_t>& rgba) {
    for (size_t i = 3; i < rgba.size(); i += 4) {
        if (rgba[i] < 255) {
            return true;
        }
    }
    return false;
}

// 单张纹理的 CPU 侧上传计划：格式、mip 数据与 staging 区间。
struct TextureUploadPlan {
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mipLevels = 1;
    bool compressed = false;
    const uint8_t* rawPixels = nullptr;      // 未压缩路径：仅 level 0
    std::vector<std::vector<uint8_t>> mips;  // 压缩路径：完整 mip 链
    VkDeviceSize stagingOffset = 0;
    VkDeviceSize stagingSize = 0;
};

bool BuildTextureUploadPlan(const TextureData& data, bool srgb, bool compress,
                            TextureUploadPlan& plan) {
    if (!data.Valid()) {
        return false;
    }
    plan.width = data.width;
    plan.height = data.height;
    plan.mipLevels = MipLevelCount(data.width, data.height);

    if (!compress) {
        plan.format = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        plan.compressed = false;
        plan.rawPixels = data.rgba.data();
        plan.stagingSize = static_cast<VkDeviceSize>(data.width) * data.height * 4;
        return true;
    }

    const bool bc3 = HasTransparentPixel(data.rgba);
    plan.format = bc3 ? (srgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK)
                      : (srgb ? VK_FORMAT_BC1_RGB_SRGB_BLOCK : VK_FORMAT_BC1_RGB_UNORM_BLOCK);
    plan.compressed = true;
    plan.mips.resize(plan.mipLevels);

    // CPU 端生成完整 mip 链并逐层压缩。
    std::vector<uint8_t> levelSource = data.rgba;
    uint32_t levelWidth = data.width;
    uint32_t levelHeight = data.height;
    for (uint32_t level = 0; level < plan.mipLevels; ++level) {
        CompressMipBc(levelSource, levelWidth, levelHeight, bc3, plan.mips[level]);
        if (level + 1 < plan.mipLevels) {
            std::vector<uint8_t> next;
            uint32_t nextWidth = 1;
            uint32_t nextHeight = 1;
            DownsampleRgba(levelSource, levelWidth, levelHeight, next, nextWidth, nextHeight);
            levelSource.swap(next);
            levelWidth = nextWidth;
            levelHeight = nextHeight;
        }
    }
    for (const std::vector<uint8_t>& mip : plan.mips) {
        plan.stagingSize += mip.size();
    }
    VKE_LOG("BC%s 压缩纹理: %ux%u, %u mip", bc3 ? "3" : "1", data.width, data.height,
            plan.mipLevels);
    return true;
}

} // namespace

bool Renderer::CreateTexture(const TextureData& data, bool srgb, GpuTexture& outTexture) {
    if (!data.Valid()) {
        VKE_ERROR("贴图数据为空");
        return false;
    }

    const std::vector<TextureUploadRequest> requests{{&data, srgb}};
    std::vector<GpuTexture> textures;
    if (!CreateTexturesBatch(requests, textures) || textures.size() != 1) {
        return false;
    }
    outTexture = textures[0];
    return true;
}

bool Renderer::CreateTexturesBatch(const std::vector<TextureUploadRequest>& requests,
                                   std::vector<GpuTexture>& outTextures) {
    const bool compress = m_settings.textureCompression && m_textureCompressionSupported;
    if (CreateTexturesBatchInternal(requests, outTextures, compress)) {
        return true;
    }
    if (!compress) {
        return false;
    }
    // 压缩路径失败时整体回退到未压缩 RGBA8。
    VKE_LOG("BC 纹理压缩失败，回退 RGBA8");
    return CreateTexturesBatchInternal(requests, outTextures, false);
}

bool Renderer::CreateTexturesBatchInternal(const std::vector<TextureUploadRequest>& requests,
                                           std::vector<GpuTexture>& outTextures, bool compress) {
    outTextures.assign(requests.size(), GpuTexture{});
    if (requests.empty()) {
        return true;
    }

    std::vector<TextureUploadPlan> plans(requests.size());
    VkDeviceSize totalBytes = 0;
    // 压缩块的 texel block 为 8 或 16 字节：每张纹理的起始偏移按 16 对齐。
    constexpr VkDeviceSize kStagingAlignment = 16;
    for (size_t i = 0; i < requests.size(); ++i) {
        if (requests[i].data == nullptr ||
            !BuildTextureUploadPlan(*requests[i].data, requests[i].srgb, compress, plans[i])) {
            VKE_ERROR("贴图数据为空");
            return false;
        }
        totalBytes = (totalBytes + kStagingAlignment - 1) / kStagingAlignment * kStagingAlignment;
        plans[i].stagingOffset = totalBytes;
        totalBytes += plans[i].stagingSize;
    }
    totalBytes = (totalBytes + kStagingAlignment - 1) / kStagingAlignment * kStagingAlignment;

    VkDevice device = m_context.Device();
    auto destroyTexture = [device](GpuTexture& texture) {
        gpu::DestroyGpuTexture(device, texture);
    };
    auto destroyStaging = [device](GpuBuffer& buffer) {
        gpu::DestroyGpuBuffer(device, buffer);
    };

    // 所有纹理共用一块 staging：按计划中的偏移依次拷贝 CPU 数据。
    GpuBuffer staging;
    if (!CreateBuffer(totalBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      staging)) {
        return false;
    }
    void* mapped = nullptr;
    if (vk::vkMapMemory(device, staging.memory, 0, totalBytes, 0, &mapped) != VK_SUCCESS) {
        destroyStaging(staging);
        return false;
    }
    {
        uint8_t* base = static_cast<uint8_t*>(mapped);
        for (const TextureUploadPlan& plan : plans) {
            uint8_t* cursor = base + plan.stagingOffset;
            if (plan.compressed) {
                for (const std::vector<uint8_t>& mip : plan.mips) {
                    std::memcpy(cursor, mip.data(), mip.size());
                    cursor += mip.size();
                }
            } else {
                std::memcpy(cursor, plan.rawPixels, static_cast<size_t>(plan.stagingSize));
            }
        }
    }
    vk::vkUnmapMemory(device, staging.memory);

    for (size_t i = 0; i < plans.size(); ++i) {
        const TextureUploadPlan& plan = plans[i];
        VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (!plan.compressed) {
            usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        }
        if (!CreateImage(plan.width, plan.height, plan.format, usage, VK_SAMPLE_COUNT_1_BIT,
                         plan.mipLevels, outTextures[i].image, outTextures[i].memory)) {
            for (GpuTexture& texture : outTextures) {
                destroyTexture(texture);
            }
            destroyStaging(staging);
            return false;
        }
        outTextures[i].mipLevels = plan.mipLevels;
    }

    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    if (!BeginSingleTimeCommands(commandBuffer)) {
        for (GpuTexture& texture : outTextures) {
            destroyTexture(texture);
        }
        destroyStaging(staging);
        return false;
    }

    for (size_t i = 0; i < plans.size(); ++i) {
        const TextureUploadPlan& plan = plans[i];
        VkImage image = outTextures[i].image;

        gpu::ImageBarrier(commandBuffer, image, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                          VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, plan.mipLevels, 1);

        if (plan.compressed) {
            // 压缩路径：整条 mip 链已在 CPU 侧生成，逐层上传即可。
            VkDeviceSize offset = 0;
            uint32_t mipWidth = plan.width;
            uint32_t mipHeight = plan.height;
            for (uint32_t level = 0; level < plan.mipLevels; ++level) {
                VkBufferImageCopy region{};
                region.bufferOffset = plan.stagingOffset + offset;
                region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                region.imageSubresource.mipLevel = level;
                region.imageSubresource.layerCount = 1;
                region.imageExtent = {mipWidth, mipHeight, 1};
                vk::vkCmdCopyBufferToImage(commandBuffer, staging.buffer, image,
                                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
                offset += plan.mips[level].size();
                mipWidth = std::max(1u, mipWidth / 2);
                mipHeight = std::max(1u, mipHeight / 2);
            }

            gpu::ImageBarrier(commandBuffer, image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, plan.mipLevels);
            continue;
        }

        // 未压缩路径：只传 level 0，其余 mip 由 GPU blit 生成。
        VkBufferImageCopy region{};
        region.bufferOffset = plan.stagingOffset;
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageExtent = {plan.width, plan.height, 1};
        vk::vkCmdCopyBufferToImage(commandBuffer, staging.buffer, image,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        int32_t mipWidth = static_cast<int32_t>(plan.width);
        int32_t mipHeight = static_cast<int32_t>(plan.height);
        for (uint32_t level = 1; level < plan.mipLevels; ++level) {
            gpu::ImageBarrier(commandBuffer, image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 1, 1,
                              level - 1);

            VkImageBlit blit{};
            blit.srcOffsets[0] = {0, 0, 0};
            blit.srcOffsets[1] = {mipWidth, mipHeight, 1};
            blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.srcSubresource.mipLevel = level - 1;
            blit.srcSubresource.layerCount = 1;
            blit.dstOffsets[0] = {0, 0, 0};
            blit.dstOffsets[1] = {mipWidth > 1 ? mipWidth / 2 : 1,
                                  mipHeight > 1 ? mipHeight / 2 : 1, 1};
            blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            blit.dstSubresource.mipLevel = level;
            blit.dstSubresource.layerCount = 1;
            vk::vkCmdBlitImage(commandBuffer, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

            gpu::ImageBarrier(commandBuffer, image, VK_IMAGE_ASPECT_COLOR_BIT,
                              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                              VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 1, 1, level - 1);

            if (mipWidth > 1) {
                mipWidth /= 2;
            }
            if (mipHeight > 1) {
                mipHeight /= 2;
            }
        }

        gpu::ImageBarrier(commandBuffer, image, VK_IMAGE_ASPECT_COLOR_BIT,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 1, 1, plan.mipLevels - 1);
    }

    const bool submitted = EndSingleTimeCommands(commandBuffer);
    destroyStaging(staging);
    if (!submitted) {
        for (GpuTexture& texture : outTextures) {
            destroyTexture(texture);
        }
        return false;
    }

    for (size_t i = 0; i < plans.size(); ++i) {
        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = outTextures[i].image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = plans[i].format;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.levelCount = plans[i].mipLevels;
        viewInfo.subresourceRange.layerCount = 1;
        if (vk::vkCreateImageView(device, &viewInfo, nullptr, &outTextures[i].view) != VK_SUCCESS) {
            VKE_ERROR("创建贴图视图失败");
            for (GpuTexture& texture : outTextures) {
                destroyTexture(texture);
            }
            return false;
        }
    }

    VKE_LOG("批量纹理上传: %zu 张, %.2f MB", requests.size(),
            static_cast<double>(totalBytes) / (1024.0 * 1024.0));
    return true;
}

} // namespace vke
