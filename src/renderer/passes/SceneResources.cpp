#include "renderer/Renderer.h"

#include "renderer/gpu/GpuImageUtils.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace vke {
namespace {

constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;

} // namespace

// 场景主通道 HDR / 深度附件的生命周期实现。
// 数据本身由 ScenePass::Resources 持有，这里只负责创建与销毁。

bool Renderer::CreateSceneResources() {
    const bool msaa = m_sampleCount > VK_SAMPLE_COUNT_1_BIT;
    const VkExtent2D extent = m_viewportExtent;

    // 1x1 占位深度：MSAA 深度无法采样，景深/运动模糊/SSR 关闭时仍保证描述符合法。
    if (!CreateImage(1, 1, kDepthFormat, VK_IMAGE_USAGE_SAMPLED_BIT, VK_SAMPLE_COUNT_1_BIT, 1,
                     m_scenePass.res.dummyDepthTexture.image, m_scenePass.res.dummyDepthTexture.memory)) {
        return false;
    }
    m_scenePass.res.dummyDepthTexture.mipLevels = 1;
    m_scenePass.res.dummyDepthTexture.view =
        CreateImageView(m_scenePass.res.dummyDepthTexture.image, kDepthFormat, VK_IMAGE_ASPECT_DEPTH_BIT);
    if (m_scenePass.res.dummyDepthTexture.view == VK_NULL_HANDLE) {
        return false;
    }
    {
        VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
        if (BeginSingleTimeCommands(commandBuffer)) {
            gpu::ImageBarrier(commandBuffer, m_scenePass.res.dummyDepthTexture.image,
                              VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0,
                              VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            EndSingleTimeCommands(commandBuffer);
        }
    }

    m_scenePass.res.hdrColorImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_scenePass.res.hdrColorMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_scenePass.res.hdrColorViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_scenePass.res.hdrResolveImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_scenePass.res.hdrResolveMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_scenePass.res.hdrResolveViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_scenePass.res.depthImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_scenePass.res.depthMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_scenePass.res.depthViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_scenePass.res.sceneFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (msaa) {
            if (!CreateImage(extent.width, extent.height, kHdrFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                             m_sampleCount, 1, m_scenePass.res.hdrColorImages[i], m_scenePass.res.hdrColorMemories[i])) {
                return false;
            }
            m_scenePass.res.hdrColorViews[i] = CreateImageView(m_scenePass.res.hdrColorImages[i], kHdrFormat, VK_IMAGE_ASPECT_COLOR_BIT);
            if (m_scenePass.res.hdrColorViews[i] == VK_NULL_HANDLE) {
                return false;
            }
        }

        if (!CreateImage(extent.width, extent.height, kHdrFormat,
                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, m_scenePass.res.hdrResolveImages[i], m_scenePass.res.hdrResolveMemories[i])) {
            return false;
        }
        m_scenePass.res.hdrResolveViews[i] =
            CreateImageView(m_scenePass.res.hdrResolveImages[i], kHdrFormat, VK_IMAGE_ASPECT_COLOR_BIT);
        if (m_scenePass.res.hdrResolveViews[i] == VK_NULL_HANDLE) {
            return false;
        }

        if (!CreateImage(extent.width, extent.height, kDepthFormat,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         m_sampleCount, 1, m_scenePass.res.depthImages[i], m_scenePass.res.depthMemories[i])) {
            return false;
        }
        m_scenePass.res.depthViews[i] = CreateImageView(m_scenePass.res.depthImages[i], kDepthFormat, VK_IMAGE_ASPECT_DEPTH_BIT);
        if (m_scenePass.res.depthViews[i] == VK_NULL_HANDLE) {
            return false;
        }

        VkImageView attachments[3] = {msaa ? m_scenePass.res.hdrColorViews[i] : m_scenePass.res.hdrResolveViews[i], m_scenePass.res.depthViews[i],
                                      m_scenePass.res.hdrResolveViews[i]};
        VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        createInfo.renderPass = m_sceneRenderPass;
        createInfo.attachmentCount = msaa ? 3u : 2u;
        createInfo.pAttachments = attachments;
        createInfo.width = extent.width;
        createInfo.height = extent.height;
        createInfo.layers = 1;
        VKE_VK_CHECK(
            vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr, &m_scenePass.res.sceneFramebuffers[i]));
    }

    // OIT 附件：仅 1x 采样时可创建（MSAA 深度与单采样附件不兼容）。
    m_scenePass.res.oitAccumImages.clear();
    m_scenePass.res.oitAccumMemories.clear();
    m_scenePass.res.oitAccumViews.clear();
    m_scenePass.res.oitRevealImages.clear();
    m_scenePass.res.oitRevealMemories.clear();
    m_scenePass.res.oitRevealViews.clear();
    m_scenePass.res.oitFramebuffers.clear();
    if (!msaa) {
        m_scenePass.res.oitAccumImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
        m_scenePass.res.oitAccumMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
        m_scenePass.res.oitAccumViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
        m_scenePass.res.oitRevealImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
        m_scenePass.res.oitRevealMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
        m_scenePass.res.oitRevealViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
        m_scenePass.res.oitFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
        for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
            const VkImageUsageFlags oitUsage =
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
            if (!CreateImage(extent.width, extent.height, kHdrFormat, oitUsage,
                             VK_SAMPLE_COUNT_1_BIT, 1, m_scenePass.res.oitAccumImages[i],
                             m_scenePass.res.oitAccumMemories[i]) ||
                !CreateImage(extent.width, extent.height, kHdrFormat, oitUsage,
                             VK_SAMPLE_COUNT_1_BIT, 1, m_scenePass.res.oitRevealImages[i],
                             m_scenePass.res.oitRevealMemories[i])) {
                return false;
            }
            m_scenePass.res.oitAccumViews[i] = CreateImageView(
                m_scenePass.res.oitAccumImages[i], kHdrFormat, VK_IMAGE_ASPECT_COLOR_BIT);
            m_scenePass.res.oitRevealViews[i] = CreateImageView(
                m_scenePass.res.oitRevealImages[i], kHdrFormat, VK_IMAGE_ASPECT_COLOR_BIT);
            if (m_scenePass.res.oitAccumViews[i] == VK_NULL_HANDLE ||
                m_scenePass.res.oitRevealViews[i] == VK_NULL_HANDLE) {
                return false;
            }

            VkImageView oitAttachments[4] = {m_scenePass.res.oitAccumViews[i],
                                             m_scenePass.res.oitRevealViews[i],
                                             m_scenePass.res.hdrResolveViews[i],
                                             m_scenePass.res.depthViews[i]};
            VkFramebufferCreateInfo fbInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fbInfo.renderPass = m_oitRenderPass;
            fbInfo.attachmentCount = 4;
            fbInfo.pAttachments = oitAttachments;
            fbInfo.width = extent.width;
            fbInfo.height = extent.height;
            fbInfo.layers = 1;
            VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &fbInfo, nullptr,
                                                 &m_scenePass.res.oitFramebuffers[i]));
        }
    }
    return true;
}

void Renderer::DestroySceneResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (VkFramebuffer framebuffer : m_scenePass.res.sceneFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_scenePass.res.sceneFramebuffers.clear();

    for (VkFramebuffer framebuffer : m_scenePass.res.oitFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_scenePass.res.oitFramebuffers.clear();
    for (size_t i = 0; i < m_scenePass.res.oitAccumViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_scenePass.res.oitAccumViews[i],
                             m_scenePass.res.oitAccumImages[i],
                             m_scenePass.res.oitAccumMemories[i]);
    }
    m_scenePass.res.oitAccumImages.clear();
    m_scenePass.res.oitAccumMemories.clear();
    m_scenePass.res.oitAccumViews.clear();
    for (size_t i = 0; i < m_scenePass.res.oitRevealViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_scenePass.res.oitRevealViews[i],
                             m_scenePass.res.oitRevealImages[i],
                             m_scenePass.res.oitRevealMemories[i]);
    }
    m_scenePass.res.oitRevealImages.clear();
    m_scenePass.res.oitRevealMemories.clear();
    m_scenePass.res.oitRevealViews.clear();

    // OIT 输入附件描述符池依赖这些视图，一并释放（描述符集随池销毁）。
    if (m_oitPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_oitPool, nullptr);
        m_oitPool = VK_NULL_HANDLE;
    }
    m_oitInputSets.clear();

    for (size_t i = 0; i < m_scenePass.res.hdrColorViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_scenePass.res.hdrColorViews[i],
                             m_scenePass.res.hdrColorImages[i],
                             m_scenePass.res.hdrColorMemories[i]);
    }
    m_scenePass.res.hdrColorImages.clear();
    m_scenePass.res.hdrColorMemories.clear();
    m_scenePass.res.hdrColorViews.clear();

    for (size_t i = 0; i < m_scenePass.res.hdrResolveViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_scenePass.res.hdrResolveViews[i],
                             m_scenePass.res.hdrResolveImages[i],
                             m_scenePass.res.hdrResolveMemories[i]);
    }
    m_scenePass.res.hdrResolveImages.clear();
    m_scenePass.res.hdrResolveMemories.clear();
    m_scenePass.res.hdrResolveViews.clear();

    for (size_t i = 0; i < m_scenePass.res.depthViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_scenePass.res.depthViews[i],
                             m_scenePass.res.depthImages[i],
                             m_scenePass.res.depthMemories[i]);
    }
    m_scenePass.res.depthImages.clear();
    m_scenePass.res.depthMemories.clear();
    m_scenePass.res.depthViews.clear();

    gpu::DestroyGpuTexture(device, m_scenePass.res.dummyDepthTexture);
}

// OIT 输入附件描述符：每帧槽一份，引用当前累积 / 透射率纹理（随 resize 重建）。
bool Renderer::CreateOitDescriptors() {
    VkDevice device = m_context.Device();
    if (m_oitPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_oitPool, nullptr);
        m_oitPool = VK_NULL_HANDLE;
    }
    m_oitInputSets.clear();
    // MSAA 或描述符布局未就绪时不启用 OIT。
    if (m_oitSetLayout == VK_NULL_HANDLE ||
        m_scenePass.res.oitAccumViews.size() < kMaxFramesInFlight) {
        return true;
    }

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    poolSize.descriptorCount = kMaxFramesInFlight * 2;
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = kMaxFramesInFlight;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (vk::vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_oitPool) != VK_SUCCESS) {
        return false;
    }

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_oitSetLayout);
    m_oitInputSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_oitPool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    if (vk::vkAllocateDescriptorSets(device, &allocateInfo, m_oitInputSets.data()) != VK_SUCCESS) {
        return false;
    }

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorImageInfo infos[2]{};
        infos[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        infos[0].imageView = m_scenePass.res.oitAccumViews[i];
        infos[1].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        infos[1].imageView = m_scenePass.res.oitRevealViews[i];

        VkWriteDescriptorSet writes[2]{};
        for (uint32_t b = 0; b < 2; ++b) {
            writes[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[b].dstSet = m_oitInputSets[i];
            writes[b].dstBinding = b;
            writes[b].descriptorCount = 1;
            writes[b].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
            writes[b].pImageInfo = &infos[b];
        }
        vk::vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
    }
    return true;
}

// 遮挡剔除资源：固定宽度 320 的低分辨率深度目标，高度按视口宽高比换算。
bool Renderer::CreateOcclusionResources() {
    m_occlusionWidth = 320;
    const float aspect = static_cast<float>(m_viewportExtent.height) /
                         static_cast<float>(std::max(1u, m_viewportExtent.width));
    m_occlusionHeight = static_cast<uint32_t>(std::clamp(
        static_cast<int>(std::lround(static_cast<float>(m_occlusionWidth) * aspect)), 64, 320));

    m_occlusionDepthImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_occlusionDepthMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_occlusionDepthViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_occlusionFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_occlusionReadbackBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_occlusionReadbackMapped.assign(kMaxFramesInFlight, nullptr);
    m_occlusionSlotViewProjection.assign(kMaxFramesInFlight, glm::mat4(0.0f));

    const VkDeviceSize readbackSize =
        static_cast<VkDeviceSize>(m_occlusionWidth) * m_occlusionHeight * sizeof(float);
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateImage(m_occlusionWidth, m_occlusionHeight, kDepthFormat,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                             VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, m_occlusionDepthImages[i],
                         m_occlusionDepthMemories[i])) {
            return false;
        }
        m_occlusionDepthViews[i] = CreateImageView(m_occlusionDepthImages[i], kDepthFormat,
                                                  VK_IMAGE_ASPECT_DEPTH_BIT);
        if (m_occlusionDepthViews[i] == VK_NULL_HANDLE) {
            return false;
        }

        VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        createInfo.renderPass = m_occlusionRenderPass;
        createInfo.attachmentCount = 1;
        createInfo.pAttachments = &m_occlusionDepthViews[i];
        createInfo.width = m_occlusionWidth;
        createInfo.height = m_occlusionHeight;
        createInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr,
                                             &m_occlusionFramebuffers[i]));

        if (!CreateBuffer(readbackSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_occlusionReadbackBuffers[i])) {
            return false;
        }
        if (vk::vkMapMemory(m_context.Device(), m_occlusionReadbackBuffers[i].memory, 0,
                            readbackSize, 0, &m_occlusionReadbackMapped[i]) != VK_SUCCESS) {
            return false;
        }
        std::memset(m_occlusionReadbackMapped[i], 0, static_cast<size_t>(readbackSize));
        m_occlusionDataValid[i] = false;
    }
    m_occlusionCulledCount = 0;
    return true;
}

void Renderer::DestroyOcclusionResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (VkFramebuffer framebuffer : m_occlusionFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_occlusionFramebuffers.clear();

    for (size_t i = 0; i < m_occlusionDepthViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_occlusionDepthViews[i], m_occlusionDepthImages[i],
                             m_occlusionDepthMemories[i]);
    }
    m_occlusionDepthViews.clear();
    m_occlusionDepthImages.clear();
    m_occlusionDepthMemories.clear();

    for (size_t i = 0; i < m_occlusionReadbackBuffers.size(); ++i) {
        if (i < m_occlusionReadbackMapped.size() && m_occlusionReadbackMapped[i] != nullptr) {
            vk::vkUnmapMemory(device, m_occlusionReadbackBuffers[i].memory);
        }
        gpu::DestroyGpuBuffer(device, m_occlusionReadbackBuffers[i]);
    }
    m_occlusionReadbackBuffers.clear();
    m_occlusionReadbackMapped.clear();
    m_occlusionSlotViewProjection.clear();
    for (bool& valid : m_occlusionDataValid) {
        valid = false;
    }
    m_occlusionWidth = 0;
    m_occlusionHeight = 0;
    m_occlusionCulledCount = 0;
}

// 平面反射渲染目标：半分辨率 HDR + 深度，每个帧槽一份。
bool Renderer::CreatePlanarReflectionResources() {
    const VkExtent2D extent = m_viewportExtent;
    const uint32_t width = std::max(1u, extent.width / 2);
    const uint32_t height = std::max(1u, extent.height / 2);

    m_planarReflectionTextures.assign(kMaxFramesInFlight, GpuTexture{});
    m_planarReflectionDepthImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_planarReflectionDepthMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_planarReflectionDepthViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_planarReflectionFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        GpuTexture& texture = m_planarReflectionTextures[i];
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

        if (!CreateImage(width, height, kDepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, m_planarReflectionDepthImages[i],
                         m_planarReflectionDepthMemories[i])) {
            return false;
        }
        m_planarReflectionDepthViews[i] = CreateImageView(
            m_planarReflectionDepthImages[i], kDepthFormat, VK_IMAGE_ASPECT_DEPTH_BIT);
        if (m_planarReflectionDepthViews[i] == VK_NULL_HANDLE) {
            return false;
        }

        VkImageView attachments[2] = {texture.view, m_planarReflectionDepthViews[i]};
        VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        createInfo.renderPass = m_reflectionRenderPass;
        createInfo.attachmentCount = 2;
        createInfo.pAttachments = attachments;
        createInfo.width = width;
        createInfo.height = height;
        createInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr,
                                             &m_planarReflectionFramebuffers[i]));
    }
    return true;
}

void Renderer::DestroyPlanarReflectionResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (VkFramebuffer framebuffer : m_planarReflectionFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_planarReflectionFramebuffers.clear();

    for (GpuTexture& texture : m_planarReflectionTextures) {
        gpu::DestroyGpuTexture(device, texture);
    }
    m_planarReflectionTextures.clear();

    for (size_t i = 0; i < m_planarReflectionDepthViews.size(); ++i) {
        gpu::DestroyGpuImage(device, m_planarReflectionDepthViews[i],
                             m_planarReflectionDepthImages[i],
                             m_planarReflectionDepthMemories[i]);
    }
    m_planarReflectionDepthViews.clear();
    m_planarReflectionDepthImages.clear();
    m_planarReflectionDepthMemories.clear();
}

// 平面反射的镜像相机描述符集：布局与主场景相同，只把绑定 0 换成镜像 UBO、
// 绑定 11 换成占位纹理（避免反射通道采样自身形成反馈回路）。
bool Renderer::CreatePlanarReflectionDescriptors() {
    if (m_sceneSetLayout == VK_NULL_HANDLE || m_sceneUniformBuffers.size() < kMaxFramesInFlight ||
        m_reflectionUniformBuffers.size() < kMaxFramesInFlight) {
        return false;
    }
    if (m_reflectionPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(m_context.Device(), m_reflectionPool, nullptr);
        m_reflectionPool = VK_NULL_HANDLE;
    }

    VkDescriptorPoolSize poolSizes[3]{};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    poolSizes[0].descriptorCount = kMaxFramesInFlight;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    // 与主场景布局一致：额外包含虚拟纹理图集与页表两个贴图绑定。
    poolSizes[1].descriptorCount = kMaxFramesInFlight * 8;
    poolSizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    // 额外包含虚拟纹理反馈缓冲。
    poolSizes[2].descriptorCount = kMaxFramesInFlight * 6;

    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = kMaxFramesInFlight;
    poolInfo.poolSizeCount = 3;
    poolInfo.pPoolSizes = poolSizes;
    VKE_VK_CHECK(
        vk::vkCreateDescriptorPool(m_context.Device(), &poolInfo, nullptr, &m_reflectionPool));

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_sceneSetLayout);
    m_reflectionSceneSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_reflectionPool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(m_context.Device(), &allocateInfo,
                                              m_reflectionSceneSets.data()));

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorBufferInfo bufferInfo{};
        bufferInfo.buffer = m_reflectionUniformBuffers[i].buffer;
        bufferInfo.range = sizeof(SceneUniform);

        VkDescriptorImageInfo shadowInfo{};
        shadowInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        shadowInfo.imageView = m_shadowPass.res.shadowArrayViews[i];
        shadowInfo.sampler = m_shadowPass.res.shadowSampler;

        VkDescriptorImageInfo irradianceInfo{};
        irradianceInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        irradianceInfo.imageView = m_irradianceTexture.view;
        irradianceInfo.sampler = m_cubeSampler;

        VkDescriptorImageInfo prefilteredInfo{};
        prefilteredInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        prefilteredInfo.imageView = m_prefilteredTexture.view;
        prefilteredInfo.sampler = m_cubeSampler;

        VkDescriptorImageInfo brdfInfo{};
        brdfInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        brdfInfo.imageView = m_brdfTexture.view;
        brdfInfo.sampler = m_lutSampler;

        VkDescriptorBufferInfo instanceInfo{};
        instanceInfo.buffer = m_instanceBuffers[i].buffer;
        instanceInfo.range = VK_WHOLE_SIZE;

        VkDescriptorBufferInfo lightInfo{};
        lightInfo.buffer = m_lightBuffers[i].buffer;
        lightInfo.range = VK_WHOLE_SIZE;

        VkDescriptorBufferInfo clusterCountInfo{};
        clusterCountInfo.buffer = m_clusterCountBuffers[i].buffer;
        clusterCountInfo.range = VK_WHOLE_SIZE;

        VkDescriptorBufferInfo clusterIndexInfo{};
        clusterIndexInfo.buffer = m_clusterIndexBuffers[i].buffer;
        clusterIndexInfo.range = VK_WHOLE_SIZE;

        VkDescriptorBufferInfo lightMatrixInfo{};
        lightMatrixInfo.buffer = m_shadowPass.res.lightShadowMatrixBuffers[i].buffer;
        lightMatrixInfo.range = VK_WHOLE_SIZE;

        VkDescriptorImageInfo lightShadowInfo{};
        lightShadowInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        lightShadowInfo.imageView = m_shadowPass.res.lightShadowArrayViews[i];
        lightShadowInfo.sampler = m_shadowPass.res.lightShadowSampler;

        // 反射通道内不再采样反射纹理，绑定占位深度避免读写同一附件。
        VkDescriptorImageInfo placeholderInfo{};
        placeholderInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        placeholderInfo.imageView = m_scenePass.res.dummyDepthTexture.view;
        placeholderInfo.sampler = m_depthSampler;

        VkWriteDescriptorSet writes[12]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = m_reflectionSceneSets[i];
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[0].pBufferInfo = &bufferInfo;

        const VkDescriptorImageInfo* imageInfos[4] = {&shadowInfo, &irradianceInfo,
                                                     &prefilteredInfo, &brdfInfo};
        for (uint32_t binding = 1; binding < 5; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = m_reflectionSceneSets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[binding].pImageInfo = imageInfos[binding - 1];
        }

        VkDescriptorBufferInfo* bufferInfos[5] = {&instanceInfo, &lightInfo, &clusterCountInfo,
                                                  &clusterIndexInfo, &lightMatrixInfo};
        for (uint32_t binding = 5; binding < 10; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = m_reflectionSceneSets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[binding].pBufferInfo = bufferInfos[binding - 5];
        }

        writes[10].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[10].dstSet = m_reflectionSceneSets[i];
        writes[10].dstBinding = 10;
        writes[10].descriptorCount = 1;
        writes[10].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[10].pImageInfo = &lightShadowInfo;

        writes[11].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[11].dstSet = m_reflectionSceneSets[i];
        writes[11].dstBinding = 11;
        writes[11].descriptorCount = 1;
        writes[11].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[11].pImageInfo = &placeholderInfo;

        vk::vkUpdateDescriptorSets(m_context.Device(), 12, writes, 0, nullptr);
    }

    // 主场景描述符的绑定 11 指向本帧的反射结果，供镜面材质采样。
    for (uint32_t i = 0; i < kMaxFramesInFlight && i < m_sceneSets.size(); ++i) {
        VkDescriptorImageInfo reflectionInfo{};
        reflectionInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        reflectionInfo.imageView = (i < m_planarReflectionTextures.size() &&
                                    m_planarReflectionTextures[i].view != VK_NULL_HANDLE)
                                       ? m_planarReflectionTextures[i].view
                                       : m_scenePass.res.dummyDepthTexture.view;
        reflectionInfo.sampler = m_postSampler;

        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = m_sceneSets[i];
        write.dstBinding = 11;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &reflectionInfo;
        vk::vkUpdateDescriptorSets(m_context.Device(), 1, &write, 0, nullptr);
    }
    // 反射通道使用同一套网格着色器，需补齐虚拟纹理绑定。
    UpdateVirtualTextureDescriptors();
    return true;
}

// GPU 聚簇：set0 = 光源输入 + 簇计数 / 簇索引输出，配合独立 compute 命令队列。
bool Renderer::CreateClusterComputeResources() {
    if (m_lightBuffers.size() < kMaxFramesInFlight ||
        m_clusterCountBuffers.size() < kMaxFramesInFlight ||
        m_clusterIndexBuffers.size() < kMaxFramesInFlight) {
        return false;
    }
    VkDevice device = m_context.Device();

    VkDescriptorSetLayoutBinding bindings[3]{};
    for (uint32_t binding = 0; binding < 3; ++binding) {
        bindings[binding].binding = binding;
        bindings[binding].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[binding].descriptorCount = 1;
        bindings[binding].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.bindingCount = 3;
    layoutInfo.pBindings = bindings;
    VKE_VK_CHECK(
        vk::vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &m_clusterSetLayout));

    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * kMaxFramesInFlight};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = kMaxFramesInFlight;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    VKE_VK_CHECK(vk::vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_clusterPool));

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_clusterSetLayout);
    m_clusterSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_clusterPool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(
        vk::vkAllocateDescriptorSets(device, &allocateInfo, m_clusterSets.data()));

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorBufferInfo bufferInfos[3]{};
        bufferInfos[0].buffer = m_lightBuffers[i].buffer;
        bufferInfos[0].range = VK_WHOLE_SIZE;
        bufferInfos[1].buffer = m_clusterCountBuffers[i].buffer;
        bufferInfos[1].range = VK_WHOLE_SIZE;
        bufferInfos[2].buffer = m_clusterIndexBuffers[i].buffer;
        bufferInfos[2].range = VK_WHOLE_SIZE;

        VkWriteDescriptorSet writes[3]{};
        for (uint32_t binding = 0; binding < 3; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = m_clusterSets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[binding].pBufferInfo = &bufferInfos[binding];
        }
        vk::vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);
    }

    // 计算命令池与命令缓冲：绑定到计算队列族（与图形族相同时也可独立成池）。
    VkCommandPoolCreateInfo commandPoolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    commandPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    commandPoolInfo.queueFamilyIndex = m_context.ComputeFamily();
    VKE_VK_CHECK(
        vk::vkCreateCommandPool(device, &commandPoolInfo, nullptr, &m_computeCommandPool));

    m_computeCommandBuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkCommandBufferAllocateInfo commandBufferInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    commandBufferInfo.commandPool = m_computeCommandPool;
    commandBufferInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    commandBufferInfo.commandBufferCount = kMaxFramesInFlight;
    VKE_VK_CHECK(vk::vkAllocateCommandBuffers(device, &commandBufferInfo,
                                              m_computeCommandBuffers.data()));

    // compute → graphics 的信号量，让图形队列等待本帧簇分配结果。
    VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    m_computeFinished.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    for (VkSemaphore& semaphore : m_computeFinished) {
        VKE_VK_CHECK(vk::vkCreateSemaphore(device, &semaphoreInfo, nullptr, &semaphore));
    }

    VkPushConstantRange pushConstant{};
    pushConstant.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushConstant.size = sizeof(ClusterPushConstants);
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &m_clusterSetLayout;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushConstant;
    VKE_VK_CHECK(vk::vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr,
                                            &m_clusterPipelineLayout));

    return CreateClusterPipeline();
}

// 虚拟纹理 GPU 资源：物理图集 + 页表 + 每帧反馈缓冲 + 分页暂存。
// 源像素与页表尺寸在材质创建阶段确定；这里负责创建、初始化为「全部缺失」。
bool Renderer::CreateVirtualTextureResources() {
    VkDevice device = m_context.Device();
    m_vt.gpuReady = false;

    const uint32_t tilesX = std::max(1u, m_vt.valid ? m_vt.tilesX : 1u);
    const uint32_t tilesY = std::max(1u, m_vt.valid ? m_vt.tilesY : 1u);
    const uint32_t atlasWidth = m_vt.valid ? tilesX * kVirtualTileSize : 1u;
    const uint32_t atlasHeight = m_vt.valid ? tilesY * kVirtualTileSize : 1u;
    const uint32_t pageCount = tilesX * tilesY;
    m_vt.tilesX = tilesX;
    m_vt.tilesY = tilesY;
    m_vt.residentPages = 0;
    m_vt.pageTable.assign(pageCount, 0xFFFFFFFFu);

    if (!CreateImage(atlasWidth, atlasHeight, VK_FORMAT_R8G8B8A8_SRGB,
                     VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     VK_SAMPLE_COUNT_1_BIT, 1, m_vt.atlas.image, m_vt.atlas.memory)) {
        return false;
    }
    m_vt.atlas.mipLevels = 1;
    m_vt.atlas.view =
        CreateImageView(m_vt.atlas.image, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_ASPECT_COLOR_BIT);
    if (m_vt.atlas.view == VK_NULL_HANDLE) {
        return false;
    }

    if (!CreateImage(tilesX, tilesY, VK_FORMAT_R32_UINT,
                     VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     VK_SAMPLE_COUNT_1_BIT, 1, m_vt.pageTableImage, m_vt.pageTableMemory)) {
        return false;
    }
    m_vt.pageTableView =
        CreateImageView(m_vt.pageTableImage, VK_FORMAT_R32_UINT, VK_IMAGE_ASPECT_COLOR_BIT);
    if (m_vt.pageTableView == VK_NULL_HANDLE) {
        return false;
    }

    VkSamplerCreateInfo atlasInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    atlasInfo.magFilter = VK_FILTER_LINEAR;
    atlasInfo.minFilter = VK_FILTER_LINEAR;
    atlasInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    atlasInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    atlasInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    atlasInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    atlasInfo.maxLod = 0.0f;
    VKE_VK_CHECK(vk::vkCreateSampler(device, &atlasInfo, nullptr, &m_vt.atlasSampler));

    VkSamplerCreateInfo tableInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    tableInfo.magFilter = VK_FILTER_NEAREST;
    tableInfo.minFilter = VK_FILTER_NEAREST;
    tableInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    tableInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    tableInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    tableInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    tableInfo.maxLod = 0.0f;
    VKE_VK_CHECK(vk::vkCreateSampler(device, &tableInfo, nullptr, &m_vt.pageTableSampler));

    // 每帧槽一份反馈缓冲，片段着色器按页下标写 1。
    const VkDeviceSize feedbackSize = sizeof(uint32_t) * pageCount;
    m_vt.feedbackBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_vt.feedbackMapped.assign(kMaxFramesInFlight, nullptr);
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateBuffer(feedbackSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_vt.feedbackBuffers[i]) ||
            vk::vkMapMemory(device, m_vt.feedbackBuffers[i].memory, 0, feedbackSize, 0,
                            &m_vt.feedbackMapped[i]) != VK_SUCCESS) {
            return false;
        }
        std::memset(m_vt.feedbackMapped[i], 0, static_cast<size_t>(feedbackSize));
    }

    // 分页暂存：每帧最多上传 kVirtualMaxUploadsPerFrame 个页。
    const VkDeviceSize tileBytes =
        static_cast<VkDeviceSize>(kVirtualMaxUploadsPerFrame) * kVirtualTileSize *
        kVirtualTileSize * 4;
    if (!CreateBuffer(tileBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      m_vt.tileStaging) ||
        vk::vkMapMemory(device, m_vt.tileStaging.memory, 0, tileBytes, 0,
                        &m_vt.tileStagingMapped) != VK_SUCCESS) {
        return false;
    }

    const VkDeviceSize tableBytes = sizeof(uint32_t) * pageCount;
    if (!CreateBuffer(tableBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      m_vt.pageTableStaging) ||
        vk::vkMapMemory(device, m_vt.pageTableStaging.memory, 0, tableBytes, 0,
                        &m_vt.pageTableStagingMapped) != VK_SUCCESS) {
        return false;
    }
    std::memset(m_vt.pageTableStagingMapped, 0xFF, static_cast<size_t>(tableBytes));

    // 初始布局：图集只读；页表先填充「缺失」再转为只读。
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    if (!BeginSingleTimeCommands(commandBuffer)) {
        return false;
    }
    gpu::ImageBarrier(commandBuffer, m_vt.atlas.image, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0,
                      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    gpu::ImageBarrier(commandBuffer, m_vt.pageTableImage, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                      VK_PIPELINE_STAGE_TRANSFER_BIT);

    VkBufferImageCopy tableRegion{};
    tableRegion.bufferRowLength = tilesX;
    tableRegion.bufferImageHeight = tilesY;
    tableRegion.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    tableRegion.imageSubresource.layerCount = 1;
    tableRegion.imageExtent = {tilesX, tilesY, 1};
    vk::vkCmdCopyBufferToImage(commandBuffer, m_vt.pageTableStaging.buffer,
                               m_vt.pageTableImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                               &tableRegion);

    gpu::ImageBarrier(commandBuffer, m_vt.pageTableImage, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    if (!EndSingleTimeCommands(commandBuffer)) {
        return false;
    }

    m_vt.gpuReady = true;
    m_vt.dirty = false;
    if (m_vt.valid) {
        VKE_LOG("虚拟纹理就绪: 材质 %u, 源 %ux%u, 页 %ux%u（%u 页）", m_vt.materialIndex,
                m_vt.sourceWidth, m_vt.sourceHeight, tilesX, tilesY, pageCount);
    }
    return true;
}

void Renderer::DestroyVirtualTextureResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    m_vt.gpuReady = false;
    gpu::DestroyGpuTexture(device, m_vt.atlas);
    gpu::DestroyGpuImage(device, m_vt.pageTableView, m_vt.pageTableImage, m_vt.pageTableMemory);

    if (m_vt.atlasSampler != VK_NULL_HANDLE) {
        vk::vkDestroySampler(device, m_vt.atlasSampler, nullptr);
        m_vt.atlasSampler = VK_NULL_HANDLE;
    }
    if (m_vt.pageTableSampler != VK_NULL_HANDLE) {
        vk::vkDestroySampler(device, m_vt.pageTableSampler, nullptr);
        m_vt.pageTableSampler = VK_NULL_HANDLE;
    }

    for (size_t i = 0; i < m_vt.feedbackBuffers.size(); ++i) {
        if (i < m_vt.feedbackMapped.size() && m_vt.feedbackMapped[i] != nullptr) {
            vk::vkUnmapMemory(device, m_vt.feedbackBuffers[i].memory);
        }
        gpu::DestroyGpuBuffer(device, m_vt.feedbackBuffers[i]);
    }
    m_vt.feedbackBuffers.clear();
    m_vt.feedbackMapped.clear();

    if (m_vt.tileStagingMapped != nullptr) {
        vk::vkUnmapMemory(device, m_vt.tileStaging.memory);
        m_vt.tileStagingMapped = nullptr;
    }
    gpu::DestroyGpuBuffer(device, m_vt.tileStaging);

    if (m_vt.pageTableStagingMapped != nullptr) {
        vk::vkUnmapMemory(device, m_vt.pageTableStaging.memory);
        m_vt.pageTableStagingMapped = nullptr;
    }
    gpu::DestroyGpuBuffer(device, m_vt.pageTableStaging);
}

bool Renderer::RebuildVirtualTextureResources() {
    if (m_context.Device() == VK_NULL_HANDLE) {
        return false;
    }
    vk::vkDeviceWaitIdle(m_context.Device());
    DestroyVirtualTextureResources();
    if (!CreateVirtualTextureResources()) {
        VKE_LOG("虚拟纹理重建失败，回退普通贴图采样");
        // 仍创建 1x1 占位资源，保证描述符 12/13/14 始终有效。
        m_vt.valid = false;
        DestroyVirtualTextureResources();
        if (!CreateVirtualTextureResources()) {
            return false;
        }
    }
    UpdateVirtualTextureDescriptors();
    return true;
}

// 把虚拟纹理（或占位资源）写入主场景 / 平面反射描述符的 12、13、14 绑定。
void Renderer::UpdateVirtualTextureDescriptors() {
    if (!m_vt.gpuReady || m_context.Device() == VK_NULL_HANDLE) {
        return;
    }
    auto writeSet = [this](VkDescriptorSet set, uint32_t frameIndex) {
        if (set == VK_NULL_HANDLE || frameIndex >= m_vt.feedbackBuffers.size()) {
            return;
        }
        VkDescriptorImageInfo atlasInfo{};
        atlasInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        atlasInfo.imageView = m_vt.atlas.view;
        atlasInfo.sampler = m_vt.atlasSampler;

        VkDescriptorImageInfo tableInfo{};
        tableInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        tableInfo.imageView = m_vt.pageTableView;
        tableInfo.sampler = m_vt.pageTableSampler;

        VkDescriptorBufferInfo feedbackInfo{};
        feedbackInfo.buffer = m_vt.feedbackBuffers[frameIndex].buffer;
        feedbackInfo.range = VK_WHOLE_SIZE;

        VkWriteDescriptorSet writes[3]{};
        writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet = set;
        writes[0].dstBinding = 12;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[0].pImageInfo = &atlasInfo;
        writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[1].dstSet = set;
        writes[1].dstBinding = 13;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[1].pImageInfo = &tableInfo;
        writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[2].dstSet = set;
        writes[2].dstBinding = 14;
        writes[2].descriptorCount = 1;
        writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[2].pBufferInfo = &feedbackInfo;
        vk::vkUpdateDescriptorSets(m_context.Device(), 3, writes, 0, nullptr);
    };

    for (uint32_t i = 0; i < m_sceneSets.size(); ++i) {
        writeSet(m_sceneSets[i], i);
    }
    for (uint32_t i = 0; i < m_reflectionSceneSets.size(); ++i) {
        writeSet(m_reflectionSceneSets[i], i);
    }
}

// GPU-driven 剔除：实例输入 / 每组合批计数 / 间接绘制命令 + compute 描述符与管线。
// 剔除结果写入 m_instanceBuffers 的后半段，与 CPU 透明实例共用顶点着色器绑定点。
bool Renderer::CreateGpuDrivenResources() {
    VkDevice device = m_context.Device();
    const VkDeviceSize inputSize = sizeof(GpuCullInstance) * kMaxInstances;
    const VkDeviceSize counterSize = sizeof(uint32_t) * kMaxGpuDrawGroups;
    const VkDeviceSize indirectSize =
        sizeof(VkDrawIndexedIndirectCommand) * kMaxGpuDrawGroups;

    m_gpuInstanceInputBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_gpuInstanceInputMapped.assign(kMaxFramesInFlight, nullptr);
    m_gpuGroupCountBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_gpuIndirectBuffers.assign(kMaxFramesInFlight, GpuBuffer{});
    m_gpuIndirectMapped.assign(kMaxFramesInFlight, nullptr);

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateBuffer(inputSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_gpuInstanceInputBuffers[i]) ||
            !CreateBuffer(counterSize,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_gpuGroupCountBuffers[i]) ||
            !CreateBuffer(indirectSize,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          m_gpuIndirectBuffers[i])) {
            return false;
        }
        if (vk::vkMapMemory(device, m_gpuInstanceInputBuffers[i].memory, 0, inputSize, 0,
                            &m_gpuInstanceInputMapped[i]) != VK_SUCCESS ||
            vk::vkMapMemory(device, m_gpuIndirectBuffers[i].memory, 0, indirectSize, 0,
                            &m_gpuIndirectMapped[i]) != VK_SUCCESS) {
            return false;
        }
        std::memset(m_gpuInstanceInputMapped[i], 0, static_cast<size_t>(inputSize));
        std::memset(m_gpuIndirectMapped[i], 0, static_cast<size_t>(indirectSize));
    }

    // 描述符：0 实例输入 / 1 压缩后的实例矩阵 / 2 组计数 / 3 间接命令。
    VkDescriptorSetLayoutBinding bindings[4]{};
    for (uint32_t binding = 0; binding < 4; ++binding) {
        bindings[binding].binding = binding;
        bindings[binding].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[binding].descriptorCount = 1;
        bindings[binding].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.bindingCount = 4;
    layoutInfo.pBindings = bindings;
    VKE_VK_CHECK(vk::vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &m_cullSetLayout));

    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4 * kMaxFramesInFlight};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = kMaxFramesInFlight;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    VKE_VK_CHECK(vk::vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_cullPool));

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_cullSetLayout);
    m_cullSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_cullPool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(device, &allocateInfo, m_cullSets.data()));

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorBufferInfo bufferInfos[4]{};
        bufferInfos[0].buffer = m_gpuInstanceInputBuffers[i].buffer;
        bufferInfos[0].range = VK_WHOLE_SIZE;
        bufferInfos[1].buffer = m_instanceBuffers[i].buffer;
        bufferInfos[1].range = VK_WHOLE_SIZE;
        bufferInfos[2].buffer = m_gpuGroupCountBuffers[i].buffer;
        bufferInfos[2].range = VK_WHOLE_SIZE;
        bufferInfos[3].buffer = m_gpuIndirectBuffers[i].buffer;
        bufferInfos[3].range = VK_WHOLE_SIZE;

        VkWriteDescriptorSet writes[4]{};
        for (uint32_t binding = 0; binding < 4; ++binding) {
            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = m_cullSets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[binding].pBufferInfo = &bufferInfos[binding];
        }
        vk::vkUpdateDescriptorSets(device, 4, writes, 0, nullptr);
    }

    VkPushConstantRange pushConstant{};
    pushConstant.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushConstant.size = sizeof(GpuCullPushConstants);
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &m_cullSetLayout;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushConstant;
    VKE_VK_CHECK(vk::vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr,
                                            &m_cullPipelineLayout));

    return CreateGpuCullPipeline();
}

void Renderer::DestroyGpuDrivenResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    if (m_cullPipeline != VK_NULL_HANDLE) {
        vk::vkDestroyPipeline(device, m_cullPipeline, nullptr);
        m_cullPipeline = VK_NULL_HANDLE;
    }
    if (m_cullPipelineLayout != VK_NULL_HANDLE) {
        vk::vkDestroyPipelineLayout(device, m_cullPipelineLayout, nullptr);
        m_cullPipelineLayout = VK_NULL_HANDLE;
    }
    if (m_cullPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_cullPool, nullptr);
        m_cullPool = VK_NULL_HANDLE;
        m_cullSets.clear();
    }
    if (m_cullSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_cullSetLayout, nullptr);
        m_cullSetLayout = VK_NULL_HANDLE;
    }
    for (size_t i = 0; i < m_gpuInstanceInputBuffers.size(); ++i) {
        if (i < m_gpuInstanceInputMapped.size() && m_gpuInstanceInputMapped[i] != nullptr) {
            vk::vkUnmapMemory(device, m_gpuInstanceInputBuffers[i].memory);
        }
        gpu::DestroyGpuBuffer(device, m_gpuInstanceInputBuffers[i]);
    }
    m_gpuInstanceInputBuffers.clear();
    m_gpuInstanceInputMapped.clear();

    for (size_t i = 0; i < m_gpuGroupCountBuffers.size(); ++i) {
        gpu::DestroyGpuBuffer(device, m_gpuGroupCountBuffers[i]);
    }
    m_gpuGroupCountBuffers.clear();

    for (size_t i = 0; i < m_gpuIndirectBuffers.size(); ++i) {
        if (i < m_gpuIndirectMapped.size() && m_gpuIndirectMapped[i] != nullptr) {
            vk::vkUnmapMemory(device, m_gpuIndirectBuffers[i].memory);
        }
        gpu::DestroyGpuBuffer(device, m_gpuIndirectBuffers[i]);
    }
    m_gpuIndirectBuffers.clear();
    m_gpuIndirectMapped.clear();
}

void Renderer::DestroyClusterComputeResources() {
    VkDevice device = m_context.Device();
    if (m_clusterPipeline != VK_NULL_HANDLE) {
        vk::vkDestroyPipeline(device, m_clusterPipeline, nullptr);
        m_clusterPipeline = VK_NULL_HANDLE;
    }
    if (m_clusterPipelineLayout != VK_NULL_HANDLE) {
        vk::vkDestroyPipelineLayout(device, m_clusterPipelineLayout, nullptr);
        m_clusterPipelineLayout = VK_NULL_HANDLE;
    }
    for (VkSemaphore semaphore : m_computeFinished) {
        if (semaphore != VK_NULL_HANDLE) {
            vk::vkDestroySemaphore(device, semaphore, nullptr);
        }
    }
    m_computeFinished.clear();
    if (m_computeCommandPool != VK_NULL_HANDLE) {
        vk::vkDestroyCommandPool(device, m_computeCommandPool, nullptr);
        m_computeCommandPool = VK_NULL_HANDLE;
    }
    m_computeCommandBuffers.clear();
    if (m_clusterPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_clusterPool, nullptr);
        m_clusterPool = VK_NULL_HANDLE;
    }
    m_clusterSets.clear();
    if (m_clusterSetLayout != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorSetLayout(device, m_clusterSetLayout, nullptr);
        m_clusterSetLayout = VK_NULL_HANDLE;
    }
}

} // namespace vke
