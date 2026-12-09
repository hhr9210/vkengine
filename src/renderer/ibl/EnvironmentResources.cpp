#include "renderer/Renderer.h"

#include "core/Log.h"
#include "renderer/gpu/GpuImageUtils.h"
#include "renderer/ibl/IblGenerator.h"

#include <stb_image.h>

#include <chrono>
#include <cstring>
#include <vector>

namespace vke {

// IBL 立方体贴图、BRDF LUT 与 HDR 环境贴图的构建。

bool Renderer::CreateCubemapTexture(const uint16_t* data, uint32_t size, uint32_t mipLevels,
                                    VkFormat format, GpuTexture& outTexture) {
    if (data == nullptr || size == 0 || mipLevels == 0) {
        return false;
    }

    VkDeviceSize totalBytes = 0;
    uint32_t mipSize = size;
    for (uint32_t mip = 0; mip < mipLevels; ++mip) {
        totalBytes += static_cast<VkDeviceSize>(6) * mipSize * mipSize * 4 * sizeof(uint16_t);
        if (mipSize > 1) {
            mipSize /= 2;
        }
    }

    if (!CreateImage(size, size, format, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_SAMPLE_COUNT_1_BIT, mipLevels, outTexture.image, outTexture.memory, 6,
                     VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT)) {
        return false;
    }
    outTexture.mipLevels = mipLevels;

    GpuBuffer staging;
    if (!CreateBuffer(totalBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging)) {
        return false;
    }
    void* mapped = nullptr;
    if (vk::vkMapMemory(m_context.Device(), staging.memory, 0, totalBytes, 0, &mapped) != VK_SUCCESS) {
        return false;
    }
    std::memcpy(mapped, data, static_cast<size_t>(totalBytes));
    vk::vkUnmapMemory(m_context.Device(), staging.memory);

    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    if (!BeginSingleTimeCommands(commandBuffer)) {
        return false;
    }

    gpu::ImageBarrier(commandBuffer, outTexture.image, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, mipLevels, 6);

    VkDeviceSize offset = 0;
    mipSize = size;
    for (uint32_t mip = 0; mip < mipLevels; ++mip) {
        VkBufferImageCopy region{};
        region.bufferOffset = offset;
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.mipLevel = mip;
        region.imageSubresource.baseArrayLayer = 0;
        region.imageSubresource.layerCount = 6;
        region.imageExtent = {mipSize, mipSize, 1};
        vk::vkCmdCopyBufferToImage(commandBuffer, staging.buffer, outTexture.image,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        offset += static_cast<VkDeviceSize>(6) * mipSize * mipSize * 4 * sizeof(uint16_t);
        if (mipSize > 1) {
            mipSize /= 2;
        }
    }

    gpu::ImageBarrier(commandBuffer, outTexture.image, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    const bool submitted = EndSingleTimeCommands(commandBuffer);
    gpu::DestroyGpuBuffer(m_context.Device(), staging);
    if (!submitted) {
        return false;
    }

    outTexture.view = CreateImageView(outTexture.image, format, VK_IMAGE_ASPECT_COLOR_BIT,
                                      VK_IMAGE_VIEW_TYPE_CUBE, 0, 6, mipLevels);
    return outTexture.view != VK_NULL_HANDLE;
}

bool Renderer::CreateLutTexture(const uint16_t* data, uint32_t size, VkFormat format, GpuTexture& outTexture) {
    if (data == nullptr || size == 0) {
        return false;
    }
    const VkDeviceSize totalBytes = static_cast<VkDeviceSize>(size) * size * 2 * sizeof(uint16_t);
    if (!CreateImage(size, size, format, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_SAMPLE_COUNT_1_BIT, 1, outTexture.image, outTexture.memory)) {
        return false;
    }
    outTexture.mipLevels = 1;

    GpuBuffer staging;
    if (!CreateBuffer(totalBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging)) {
        return false;
    }
    void* mapped = nullptr;
    if (vk::vkMapMemory(m_context.Device(), staging.memory, 0, totalBytes, 0, &mapped) != VK_SUCCESS) {
        return false;
    }
    std::memcpy(mapped, data, static_cast<size_t>(totalBytes));
    vk::vkUnmapMemory(m_context.Device(), staging.memory);

    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    if (!BeginSingleTimeCommands(commandBuffer)) {
        return false;
    }

    gpu::ImageBarrier(commandBuffer, outTexture.image, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);

    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = {size, size, 1};
    vk::vkCmdCopyBufferToImage(commandBuffer, staging.buffer, outTexture.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    gpu::ImageBarrier(commandBuffer, outTexture.image, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    const bool submitted = EndSingleTimeCommands(commandBuffer);
    gpu::DestroyGpuBuffer(m_context.Device(), staging);
    if (!submitted) {
        return false;
    }

    outTexture.view = CreateImageView(outTexture.image, format, VK_IMAGE_ASPECT_COLOR_BIT);
    return outTexture.view != VK_NULL_HANDLE;
}

bool Renderer::CreateIblResources() {
    const auto startTime = std::chrono::steady_clock::now();
    IblData ibl = GenerateIblData();
    m_prefilterMaxLod = ibl.prefilterMipLevels > 1
                            ? static_cast<float>(ibl.prefilterMipLevels - 1)
                            : 0.0f;

    if (!CreateCubemapTexture(ibl.irradianceRGBA.data(), ibl.irradianceSize, 1,
                              VK_FORMAT_R16G16B16A16_SFLOAT, m_irradianceTexture)) {
        VKE_ERROR("创建辐照度立方体贴图失败");
        return false;
    }

    std::vector<uint16_t> flattened;
    size_t totalHalfs = 0;
    for (const std::vector<uint16_t>& mip : ibl.prefilterMipsRGBA) {
        totalHalfs += mip.size();
    }
    flattened.reserve(totalHalfs);
    for (const std::vector<uint16_t>& mip : ibl.prefilterMipsRGBA) {
        flattened.insert(flattened.end(), mip.begin(), mip.end());
    }
    if (!CreateCubemapTexture(flattened.data(), ibl.prefilterSize, ibl.prefilterMipLevels,
                              VK_FORMAT_R16G16B16A16_SFLOAT, m_prefilteredTexture)) {
        VKE_ERROR("创建预过滤镜面立方体贴图失败");
        return false;
    }

    if (!CreateLutTexture(ibl.brdfRG.data(), ibl.brdfSize, VK_FORMAT_R16G16_SFLOAT, m_brdfTexture)) {
        VKE_ERROR("创建 BRDF LUT 失败");
        return false;
    }

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - startTime);
    VKE_LOG("预过滤 IBL 就绪: 辐照度 %u, 镜面 %u (%u mip), BRDF LUT %u, 生成耗时 %lld ms",
            ibl.irradianceSize, ibl.prefilterSize, ibl.prefilterMipLevels, ibl.brdfSize,
            static_cast<long long>(elapsed.count()));
    return true;
}

void Renderer::DestroyIblResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    GpuTexture* textures[] = {&m_irradianceTexture, &m_prefilteredTexture, &m_brdfTexture};
    for (GpuTexture* texture : textures) {
        gpu::DestroyGpuTexture(device, *texture);
    }
}

void Renderer::UpdateIblSceneDescriptors() {
    if (m_sceneSets.empty() || m_sceneSets.size() != kMaxFramesInFlight) {
        return;
    }
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorImageInfo irradianceInfo{};
        irradianceInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        irradianceInfo.imageView = m_irradianceTexture.view;
        irradianceInfo.sampler = m_cubeSampler;

        VkDescriptorImageInfo prefilteredInfo{};
        prefilteredInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        prefilteredInfo.imageView = m_prefilteredTexture.view;
        prefilteredInfo.sampler = m_cubeSampler;

        const VkDescriptorImageInfo* images[2] = {&irradianceInfo, &prefilteredInfo};
        VkWriteDescriptorSet writes[2]{};
        for (uint32_t b = 0; b < 2; ++b) {
            writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[b].dstSet = m_sceneSets[i];
            writes[b].dstBinding = 2 + b;
            writes[b].descriptorCount = 1;
            writes[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[b].pImageInfo = images[b];
        }
        vk::vkUpdateDescriptorSets(m_context.Device(), 2, writes, 0, nullptr);
    }
}

bool Renderer::LoadEnvironmentMap(const std::filesystem::path& path) {
    if (path.empty()) {
        VKE_ERROR("环境贴图路径为空");
        return false;
    }

    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_set_flip_vertically_on_load(0);
    float* pixels = stbi_loadf(path.generic_string().c_str(), &width, &height, &channels, 3);
    if (pixels == nullptr) {
        VKE_ERROR("HDR 环境贴图加载失败: %s (%s)", path.generic_string().c_str(),
                  stbi_failure_reason());
        return false;
    }
    if (width < 16 || height < 8 || width < height) {
        VKE_ERROR("环境贴图尺寸无效: %dx%d（应为等距柱状 2:1）", width, height);
        stbi_image_free(pixels);
        return false;
    }

    const auto startTime = std::chrono::steady_clock::now();
    IblData ibl;
    GenerateEnvironmentIbl(pixels, static_cast<uint32_t>(width), static_cast<uint32_t>(height), ibl);
    stbi_image_free(pixels);

    vk::vkDeviceWaitIdle(m_context.Device());

    // 先创建新贴图，成功后再替换旧资源，避免失败时描述符指向已销毁的视图。
    auto destroyTexture = [this](GpuTexture& texture) {
        gpu::DestroyGpuTexture(m_context.Device(), texture);
    };

    GpuTexture newIrradiance;
    if (!CreateCubemapTexture(ibl.irradianceRGBA.data(), ibl.irradianceSize, 1,
                              VK_FORMAT_R16G16B16A16_SFLOAT, newIrradiance)) {
        VKE_ERROR("环境贴图辐照度立方体创建失败");
        destroyTexture(newIrradiance);
        return false;
    }

    std::vector<uint16_t> flattened;
    size_t totalHalfs = 0;
    for (const std::vector<uint16_t>& mip : ibl.prefilterMipsRGBA) {
        totalHalfs += mip.size();
    }
    flattened.reserve(totalHalfs);
    for (const std::vector<uint16_t>& mip : ibl.prefilterMipsRGBA) {
        flattened.insert(flattened.end(), mip.begin(), mip.end());
    }
    GpuTexture newPrefiltered;
    if (!CreateCubemapTexture(flattened.data(), ibl.prefilterSize, ibl.prefilterMipLevels,
                              VK_FORMAT_R16G16B16A16_SFLOAT, newPrefiltered)) {
        VKE_ERROR("环境贴图预过滤立方体创建失败");
        destroyTexture(newIrradiance);
        destroyTexture(newPrefiltered);
        return false;
    }

    // 替换旧贴图（BRDF LUT 保持复用）。
    destroyTexture(m_irradianceTexture);
    destroyTexture(m_prefilteredTexture);
    m_irradianceTexture = newIrradiance;
    m_prefilteredTexture = newPrefiltered;

    m_prefilterMaxLod = ibl.prefilterMipLevels > 1
                            ? static_cast<float>(ibl.prefilterMipLevels - 1)
                            : 0.0f;
    UpdateIblSceneDescriptors();

    m_loadedEnvironmentPath = path;
    m_settings.environmentPath = path.generic_string();
    m_settings.environmentLoaded = true;

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - startTime);
    VKE_LOG("HDR 环境贴图已加载: %s (%dx%d)，预过滤 %u mip，耗时 %lld ms",
            path.generic_string().c_str(), width, height, ibl.prefilterMipLevels,
            static_cast<long long>(elapsed.count()));
    return true;
}

} // namespace vke
