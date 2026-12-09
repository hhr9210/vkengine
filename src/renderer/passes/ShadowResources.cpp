#include "renderer/Renderer.h"

#include "renderer/gpu/GpuImageUtils.h"

namespace vke {
namespace {

constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;

} // namespace

// 阴影渲染目标与实例缓冲的生命周期实现。
// 数据本身由 ShadowPass::Resources 持有，这里只负责创建与销毁。

bool Renderer::CreateShadowResources() {
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (!CreateImage(kShadowSize, kShadowSize, kDepthFormat,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, image, memory, kCascadeCount)) {
            return false;
        }
        VkImageView arrayView = CreateImageView(image, kDepthFormat, VK_IMAGE_ASPECT_DEPTH_BIT,
                                                VK_IMAGE_VIEW_TYPE_2D_ARRAY, 0, kCascadeCount);
        if (arrayView == VK_NULL_HANDLE) {
            return false;
        }

        for (uint32_t cascade = 0; cascade < kCascadeCount; ++cascade) {
            VkImageView layerView = CreateImageView(image, kDepthFormat, VK_IMAGE_ASPECT_DEPTH_BIT,
                                                    VK_IMAGE_VIEW_TYPE_2D, cascade, 1);
            if (layerView == VK_NULL_HANDLE) {
                return false;
            }

            VkFramebuffer framebuffer = VK_NULL_HANDLE;
            VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            createInfo.renderPass = m_shadowRenderPass;
            createInfo.attachmentCount = 1;
            createInfo.pAttachments = &layerView;
            createInfo.width = kShadowSize;
            createInfo.height = kShadowSize;
            createInfo.layers = 1;
            VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr, &framebuffer));

            m_shadowPass.res.shadowLayerViews.push_back(layerView);
            m_shadowPass.res.shadowFramebuffers.push_back(framebuffer);
        }

        m_shadowPass.res.shadowImages.push_back(image);
        m_shadowPass.res.shadowMemories.push_back(memory);
        m_shadowPass.res.shadowArrayViews.push_back(arrayView);
    }

    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.magFilter = VK_FILTER_NEAREST;
    samplerInfo.minFilter = VK_FILTER_NEAREST;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.compareEnable = VK_FALSE;
    samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    VKE_VK_CHECK(vk::vkCreateSampler(m_context.Device(), &samplerInfo, nullptr, &m_shadowPass.res.shadowSampler));

    // 聚光/点光阴影图：每帧一张 D32 数组（16 层），逐层创建帧缓冲。
    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (!CreateImage(kLightShadowSize, kLightShadowSize, kDepthFormat,
                         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_SAMPLE_COUNT_1_BIT, 1, image, memory, kMaxLightShadowLayers)) {
            return false;
        }
        VkImageView arrayView = CreateImageView(image, kDepthFormat, VK_IMAGE_ASPECT_DEPTH_BIT,
                                                VK_IMAGE_VIEW_TYPE_2D_ARRAY, 0, kMaxLightShadowLayers);
        if (arrayView == VK_NULL_HANDLE) {
            return false;
        }

        for (uint32_t layer = 0; layer < kMaxLightShadowLayers; ++layer) {
            VkImageView layerView = CreateImageView(image, kDepthFormat, VK_IMAGE_ASPECT_DEPTH_BIT,
                                                    VK_IMAGE_VIEW_TYPE_2D, layer, 1);
            if (layerView == VK_NULL_HANDLE) {
                return false;
            }

            VkFramebuffer framebuffer = VK_NULL_HANDLE;
            VkFramebufferCreateInfo createInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            createInfo.renderPass = m_shadowRenderPass;
            createInfo.attachmentCount = 1;
            createInfo.pAttachments = &layerView;
            createInfo.width = kLightShadowSize;
            createInfo.height = kLightShadowSize;
            createInfo.layers = 1;
            VKE_VK_CHECK(vk::vkCreateFramebuffer(m_context.Device(), &createInfo, nullptr, &framebuffer));

            m_shadowPass.res.lightShadowLayerViews.push_back(layerView);
            m_shadowPass.res.lightShadowFramebuffers.push_back(framebuffer);
        }

        m_shadowPass.res.lightShadowImages.push_back(image);
        m_shadowPass.res.lightShadowMemories.push_back(memory);
        m_shadowPass.res.lightShadowArrayViews.push_back(arrayView);
    }

    VkSamplerCreateInfo lightSamplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    lightSamplerInfo.magFilter = VK_FILTER_NEAREST;
    lightSamplerInfo.minFilter = VK_FILTER_NEAREST;
    lightSamplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    lightSamplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    lightSamplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    lightSamplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    lightSamplerInfo.compareEnable = VK_FALSE;
    lightSamplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    VKE_VK_CHECK(
        vk::vkCreateSampler(m_context.Device(), &lightSamplerInfo, nullptr, &m_shadowPass.res.lightShadowSampler));
    return true;
}

bool Renderer::CreateShadowInstanceDescriptors() {
    if (m_shadowInstancePool != VK_NULL_HANDLE) {
        vk::vkDestroyDescriptorPool(m_context.Device(), m_shadowInstancePool, nullptr);
        m_shadowInstancePool = VK_NULL_HANDLE;
    }
    {
        VkDescriptorPoolSize poolSize{};
        poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        poolSize.descriptorCount = kMaxFramesInFlight;

        VkDescriptorPoolCreateInfo createInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        createInfo.maxSets = kMaxFramesInFlight;
        createInfo.poolSizeCount = 1;
        createInfo.pPoolSizes = &poolSize;
        VKE_VK_CHECK(vk::vkCreateDescriptorPool(m_context.Device(), &createInfo, nullptr,
                                                &m_shadowInstancePool));
    }

    std::vector<VkDescriptorSetLayout> layouts(kMaxFramesInFlight, m_shadowInstanceSetLayout);
    m_shadowInstanceSets.assign(kMaxFramesInFlight, VK_NULL_HANDLE);

    VkDescriptorSetAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocateInfo.descriptorPool = m_shadowInstancePool;
    allocateInfo.descriptorSetCount = kMaxFramesInFlight;
    allocateInfo.pSetLayouts = layouts.data();
    VKE_VK_CHECK(vk::vkAllocateDescriptorSets(m_context.Device(), &allocateInfo,
                                              m_shadowInstanceSets.data()));

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VkDescriptorBufferInfo bufferInfo{};
        bufferInfo.buffer = m_shadowPass.res.shadowInstanceBuffers[i].buffer;
        bufferInfo.offset = 0;
        bufferInfo.range = VK_WHOLE_SIZE;

        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = m_shadowInstanceSets[i];
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfo;
        vk::vkUpdateDescriptorSets(m_context.Device(), 1, &write, 0, nullptr);
    }
    return true;
}

void Renderer::DestroyShadowResources() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (VkFramebuffer framebuffer : m_shadowPass.res.shadowFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_shadowPass.res.shadowFramebuffers.clear();

    for (VkImageView& view : m_shadowPass.res.shadowLayerViews) {
        gpu::DestroyGpuImageView(device, view);
    }
    for (VkImageView& view : m_shadowPass.res.shadowArrayViews) {
        gpu::DestroyGpuImageView(device, view);
    }
    for (VkImage& image : m_shadowPass.res.shadowImages) {
        if (image != VK_NULL_HANDLE) {
            vk::vkDestroyImage(device, image, nullptr);
            image = VK_NULL_HANDLE;
        }
    }
    for (VkDeviceMemory& memory : m_shadowPass.res.shadowMemories) {
        if (memory != VK_NULL_HANDLE) {
            vk::vkFreeMemory(device, memory, nullptr);
            memory = VK_NULL_HANDLE;
        }
    }
    m_shadowPass.res.shadowImages.clear();
    m_shadowPass.res.shadowMemories.clear();
    m_shadowPass.res.shadowLayerViews.clear();
    m_shadowPass.res.shadowArrayViews.clear();

    if (m_shadowPass.res.shadowSampler != VK_NULL_HANDLE) {
        vk::vkDestroySampler(device, m_shadowPass.res.shadowSampler, nullptr);
        m_shadowPass.res.shadowSampler = VK_NULL_HANDLE;
    }

    // 聚光/点光阴影资源。
    for (VkFramebuffer framebuffer : m_shadowPass.res.lightShadowFramebuffers) {
        if (framebuffer != VK_NULL_HANDLE) {
            vk::vkDestroyFramebuffer(device, framebuffer, nullptr);
        }
    }
    m_shadowPass.res.lightShadowFramebuffers.clear();

    for (VkImageView& view : m_shadowPass.res.lightShadowLayerViews) {
        gpu::DestroyGpuImageView(device, view);
    }
    for (VkImageView& view : m_shadowPass.res.lightShadowArrayViews) {
        gpu::DestroyGpuImageView(device, view);
    }
    for (VkImage& image : m_shadowPass.res.lightShadowImages) {
        if (image != VK_NULL_HANDLE) {
            vk::vkDestroyImage(device, image, nullptr);
            image = VK_NULL_HANDLE;
        }
    }
    for (VkDeviceMemory& memory : m_shadowPass.res.lightShadowMemories) {
        if (memory != VK_NULL_HANDLE) {
            vk::vkFreeMemory(device, memory, nullptr);
            memory = VK_NULL_HANDLE;
        }
    }
    m_shadowPass.res.lightShadowLayerViews.clear();
    m_shadowPass.res.lightShadowArrayViews.clear();
    m_shadowPass.res.lightShadowImages.clear();
    m_shadowPass.res.lightShadowMemories.clear();

    if (m_shadowPass.res.lightShadowSampler != VK_NULL_HANDLE) {
        vk::vkDestroySampler(device, m_shadowPass.res.lightShadowSampler, nullptr);
        m_shadowPass.res.lightShadowSampler = VK_NULL_HANDLE;
    }
}

} // namespace vke
