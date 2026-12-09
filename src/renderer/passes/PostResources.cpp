#include "renderer/Renderer.h"

#include "renderer/gpu/GpuImageUtils.h"

#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <vector>

namespace vke {

// 后处理渲染目标的生命周期实现。
// 数据本身由 PostChain::Resources 持有，这里只负责创建与销毁。

bool Renderer::CreateLuminanceResources() {
    m_postChain.res.luminanceImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.luminanceMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.luminanceViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.luminanceFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.exposureImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.exposureMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.exposureViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.exposureReadbackBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_postChain.res.exposureReadbackMapped.assign(kMaxFramesInFlight, nullptr);

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateImage(kLuminanceSize, kLuminanceSize, VK_FORMAT_R32_SFLOAT,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, m_postChain.res.luminanceImages[i], m_postChain.res.luminanceMemories[i])) {
            return false;
        }
        m_postChain.res.luminanceViews[i] =
            CreateImageView(m_postChain.res.luminanceImages[i], VK_FORMAT_R32_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT);
        if (m_postChain.res.luminanceViews[i] == VK_NULL_HANDLE) {
            return false;
        }

        VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        createInfo.renderPass = m_luminanceRenderPass;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &m_postChain.res.luminanceViews[i];
        createInfo.width = kLuminanceSize;
        createInfo.height = kLuminanceSize;
        createInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr,
                                             &m_postChain.res.luminanceFramebuffers[i]));

        if (!CreateImage(1, 1, VK_FORMAT_R32_SFLOAT,
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, m_postChain.res.exposureImages[i], m_postChain.res.exposureMemories[i])) {
            return false;
        }
        m_postChain.res.exposureViews[i] =
            CreateImageView(m_postChain.res.exposureImages[i], VK_FORMAT_R32_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT);
        if (m_postChain.res.exposureViews[i] == VK_NULL_HANDLE) {
            return false;
        }

        if (!CreateBuffer(sizeof(float), VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_postChain.res.exposureReadbackBuffers[i])) {
            return false;
        }
        if (vk::vkMapMemory(m_context.Device(), m_postChain.res.exposureReadbackBuffers[i].memory, 0, sizeof(float), 0,
                            &m_postChain.res.exposureReadbackMapped[i]) != VK_SUCCESS) {
            return false;
        }
        // 初始约为 0.18 的中灰，避免首帧曝光剧烈跳变。
        *static_cast<float*>(m_postChain.res.exposureReadbackMapped[i]) = std::log2(0.18f);
    }
    return true;
}

void Renderer::DestroyLuminanceResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (VkFramebuffer framebuffer : m_postChain.res.luminanceFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_postChain.res.luminanceFramebuffers.clear();

    for (size_t i = 0; i < m_postChain.res.luminanceViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_postChain.res.luminanceViews[i],
                             m_postChain.res.luminanceImages[i],
                             m_postChain.res.luminanceMemories[i]);
    }
    m_postChain.res.luminanceViews.clear();
    m_postChain.res.luminanceImages.clear();
    m_postChain.res.luminanceMemories.clear();

    for (size_t i = 0; i < m_postChain.res.exposureViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_postChain.res.exposureViews[i],
                             m_postChain.res.exposureImages[i],
                             m_postChain.res.exposureMemories[i]);
    }
    m_postChain.res.exposureViews.clear();
    m_postChain.res.exposureImages.clear();
    m_postChain.res.exposureMemories.clear();

    for (size_t i = 0; i < m_postChain.res.exposureReadbackBuffers.size(); ++i) {
        if (m_postChain.res.exposureReadbackMapped[i] != nullptr) {
            vk::vkUnmapMemory(device, m_postChain.res.exposureReadbackBuffers[i].memory);
        }
        gpu::DestroyGpuBuffer(device, m_postChain.res.exposureReadbackBuffers[i]);
    }
    m_postChain.res.exposureReadbackBuffers.clear();
    m_postChain.res.exposureReadbackMapped.clear();
}

bool Renderer::CreateTonemapFramebuffers() {
    const VkExtent2D extent = m_viewportExtent;
    m_postChain.res.viewportImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.viewportMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.viewportViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.tonemapFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateImage(extent.width, extent.height, m_swapchainFormat,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, m_postChain.res.viewportImages[i], m_postChain.res.viewportMemories[i])) {
            return false;
        }
        m_postChain.res.viewportViews[i] = CreateImageView(m_postChain.res.viewportImages[i], m_swapchainFormat,
                                             VK_IMAGE_ASPECT_COLOR_BIT);
        if (m_postChain.res.viewportViews[i] == VK_NULL_HANDLE) {
            return false;
        }

        VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        createInfo.renderPass = m_tonemapRenderPass;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &m_postChain.res.viewportViews[i];
        createInfo.width = extent.width;
        createInfo.height = extent.height;
        createInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr,
                                             &m_postChain.res.tonemapFramebuffers[i]));
    }
    return true;
}

bool Renderer::CreateAaResources() {
    const VkExtent2D extent = m_viewportExtent;
    m_postChain.res.postImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.postMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.postViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.postFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.aaHistoryImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.aaHistoryMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.aaHistoryViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.aaHistoryFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.aaHistoryValid[0] = false;
    m_postChain.res.aaHistoryValid[1] = false;
    m_postChain.res.taaWriteToHistory[0] = false;
    m_postChain.res.taaWriteToHistory[1] = false;

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        // 抗锯齿输出：可作为颜色附件、采样源与 TAA 历史拷贝源。
        if (!CreateImage(extent.width, extent.height, m_swapchainFormat,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                             VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, m_postChain.res.postImages[i], m_postChain.res.postMemories[i])) {
            return false;
        }
        m_postChain.res.postViews[i] = CreateImageView(m_postChain.res.postImages[i], m_swapchainFormat, VK_IMAGE_ASPECT_COLOR_BIT);
        if (m_postChain.res.postViews[i] == VK_NULL_HANDLE) {
            return false;
        }
        VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        createInfo.renderPass = m_tonemapRenderPass;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &m_postChain.res.postViews[i];
        createInfo.width = extent.width;
        createInfo.height = extent.height;
        createInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr,
                                             &m_postChain.res.postFramebuffers[i]));

        // TAA 乒乓历史图：既是采样源也是渲染目标。
        if (!CreateImage(extent.width, extent.height, m_swapchainFormat,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, m_postChain.res.aaHistoryImages[i], m_postChain.res.aaHistoryMemories[i])) {
            return false;
        }
        m_postChain.res.aaHistoryViews[i] =
            CreateImageView(m_postChain.res.aaHistoryImages[i], m_swapchainFormat, VK_IMAGE_ASPECT_COLOR_BIT);
        if (m_postChain.res.aaHistoryViews[i] == VK_NULL_HANDLE) {
            return false;
        }
        VkFramebufferCreateInfo historyCreateInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        historyCreateInfo.renderPass = m_tonemapRenderPass;
        historyCreateInfo.attachmentCount = 1;
        historyCreateInfo.pAttachments = &m_postChain.res.aaHistoryViews[i];
        historyCreateInfo.width = extent.width;
        historyCreateInfo.height = extent.height;
        historyCreateInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &historyCreateInfo, nullptr,
                                             &m_postChain.res.aaHistoryFramebuffers[i]));
    }

    // 历史图像初始化为只读采样布局。
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    if (!BeginSingleTimeCommands(commandBuffer)) {
        return false;
    }
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        gpu::ImageBarrier(commandBuffer, m_postChain.res.aaHistoryImages[i],
                          VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0,
                          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    }
    if (!EndSingleTimeCommands(commandBuffer)) {
        return false;
    }
    return true;
}

void Renderer::DestroyAaResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (VkFramebuffer framebuffer : m_postChain.res.postFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    for (VkFramebuffer framebuffer : m_postChain.res.aaHistoryFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    for (size_t i = 0; i < m_postChain.res.postViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_postChain.res.postViews[i],
                             m_postChain.res.postImages[i],
                             m_postChain.res.postMemories[i]);
    }
    for (size_t i = 0; i < m_postChain.res.aaHistoryViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_postChain.res.aaHistoryViews[i],
                             m_postChain.res.aaHistoryImages[i],
                             m_postChain.res.aaHistoryMemories[i]);
    }
    m_postChain.res.postFramebuffers.clear();
    m_postChain.res.aaHistoryFramebuffers.clear();
    m_postChain.res.postViews.clear();
    m_postChain.res.postImages.clear();
    m_postChain.res.postMemories.clear();
    m_postChain.res.aaHistoryViews.clear();
    m_postChain.res.aaHistoryImages.clear();
    m_postChain.res.aaHistoryMemories.clear();
    m_postChain.res.aaHistoryValid[0] = false;
    m_postChain.res.aaHistoryValid[1] = false;
    m_postChain.res.taaWriteToHistory[0] = false;
    m_postChain.res.taaWriteToHistory[1] = false;
}

bool Renderer::CreateViewportTextureIds() {
    if (!m_imguiInitialized) {
        return false;
    }
    m_postChain.res.viewportTextureIds.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.postTextureIds.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.aaHistoryTextureIds.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (m_postChain.res.viewportViews[i] == VK_NULL_HANDLE) {
            return false;
        }
        m_postChain.res.viewportTextureIds[i] = ImGui_ImplVulkan_AddTexture(
            m_postSampler, m_postChain.res.viewportViews[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (i < m_postChain.res.postViews.size() && m_postChain.res.postViews[i] != VK_NULL_HANDLE) {
            m_postChain.res.postTextureIds[i] = ImGui_ImplVulkan_AddTexture(
                m_postSampler, m_postChain.res.postViews[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        if (i < m_postChain.res.aaHistoryViews.size() && m_postChain.res.aaHistoryViews[i] != VK_NULL_HANDLE) {
            m_postChain.res.aaHistoryTextureIds[i] = ImGui_ImplVulkan_AddTexture(
                m_postSampler, m_postChain.res.aaHistoryViews[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
    }
    return true;
}

void Renderer::DestroyViewportTextureIds() {
    if (!m_imguiInitialized) {
        m_postChain.res.viewportTextureIds.clear();
        m_postChain.res.postTextureIds.clear();
        m_postChain.res.aaHistoryTextureIds.clear();
        return;
    }
    for (VkDescriptorSet id : m_postChain.res.viewportTextureIds) {
        if (id != VK_NULL_HANDLE) {
            ImGui_ImplVulkan_RemoveTexture(id);
        }
    }
    for (VkDescriptorSet id : m_postChain.res.postTextureIds) {
        if (id != VK_NULL_HANDLE) {
            ImGui_ImplVulkan_RemoveTexture(id);
        }
    }
    for (VkDescriptorSet id : m_postChain.res.aaHistoryTextureIds) {
        if (id != VK_NULL_HANDLE) {
            ImGui_ImplVulkan_RemoveTexture(id);
        }
    }
    m_postChain.res.viewportTextureIds.clear();
    m_postChain.res.postTextureIds.clear();
    m_postChain.res.aaHistoryTextureIds.clear();
}

bool Renderer::CreateBloomResources() {
    const VkExtent2D extent = m_viewportExtent;
    const uint32_t halfWidth = std::max(1u, extent.width / 2);
    const uint32_t halfHeight = std::max(1u, extent.height / 2);
    const uint32_t quarterWidth = std::max(1u, halfWidth / 2);
    const uint32_t quarterHeight = std::max(1u, halfHeight / 2);
    const uint32_t eighthWidth = std::max(1u, quarterWidth / 2);
    const uint32_t eighthHeight = std::max(1u, quarterHeight / 2);

    m_postChain.res.brightTextures.assign(kMaxFramesInFlight, GpuTexture{});
    m_postChain.res.bloomDown1Textures.assign(kMaxFramesInFlight, GpuTexture{});
    m_postChain.res.bloomDown2Textures.assign(kMaxFramesInFlight, GpuTexture{});
    m_postChain.res.brightFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.bloomDown1Framebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.bloomDown2Framebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.bloomUpBrightFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.bloomUpDown1Framebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    auto createLevel = [&](uint32_t width, uint32_t height, GpuTexture& texture,
                           VkFramebuffer& downFramebuffer, VkFramebuffer* upFramebuffer) {
        if (!CreateImage(width, height, kHdrFormat,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, texture.image, texture.memory)) {
            return false;
        }
        texture.mipLevels = 1;
        texture.view = CreateImageView(texture.image, kHdrFormat, VK_IMAGE_ASPECT_COLOR_BIT);
        if (texture.view == VK_NULL_HANDLE) {
            return false;
        }

        VkFramebufferCreateInfo downInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        downInfo.renderPass = m_postRenderPass;
        downInfo.attachmentCount = 1;
        downInfo.pAttachments = &texture.view;
        downInfo.width = width;
        downInfo.height = height;
        downInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &downInfo, nullptr, &downFramebuffer));

        if (upFramebuffer != nullptr) {
            VkFramebufferCreateInfo upInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            upInfo.renderPass = m_bloomUpRenderPass;
            upInfo.attachmentCount = 1;
            upInfo.pAttachments = &texture.view;
            upInfo.width = width;
            upInfo.height = height;
            upInfo.layers = 1;
            VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &upInfo, nullptr, upFramebuffer));
        }
        return true;
    };

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!createLevel(halfWidth, halfHeight, m_postChain.res.brightTextures[i], m_postChain.res.brightFramebuffers[i],
                         &m_postChain.res.bloomUpBrightFramebuffers[i])) {
            return false;
        }
        if (!createLevel(quarterWidth, quarterHeight, m_postChain.res.bloomDown1Textures[i],
                         m_postChain.res.bloomDown1Framebuffers[i], &m_postChain.res.bloomUpDown1Framebuffers[i])) {
            return false;
        }
        if (!createLevel(eighthWidth, eighthHeight, m_postChain.res.bloomDown2Textures[i],
                         m_postChain.res.bloomDown2Framebuffers[i], nullptr)) {
            return false;
        }
    }
    return true;
}

void Renderer::DestroyBloomResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    std::vector<VkFramebuffer>* framebufferLists[] = {
        &m_postChain.res.brightFramebuffers, &m_postChain.res.bloomDown1Framebuffers, &m_postChain.res.bloomDown2Framebuffers,
        &m_postChain.res.bloomUpBrightFramebuffers, &m_postChain.res.bloomUpDown1Framebuffers};
    for (std::vector<VkFramebuffer>* list : framebufferLists) {
        for (VkFramebuffer framebuffer : *list) {
            if (framebuffer != VK_NULL_HANDLE) {
                vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
            }
        }
        list->clear();
    }

    std::vector<GpuTexture>* textureLists[] = {&m_postChain.res.brightTextures, &m_postChain.res.bloomDown1Textures,
                                               &m_postChain.res.bloomDown2Textures};
    for (std::vector<GpuTexture>* list : textureLists) {
        for (GpuTexture& texture : *list) {
            gpu::DestroyGpuTexture(device, texture);
        }
        list->clear();
    }
}

bool Renderer::CreateSsaoResources() {
    const VkExtent2D extent = m_viewportExtent;
    const uint32_t width = std::max(1u, extent.width / 2);
    const uint32_t height = std::max(1u, extent.height / 2);

    m_postChain.res.aoTextures.assign(kMaxFramesInFlight, GpuTexture{});
    m_postChain.res.aoBlurTextures.assign(kMaxFramesInFlight, GpuTexture{});
    m_postChain.res.aoFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_postChain.res.aoBlurFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        GpuTexture* textures[2] = {&m_postChain.res.aoTextures[i], &m_postChain.res.aoBlurTextures[i]};
        VkFramebuffer* framebuffers[2] = {&m_postChain.res.aoFramebuffers[i], &m_postChain.res.aoBlurFramebuffers[i]};
        for (uint32_t t = 0; t < 2; ++t) {
            GpuTexture& texture = *textures[t];
            if (!CreateImage(width, height, kHdrFormat,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             VK_SAMPLE_COUNT_1_BIT, 1, texture.image, texture.memory)) {
                return false;
            }
            texture.mipLevels = 1;
            texture.view = CreateImageView(texture.image, kHdrFormat, VK_IMAGE_ASPECT_COLOR_BIT);
            if (texture.view == VK_NULL_HANDLE) {
                return false;
            }

            VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            createInfo.renderPass = m_postRenderPass;
            createInfo.attachmentCount = 1;
            createInfo.pAttachments = &texture.view;
            createInfo.width = width;
            createInfo.height = height;
            createInfo.layers = 1;
            VKE_VK_CHECK(
                vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr, framebuffers[t]));
        }
    }
    return true;
}

void Renderer::DestroySsaoResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (VkFramebuffer framebuffer : m_postChain.res.aoFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    for (VkFramebuffer framebuffer : m_postChain.res.aoBlurFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_postChain.res.aoFramebuffers.clear();
    m_postChain.res.aoBlurFramebuffers.clear();

    GpuTexture* textures[2] = {m_postChain.res.aoTextures.data(), m_postChain.res.aoBlurTextures.data()};
    const size_t counts[2] = {m_postChain.res.aoTextures.size(), m_postChain.res.aoBlurTextures.size()};
    for (uint32_t t = 0; t < 2; ++t) {
        for (size_t i = 0; i < counts[t]; ++i) {
            gpu::DestroyGpuTexture(device, textures[t][i]);
        }
    }
    m_postChain.res.aoTextures.clear();
    m_postChain.res.aoBlurTextures.clear();
}

bool Renderer::CreateSsrResources() {
    const VkExtent2D extent = m_viewportExtent;
    const uint32_t width = std::max(1u, extent.width / 2);
    const uint32_t height = std::max(1u, extent.height / 2);

    m_postChain.res.ssrTextures.assign(kMaxFramesInFlight, GpuTexture{});
    m_postChain.res.ssrFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        GpuTexture& texture = m_postChain.res.ssrTextures[i];
        if (!CreateImage(width, height, kHdrFormat,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, texture.image, texture.memory)) {
            return false;
        }
        texture.mipLevels = 1;
        texture.view = CreateImageView(texture.image, kHdrFormat, VK_IMAGE_ASPECT_COLOR_BIT);
        if (texture.view == VK_NULL_HANDLE) {
            return false;
        }

        VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        createInfo.renderPass = m_postRenderPass;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &texture.view;
        createInfo.width = width;
        createInfo.height = height;
        createInfo.layers = 1;
        VKE_VK_CHECK(
            vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr, &m_postChain.res.ssrFramebuffers[i]));
    }
    return true;
}

void Renderer::DestroySsrResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (VkFramebuffer framebuffer : m_postChain.res.ssrFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_postChain.res.ssrFramebuffers.clear();

    for (GpuTexture& texture : m_postChain.res.ssrTextures) {
        gpu::DestroyGpuTexture(device, texture);
    }
    m_postChain.res.ssrTextures.clear();
}

bool Renderer::CreateSsgiResources() {
    const VkExtent2D extent = m_viewportExtent;
    const uint32_t width = std::max(1u, extent.width / 2);
    const uint32_t height = std::max(1u, extent.height / 2);

    m_postChain.res.ssgiTextures.assign(kMaxFramesInFlight, GpuTexture{});
    m_postChain.res.ssgiFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        GpuTexture& texture = m_postChain.res.ssgiTextures[i];
        if (!CreateImage(width, height, kHdrFormat,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, texture.image, texture.memory)) {
            return false;
        }
        texture.mipLevels = 1;
        texture.view = CreateImageView(texture.image, kHdrFormat, VK_IMAGE_ASPECT_COLOR_BIT);
        if (texture.view == VK_NULL_HANDLE) {
            return false;
        }

        VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        createInfo.renderPass = m_postRenderPass;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &texture.view;
        createInfo.width = width;
        createInfo.height = height;
        createInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr,
                                             &m_postChain.res.ssgiFramebuffers[i]));
    }
    return true;
}

void Renderer::DestroySsgiResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (VkFramebuffer framebuffer : m_postChain.res.ssgiFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_postChain.res.ssgiFramebuffers.clear();

    for (GpuTexture& texture : m_postChain.res.ssgiTextures) {
        gpu::DestroyGpuTexture(device, texture);
    }
    m_postChain.res.ssgiTextures.clear();
}

void Renderer::DestroyTonemapFramebuffers() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    DestroyViewportTextureIds();
    for (VkFramebuffer framebuffer : m_postChain.res.tonemapFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    for (size_t i = 0; i < m_postChain.res.viewportViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_postChain.res.viewportViews[i],
                             m_postChain.res.viewportImages[i],
                             m_postChain.res.viewportMemories[i]);
    }
    m_postChain.res.tonemapFramebuffers.clear();
    m_postChain.res.viewportViews.clear();
    m_postChain.res.viewportImages.clear();
    m_postChain.res.viewportMemories.clear();
}

bool Renderer::CreateBloomDescriptors() {
    if (m_postPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(m_context.Device(), m_postPool, nullptr);
        m_postPool = VK_NULL_HANDLE;
    }

    const uint32_t setCount = kMaxFramesInFlight * 4;
    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSize.descriptorCount = setCount;

    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = setCount;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    VKE_VK_CHECK(vk::vkCreateDescriptorPool(m_context.Device(), &poolInfo, nullptr, &m_postPool));

    std::vector<VkDescriptorSetLayout> layouts(setCount, m_postSetLayout);
    m_brightInputSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_bloomDown1InputSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_bloomDown2InputSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_bloomUp1InputSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    std::vector<VkDescriptorSet> allocated(setCount, VK_NULL_HANDLE);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_postPool;
    allocateInfo.descriptorSetCount = setCount;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(m_context.Device(), &allocateInfo, allocated.data()));

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        m_brightInputSets[i] = allocated[i * 4 + 0];
        m_bloomDown1InputSets[i] = allocated[i * 4 + 1];
        m_bloomDown2InputSets[i] = allocated[i * 4 + 2];
        m_bloomUp1InputSets[i] = allocated[i * 4 + 3];

        VkDescriptorImageInfo brightSource{};
        brightSource.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        brightSource.imageView = m_scenePass.res.hdrResolveViews[i];
        brightSource.sampler = m_postSampler;

        VkDescriptorImageInfo down1Source{};
        down1Source.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        down1Source.imageView = m_postChain.res.brightTextures[i].view;
        down1Source.sampler = m_postSampler;

        VkDescriptorImageInfo down2Source{};
        down2Source.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        down2Source.imageView = m_postChain.res.bloomDown1Textures[i].view;
        down2Source.sampler = m_postSampler;

        VkDescriptorImageInfo upSource{};
        upSource.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        upSource.imageView = m_postChain.res.bloomDown2Textures[i].view;
        upSource.sampler = m_postSampler;

        VkDescriptorSet sets[4] = {m_brightInputSets[i], m_bloomDown1InputSets[i],
                                   m_bloomDown2InputSets[i], m_bloomUp1InputSets[i]};
        const VkDescriptorImageInfo* infos[4] = {&brightSource, &down1Source, &down2Source, &upSource};
        VkWriteDescriptorSet writes[4]{};
        for (uint32_t s = 0; s < 4; ++s) {
            writes[s].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[s].dstSet = sets[s];
            writes[s].dstBinding = 0;
            writes[s].descriptorCount = 1;
            writes[s].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[s].pImageInfo = infos[s];
        }
        vk::vkUpdateDescriptorSets(m_context.Device(), 4, writes, 0, nullptr);
    }
    return true;
}

bool Renderer::CreateSsaoDescriptors() {
    if (m_ssaoPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(m_context.Device(), m_ssaoPool, nullptr);
        m_ssaoPool = VK_NULL_HANDLE;
    }

    VkDescriptorPoolSize poolSizes[2]{};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    poolSizes[0].descriptorCount = kMaxFramesInFlight;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSizes[1].descriptorCount = kMaxFramesInFlight * 3;

    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = kMaxFramesInFlight;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    VKE_VK_CHECK(vk::vkCreateDescriptorPool(m_context.Device(), &poolInfo, nullptr, &m_ssaoPool));

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_ssaoSetLayout);
    m_ssaoSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_ssaoPool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(m_context.Device(), &allocateInfo, m_ssaoSets.data()));

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorBufferInfo bufferInfo{};
        bufferInfo.buffer = m_sceneUniformBuffers[i].buffer;
        bufferInfo.range = sizeof(SceneUniform);

        VkDescriptorImageInfo depthInfo{};
        depthInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        depthInfo.imageView = m_scenePass.res.depthViews[i];
        depthInfo.sampler = m_depthSampler;

        VkDescriptorImageInfo aoInfo{};
        aoInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        aoInfo.imageView = m_postChain.res.aoTextures[i].view;
        aoInfo.sampler = m_postSampler;

        // 延迟模式绑定 G-Buffer 法线；前向模式绑定占位深度（着色器按 flags 忽略）。
        VkDescriptorImageInfo normalInfo{};
        normalInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        normalInfo.imageView = (m_deferredActive && i < m_deferredPass.res.normalViews.size())
                                   ? m_deferredPass.res.normalViews[i]
                                   : m_scenePass.res.dummyDepthTexture.view;
        normalInfo.sampler = m_depthSampler;

        VkWriteDescriptorSet writes[4]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = m_ssaoSets[i];
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[0].pBufferInfo = &bufferInfo;

        const VkDescriptorImageInfo* images[3] = {&depthInfo, &aoInfo, &normalInfo};
        for (uint32_t binding = 1; binding <= 3; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = m_ssaoSets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[binding].pImageInfo = images[binding - 1];
        }
        vk::vkUpdateDescriptorSets(m_context.Device(), 4, writes, 0, nullptr);
    }
    return true;
}

bool Renderer::CreateSsrDescriptors() {
    if (m_ssrPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(m_context.Device(), m_ssrPool, nullptr);
        m_ssrPool = VK_NULL_HANDLE;
    }

    VkDescriptorPoolSize poolSizes[2]{};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    poolSizes[0].descriptorCount = kMaxFramesInFlight;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSizes[1].descriptorCount = kMaxFramesInFlight * 3;

    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = kMaxFramesInFlight;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    VKE_VK_CHECK(vk::vkCreateDescriptorPool(m_context.Device(), &poolInfo, nullptr, &m_ssrPool));

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_ssrSetLayout);
    m_ssrSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_ssrPool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(m_context.Device(), &allocateInfo, m_ssrSets.data()));

    const bool msaa = m_sampleCount > VK_SAMPLE_COUNT_1_BIT;
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorBufferInfo bufferInfo{};
        bufferInfo.buffer = m_sceneUniformBuffers[i].buffer;
        bufferInfo.range = sizeof(SceneUniform);

        VkDescriptorImageInfo depthInfo{};
        depthInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        depthInfo.imageView = msaa ? m_scenePass.res.dummyDepthTexture.view : m_scenePass.res.depthViews[i];
        depthInfo.sampler = m_depthSampler;

        VkDescriptorImageInfo hdrInfo{};
        hdrInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        hdrInfo.imageView = m_scenePass.res.hdrResolveViews[i];
        hdrInfo.sampler = m_hdrSampler;

        // 延迟模式绑定 G-Buffer 法线+粗糙度；前向模式绑定占位深度（着色器按标志忽略）。
        VkDescriptorImageInfo normalInfo{};
        normalInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        normalInfo.imageView = (m_deferredActive && i < m_deferredPass.res.normalViews.size())
                                   ? m_deferredPass.res.normalViews[i]
                                   : m_scenePass.res.dummyDepthTexture.view;
        normalInfo.sampler = m_depthSampler;

        VkWriteDescriptorSet writes[4]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = m_ssrSets[i];
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[0].pBufferInfo = &bufferInfo;

        const VkDescriptorImageInfo* images[3] = {&depthInfo, &hdrInfo, &normalInfo};
        for (uint32_t binding = 1; binding <= 3; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = m_ssrSets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[binding].pImageInfo = images[binding - 1];
        }
        vk::vkUpdateDescriptorSets(m_context.Device(), 4, writes, 0, nullptr);
    }
    return true;
}

bool Renderer::CreateSsgiDescriptors() {
    if (m_ssgiSetLayout == VK_NULL_HANDLE) {
        return false;
    }
    if (m_ssgiPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(m_context.Device(), m_ssgiPool, nullptr);
        m_ssgiPool = VK_NULL_HANDLE;
    }

    VkDescriptorPoolSize poolSizes[2]{};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    poolSizes[0].descriptorCount = kMaxFramesInFlight;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSizes[1].descriptorCount = kMaxFramesInFlight * 4;

    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = kMaxFramesInFlight;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    VKE_VK_CHECK(vk::vkCreateDescriptorPool(m_context.Device(), &poolInfo, nullptr, &m_ssgiPool));

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_ssgiSetLayout);
    m_ssgiSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_ssgiPool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(m_context.Device(), &allocateInfo, m_ssgiSets.data()));

    const bool msaa = m_sampleCount > VK_SAMPLE_COUNT_1_BIT;
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorBufferInfo bufferInfo{};
        bufferInfo.buffer = m_sceneUniformBuffers[i].buffer;
        bufferInfo.range = sizeof(SceneUniform);

        VkDescriptorImageInfo depthInfo{};
        depthInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        depthInfo.imageView = msaa ? m_scenePass.res.dummyDepthTexture.view : m_scenePass.res.depthViews[i];
        depthInfo.sampler = m_depthSampler;

        VkDescriptorImageInfo hdrInfo{};
        hdrInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        hdrInfo.imageView = m_scenePass.res.hdrResolveViews[i];
        hdrInfo.sampler = m_hdrSampler;

        // 延迟模式绑定 G-Buffer 法线与反照率；前向模式绑定占位深度（着色器按标志忽略）。
        const bool hasGBuffer = m_deferredActive && i < m_deferredPass.res.normalViews.size() &&
                                i < m_deferredPass.res.albedoViews.size();

        VkDescriptorImageInfo normalInfo{};
        normalInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        normalInfo.imageView = hasGBuffer ? m_deferredPass.res.normalViews[i]
                                          : m_scenePass.res.dummyDepthTexture.view;
        normalInfo.sampler = m_depthSampler;

        VkDescriptorImageInfo albedoInfo{};
        albedoInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        albedoInfo.imageView = hasGBuffer ? m_deferredPass.res.albedoViews[i]
                                          : m_scenePass.res.dummyDepthTexture.view;
        albedoInfo.sampler = m_hdrSampler;

        VkWriteDescriptorSet writes[5]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = m_ssgiSets[i];
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[0].pBufferInfo = &bufferInfo;

        const VkDescriptorImageInfo* images[4] = {&depthInfo, &hdrInfo, &normalInfo, &albedoInfo};
        for (uint32_t binding = 1; binding <= 4; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = m_ssgiSets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[binding].pImageInfo = images[binding - 1];
        }
        vk::vkUpdateDescriptorSets(m_context.Device(), 5, writes, 0, nullptr);
    }
    return true;
}

bool Renderer::CreateTonemapDescriptors() {
    if (m_tonemapPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(m_context.Device(), m_tonemapPool, nullptr);
        m_tonemapPool = VK_NULL_HANDLE;
    }
    {
        VkDescriptorPoolSize poolSizes[2]{};
        poolSizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        poolSizes[0].descriptorCount = kMaxFramesInFlight * 8;
        poolSizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        poolSizes[1].descriptorCount = kMaxFramesInFlight;

        VkDescriptorPoolCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        createInfo.maxSets = kMaxFramesInFlight;
        createInfo.poolSizeCount = 2;
        createInfo.pPoolSizes = poolSizes;
        VKE_VK_CHECK(vk::vkCreateDescriptorPool(m_context.Device(), &createInfo, nullptr, &m_tonemapPool));
    }

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_tonemapSetLayout);
    m_tonemapSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_tonemapPool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(m_context.Device(), &allocateInfo, m_tonemapSets.data()));

    const bool msaa = m_sampleCount > VK_SAMPLE_COUNT_1_BIT;
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorBufferInfo bufferInfo{};
        bufferInfo.buffer = m_sceneUniformBuffers[i].buffer;
        bufferInfo.range = sizeof(SceneUniform);

        VkDescriptorImageInfo imageInfos[8]{};
        imageInfos[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[0].imageView = m_scenePass.res.hdrResolveViews[i];
        imageInfos[0].sampler = m_hdrSampler;
        imageInfos[1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[1].imageView = m_postChain.res.brightTextures[i].view;
        imageInfos[1].sampler = m_postSampler;
        imageInfos[2].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[2].imageView = m_postChain.res.aoBlurTextures[i].view;
        imageInfos[2].sampler = m_postSampler;
        imageInfos[3].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[3].imageView = m_postChain.res.ssrTextures[i].view;
        imageInfos[3].sampler = m_postSampler;
        imageInfos[4].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[4].imageView = msaa ? m_scenePass.res.dummyDepthTexture.view : m_scenePass.res.depthViews[i];
        imageInfos[4].sampler = m_depthSampler;
        imageInfos[5].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[5].imageView = m_postChain.res.ssgiTextures[i].view;
        imageInfos[5].sampler = m_postSampler;
        // 皮肤次表面掩码：延迟模式绑定 G-Buffer materialB，前向模式绑定占位深度。
        const bool hasSssMask = m_deferredActive && i < m_deferredPass.res.materialBViews.size();
        imageInfos[6].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[6].imageView = hasSssMask ? m_deferredPass.res.materialBViews[i]
                                             : m_scenePass.res.dummyDepthTexture.view;
        imageInfos[6].sampler = m_depthSampler;
        // 材质掩码：延迟模式绑定 G-Buffer materialA（x = 着色模型），用于限定 NPR 描边。
        const bool hasMaterialA = m_deferredActive && i < m_deferredPass.res.materialAViews.size();
        imageInfos[7].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[7].imageView = hasMaterialA ? m_deferredPass.res.materialAViews[i]
                                               : m_scenePass.res.dummyDepthTexture.view;
        imageInfos[7].sampler = m_depthSampler;

        VkWriteDescriptorSet writes[9]{};
        for (uint32_t binding = 0; binding < 5; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = m_tonemapSets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[binding].pImageInfo = &imageInfos[binding];
        }
        writes[5].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[5].dstSet = m_tonemapSets[i];
        writes[5].dstBinding = 5;
        writes[5].descriptorCount = 1;
        writes[5].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[5].pBufferInfo = &bufferInfo;
        writes[6].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[6].dstSet = m_tonemapSets[i];
        writes[6].dstBinding = 6;
        writes[6].descriptorCount = 1;
        writes[6].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[6].pImageInfo = &imageInfos[5];
        writes[7].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[7].dstSet = m_tonemapSets[i];
        writes[7].dstBinding = 7;
        writes[7].descriptorCount = 1;
        writes[7].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[7].pImageInfo = &imageInfos[6];
        writes[8].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[8].dstSet = m_tonemapSets[i];
        writes[8].dstBinding = 8;
        writes[8].descriptorCount = 1;
        writes[8].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[8].pImageInfo = &imageInfos[7];
        vk::vkUpdateDescriptorSets(m_context.Device(), 9, writes, 0, nullptr);
    }
    return true;
}

bool Renderer::CreateAaDescriptors() {
    if (m_aaSetLayout == VK_NULL_HANDLE) {
        return false;
    }
    if (m_aaPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(m_context.Device(), m_aaPool, nullptr);
        m_aaPool = VK_NULL_HANDLE;
    }

    VkDescriptorPoolSize poolSizes[2]{};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSizes[0].descriptorCount = kMaxFramesInFlight * 3;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    poolSizes[1].descriptorCount = kMaxFramesInFlight;

    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = kMaxFramesInFlight;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    VKE_VK_CHECK(vk::vkCreateDescriptorPool(m_context.Device(), &poolInfo, nullptr, &m_aaPool));

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_aaSetLayout);
    m_aaSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_aaPool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(m_context.Device(), &allocateInfo, m_aaSets.data()));

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorImageInfo imageInfos[3]{};
        imageInfos[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[0].imageView = m_postChain.res.viewportViews[i];
        imageInfos[0].sampler = m_postSampler;
        imageInfos[1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        imageInfos[1].imageView = m_postChain.res.aaHistoryViews[i];
        imageInfos[1].sampler = m_postSampler;
        imageInfos[2].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        // 多采样深度不能绑定为普通采样器；MSAA 开启时用视口纹理占位（此时不启用重投影）。
        imageInfos[2].imageView =
            (m_sampleCount == VK_SAMPLE_COUNT_1_BIT) ? m_scenePass.res.depthViews[i] : m_postChain.res.viewportViews[i];
        imageInfos[2].sampler = m_depthSampler;

        VkDescriptorBufferInfo sceneInfo{};
        sceneInfo.buffer = m_sceneUniformBuffers[i].buffer;
        sceneInfo.range = sizeof(SceneUniform);

        VkWriteDescriptorSet writes[4]{};
        for (uint32_t binding = 0; binding < 3; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = m_aaSets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[binding].pImageInfo = &imageInfos[binding];
        }
        writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[3].dstSet = m_aaSets[i];
        writes[3].dstBinding = 3;
        writes[3].descriptorCount = 1;
        writes[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[3].pBufferInfo = &sceneInfo;
        vk::vkUpdateDescriptorSets(m_context.Device(), 4, writes, 0, nullptr);
    }
    return true;
}

} // namespace vke
