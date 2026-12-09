#include "renderer/passes/DeferredPass.h"

#include "core/Log.h"
#include "renderer/Renderer.h"

#include "core/Camera.h"
#include "renderer/gpu/GpuImageUtils.h"

namespace vke {

void DeferredPass::RecordLighting(Renderer& renderer, const FrameContext& context) {
    const VkCommandBuffer commandBuffer = context.commandBuffer;
    const uint32_t frameIndex = context.frameIndex;
    if (frameIndex >= res.lightFramebuffers.size()) {
        return;
    }

    const VkExtent2D extent = renderer.m_viewportExtent;

    VkClearValue clear{};
    clear.color.float32[0] = 0.0f;
    clear.color.float32[1] = 0.0f;
    clear.color.float32[2] = 0.0f;
    clear.color.float32[3] = 1.0f;

    VkViewport viewport{};
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{};
    scissor.extent = extent;

    VkRenderPassBeginInfo renderPassInfo{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    renderPassInfo.renderPass = renderer.m_deferredLightRenderPass;
    renderPassInfo.framebuffer = res.lightFramebuffers[frameIndex];
    renderPassInfo.renderArea.extent = extent;
    renderPassInfo.clearValueCount = 1;
    renderPassInfo.pClearValues = &clear;

    vk::vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
    vk::vkCmdSetViewport(commandBuffer, 0, 1, &viewport);
    vk::vkCmdSetScissor(commandBuffer, 0, 1, &scissor);
    vk::vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          renderer.m_deferredLightPipeline);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_deferredPipelineLayout, 0, 1,
                                &renderer.m_sceneSets[frameIndex], 0, nullptr);
    vk::vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                renderer.m_deferredPipelineLayout, 1, 1,
                                &renderer.m_gbufferSets[frameIndex], 0, nullptr);
    vk::vkCmdDraw(commandBuffer, 3, 1, 0, 0);
    vk::vkCmdEndRenderPass(commandBuffer);

    // 全屏三角形包含天空，统计上与一次绘制相当。
    ++renderer.m_drawCallCount;
    renderer.m_triangleCount += 1;
}

bool Renderer::CreateDeferredResources() {
    const VkExtent2D extent = m_viewportExtent;
    auto& res = m_deferredPass.res;

    res.albedoImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.albedoMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.albedoViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.normalImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.normalMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.normalViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.emissiveImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.emissiveMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.emissiveViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.materialAImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.materialAMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.materialAViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.materialBImages.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.materialBMemories.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.materialBViews.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.gbufferFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.lightFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    res.overlayFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_decalFramebuffers.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    const VkImageUsageFlags colorUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (!CreateImage(extent.width, extent.height, DeferredPass::kAlbedoFormat, colorUsage,
                         VK_SAMPLE_COUNT_1_BIT, 1, res.albedoImages[i], res.albedoMemories[i])) {
            return false;
        }
        res.albedoViews[i] = CreateImageView(res.albedoImages[i], DeferredPass::kAlbedoFormat,
                                             VK_IMAGE_ASPECT_COLOR_BIT);
        if (!CreateImage(extent.width, extent.height, DeferredPass::kNormalFormat, colorUsage,
                         VK_SAMPLE_COUNT_1_BIT, 1, res.normalImages[i], res.normalMemories[i])) {
            return false;
        }
        res.normalViews[i] = CreateImageView(res.normalImages[i], DeferredPass::kNormalFormat,
                                             VK_IMAGE_ASPECT_COLOR_BIT);
        if (!CreateImage(extent.width, extent.height, DeferredPass::kEmissiveFormat, colorUsage,
                         VK_SAMPLE_COUNT_1_BIT, 1, res.emissiveImages[i], res.emissiveMemories[i])) {
            return false;
        }
        res.emissiveViews[i] = CreateImageView(res.emissiveImages[i], DeferredPass::kEmissiveFormat,
                                               VK_IMAGE_ASPECT_COLOR_BIT);
        if (!CreateImage(extent.width, extent.height, DeferredPass::kMaterialAFormat, colorUsage,
                         VK_SAMPLE_COUNT_1_BIT, 1, res.materialAImages[i],
                         res.materialAMemories[i])) {
            return false;
        }
        res.materialAViews[i] = CreateImageView(res.materialAImages[i],
                                                DeferredPass::kMaterialAFormat,
                                                VK_IMAGE_ASPECT_COLOR_BIT);
        if (!CreateImage(extent.width, extent.height, DeferredPass::kMaterialBFormat, colorUsage,
                         VK_SAMPLE_COUNT_1_BIT, 1, res.materialBImages[i],
                         res.materialBMemories[i])) {
            return false;
        }
        res.materialBViews[i] = CreateImageView(res.materialBImages[i],
                                                DeferredPass::kMaterialBFormat,
                                                VK_IMAGE_ASPECT_COLOR_BIT);
        if (res.albedoViews[i] == VK_NULL_HANDLE || res.normalViews[i] == VK_NULL_HANDLE ||
            res.emissiveViews[i] == VK_NULL_HANDLE || res.materialAViews[i] == VK_NULL_HANDLE ||
            res.materialBViews[i] == VK_NULL_HANDLE) {
            return false;
        }

        // G-Buffer 通道：5 张颜色附件 + 共享的场景深度。
        VkImageView gbufferAttachments[6] = {
            res.albedoViews[i],   res.normalViews[i],   res.emissiveViews[i],
            res.materialAViews[i], res.materialBViews[i], m_scenePass.res.depthViews[i]};
        VkFramebufferCreateInfo gbufferInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        gbufferInfo.renderPass = m_gbufferRenderPass;
        gbufferInfo.attachmentCount = 6;
        gbufferInfo.pAttachments = gbufferAttachments;
        gbufferInfo.width = extent.width;
        gbufferInfo.height = extent.height;
        gbufferInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &gbufferInfo, nullptr,
                                             &res.gbufferFramebuffers[i]));

        // 贴花通道：复用 5 张 G-Buffer 颜色附件，不带深度附件。
        VkImageView decalAttachments[5] = {res.albedoViews[i], res.normalViews[i],
                                           res.emissiveViews[i], res.materialAViews[i],
                                           res.materialBViews[i]};
        VkFramebufferCreateInfo decalInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        decalInfo.renderPass = m_decalRenderPass;
        decalInfo.attachmentCount = 5;
        decalInfo.pAttachments = decalAttachments;
        decalInfo.width = extent.width;
        decalInfo.height = extent.height;
        decalInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &decalInfo, nullptr,
                                             &m_decalFramebuffers[i]));

        // 光照通道：写入场景 HDR 解决纹理。
        VkImageView lightAttachment = m_scenePass.res.hdrResolveViews[i];
        VkFramebufferCreateInfo lightInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        lightInfo.renderPass = m_deferredLightRenderPass;
        lightInfo.attachmentCount = 1;
        lightInfo.pAttachments = &lightAttachment;
        lightInfo.width = extent.width;
        lightInfo.height = extent.height;
        lightInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &lightInfo, nullptr,
                                             &res.lightFramebuffers[i]));

        // 透明叠加通道：HDR 解决纹理 + 深度。
        VkImageView overlayAttachments[2] = {m_scenePass.res.hdrResolveViews[i],
                                             m_scenePass.res.depthViews[i]};
        VkFramebufferCreateInfo overlayInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        overlayInfo.renderPass = m_deferredOverlayRenderPass;
        overlayInfo.attachmentCount = 2;
        overlayInfo.pAttachments = overlayAttachments;
        overlayInfo.width = extent.width;
        overlayInfo.height = extent.height;
        overlayInfo.layers = 1;
        VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &overlayInfo, nullptr,
                                             &res.overlayFramebuffers[i]));
    }

    if (!CreateDeferredDescriptors()) {
        return false;
    }
    return CreateDecalDescriptors();
}

// 延迟贴花深度描述符：每帧绑定对应的场景深度视图，视口尺寸变化时随延迟资源一起重建。
bool Renderer::CreateDecalDescriptors() {
    if (m_decalSetLayout == VK_NULL_HANDLE) {
        return true;
    }
    VkDevice device = m_context.Device();
    if (m_decalPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_decalPool, nullptr);
        m_decalPool = VK_NULL_HANDLE;
    }

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSize.descriptorCount = kMaxFramesInFlight;
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = kMaxFramesInFlight;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    VKE_VK_CHECK(vk::vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_decalPool));

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_decalSetLayout);
    m_decalSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_decalPool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(device, &allocateInfo, m_decalSets.data()));

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorImageInfo depthInfo{};
        depthInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        depthInfo.imageView = m_scenePass.res.depthViews[i];
        depthInfo.sampler = m_postSampler;

        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = m_decalSets[i];
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &depthInfo;
        vk::vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }
    return true;
}

void Renderer::DestroyDeferredResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    auto& res = m_deferredPass.res;

    for (VkFramebuffer framebuffer : res.overlayFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    for (VkFramebuffer framebuffer : res.lightFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    for (VkFramebuffer framebuffer : res.gbufferFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    for (VkFramebuffer framebuffer : m_decalFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_decalFramebuffers.clear();
    m_decalSets.clear();
    if (m_decalPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_decalPool, nullptr);
        m_decalPool = VK_NULL_HANDLE;
    }

    auto destroyColorTarget = [device](std::vector<VkImageView>& views,
                                       std::vector<VkImage>& images,
                                       std::vector<VkDeviceMemory>& memories) {
        for (size_t i = 0; i < views.size(); ++i) {
            gpu::DestroyGpuImage(device, views[i], images[i], memories[i]);
        }
        views.clear();
        images.clear();
        memories.clear();
    };
    destroyColorTarget(res.albedoViews, res.albedoImages, res.albedoMemories);
    destroyColorTarget(res.normalViews, res.normalImages, res.normalMemories);
    destroyColorTarget(res.emissiveViews, res.emissiveImages, res.emissiveMemories);
    destroyColorTarget(res.materialAViews, res.materialAImages, res.materialAMemories);
    destroyColorTarget(res.materialBViews, res.materialBImages, res.materialBMemories);
    res.gbufferFramebuffers.clear();
    res.lightFramebuffers.clear();
    res.overlayFramebuffers.clear();

    if (m_gbufferPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(device, m_gbufferPool, nullptr);
        m_gbufferPool = VK_NULL_HANDLE;
    }
    m_gbufferSets.clear();
}

bool Renderer::CreateDeferredDescriptors() {
    if (m_gbufferPool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(m_context.Device(), m_gbufferPool, nullptr);
        m_gbufferPool = VK_NULL_HANDLE;
    }

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSize.descriptorCount = kMaxFramesInFlight * 6;

    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = kMaxFramesInFlight;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    VKE_VK_CHECK(vk::vkCreateDescriptorPool(m_context.Device(), &poolInfo, nullptr, &m_gbufferPool));

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_gbufferSetLayout);
    m_gbufferSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_gbufferPool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(m_context.Device(), &allocateInfo, m_gbufferSets.data()));

    const auto& res = m_deferredPass.res;
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorImageInfo imageInfos[6]{};
        const VkImageView views[6] = {res.albedoViews[i],    res.normalViews[i],
                                      res.emissiveViews[i],  m_scenePass.res.depthViews[i],
                                      res.materialAViews[i], res.materialBViews[i]};
        VkWriteDescriptorSet writes[6]{};
        for (uint32_t binding = 0; binding < 6; ++binding) {
            imageInfos[binding].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            imageInfos[binding].imageView = views[binding];
            // 最近邻采样：G-Buffer 按像素中心读取，避免线性插值污染法线。
            imageInfos[binding].sampler = m_depthSampler;

            writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[binding].dstSet = m_gbufferSets[i];
            writes[binding].dstBinding = binding;
            writes[binding].descriptorCount = 1;
            writes[binding].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[binding].pImageInfo = &imageInfos[binding];
        }
        vk::vkUpdateDescriptorSets(m_context.Device(), 6, writes, 0, nullptr);
    }
    return true;
}

} // namespace vke
