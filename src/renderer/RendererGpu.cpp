#include "renderer/Renderer.h"

#include "core/Camera.h"

#include "core/Log.h"
#include "renderer/gpu/GpuImageUtils.h"

#include <glm/glm.hpp>

namespace vke {

bool Renderer::CreateImage(uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage,
                           VkSampleCountFlagBits samples, uint32_t mipLevels, VkImage& image,
                           VkDeviceMemory& memory, uint32_t arrayLayers, VkImageCreateFlags flags) {
    return gpu::CreateImage(m_context.Device(), m_memoryProperties, width, height, format, usage,
                            samples, mipLevels, image, memory, arrayLayers, flags);
}

VkImageView Renderer::CreateImageView(VkImage image, VkFormat format, VkImageAspectFlags aspect,
                                      VkImageViewType viewType, uint32_t baseLayer, uint32_t layerCount,
                                      uint32_t mipLevels) {
    return gpu::CreateImageView(m_context.Device(), image, format, aspect, viewType, baseLayer,
                                layerCount, mipLevels);
}

bool Renderer::CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties,
                            GpuBuffer& outBuffer, bool shareWithCompute) {
    // 计算队列跨族访问时使用并发共享，避免每帧做队列族所有权转移。
    const uint32_t families[2] = {m_context.GraphicsFamily(), m_context.ComputeFamily()};
    const bool concurrent = shareWithCompute &&
                            m_context.ComputeFamily() != UINT32_MAX &&
                            m_context.ComputeFamily() != m_context.GraphicsFamily();
    return gpu::CreateBuffer(m_context.Device(), m_memoryProperties, size, usage, properties, outBuffer,
                             concurrent ? families : nullptr, concurrent ? 2u : 0u);
}

bool Renderer::BeginSingleTimeCommands(VkCommandBuffer& outCommandBuffer) {
    return gpu::BeginSingleTimeCommands(m_context.Device(), m_commandPool, outCommandBuffer);
}

bool Renderer::EndSingleTimeCommands(VkCommandBuffer commandBuffer) {
    return gpu::EndSingleTimeCommands(m_context.Device(), m_context.GraphicsQueue(), m_commandPool,
                                      commandBuffer);
}

bool Renderer::UploadBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage, GpuBuffer& outBuffer) {
    return gpu::UploadBuffer(m_context.Device(), m_memoryProperties, m_commandPool,
                             m_context.GraphicsQueue(), data, size, usage, outBuffer);
}

VkBufferUsageFlags Renderer::MeshBufferUsage(VkBufferUsageFlags usage) const {
    // BLAS 通过设备地址引用顶点/索引缓冲，因此光追启用时需要附加该用途。
    if (m_context.Capabilities().rtExtensionsEnabled) {
        usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    return usage;
}

void Renderer::RebuildAccelerationStructures() {
    const bool rebuildBlas = m_blasDirty;
    m_asDirty = false;
    m_blasDirty = false;
    // 场景几何变化后，路径追踪的历史累积不再有效。
    m_ptSampleCount = 0;
    if (!m_accelerationStructure.Enabled()) {
        return;
    }

    if (rebuildBlas) {
        std::vector<AsMeshInput> meshes(m_meshes.size());
        for (size_t i = 0; i < m_meshes.size(); ++i) {
            const GpuMesh& mesh = m_meshes[i];
            AsMeshInput& input = meshes[i];
            input.vertexBuffer = mesh.vertexBuffer.buffer;
            input.indexBuffer = mesh.indexBuffer.buffer;
            input.vertexCount = mesh.vertexCount;
            input.indexCount = mesh.indexCount;
            input.vertexStride = sizeof(GpuVertex);
        }
        if (!m_accelerationStructure.BuildBlases(meshes)) {
            VKE_ERROR("BLAS 重建失败，加速结构暂停使用");
            m_accelerationStructure.Shutdown();
            return;
        }
    }

    std::vector<AsInstanceInput> instances;
    instances.reserve(m_drawInstances.size());
    for (size_t i = 0; i < m_drawInstances.size(); ++i) {
        if (m_drawInstances[i].meshIndex >= m_meshes.size()) {
            continue;
        }
        AsInstanceInput input;
        input.transform = WorldTransform(i);
        input.meshIndex = m_drawInstances[i].meshIndex;
        instances.push_back(input);
    }
    m_accelerationStructure.BuildTlas(instances);

    // 光追着色器按 meshIndex 读取顶点/索引缓冲，这里同步设备地址表。
    if (m_rayTracingPass.Enabled()) {
        // 按材质属性归类，供 Whitted 模式选择漫反射/镜面/玻璃/自发光分支。
        auto materialKind = [&](size_t meshIndex) -> uint32_t {
            for (const SceneObjectDesc& instance : m_drawInstances) {
                if (instance.meshIndex != meshIndex || instance.materialIndex >= m_materials.size()) {
                    continue;
                }
                const GpuMaterial& material = m_materials[instance.materialIndex];
                if (material.alphaMode == 2 || material.params.baseColorFactor.a < 0.9f) {
                    return RayTracingPass::kMaterialGlass;
                }
                if (glm::length(material.params.emissiveFactor) > 0.01f) {
                    return RayTracingPass::kMaterialEmissive;
                }
                if (material.params.metallic > 0.8f && material.params.roughness < 0.25f) {
                    return RayTracingPass::kMaterialMirror;
                }
                return RayTracingPass::kMaterialDiffuse;
            }
            return RayTracingPass::kMaterialDiffuse;
        };

        std::vector<RayTracingPass::MeshTableEntry> meshTable(m_meshes.size());
        for (size_t i = 0; i < m_meshes.size(); ++i) {
            const GpuMesh& mesh = m_meshes[i];
            meshTable[i].vertexAddress =
                gpu::BufferDeviceAddress(m_context.Device(), mesh.vertexBuffer.buffer);
            meshTable[i].indexAddress =
                gpu::BufferDeviceAddress(m_context.Device(), mesh.indexBuffer.buffer);
            meshTable[i].vertexStride = static_cast<uint32_t>(sizeof(GpuVertex));
            meshTable[i].padding = materialKind(i);
        }
        m_rayTracingPass.UpdateMeshTable(meshTable);
    }
}

bool Renderer::CreateCommandPool() {
    VkCommandPoolCreateInfo createInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    createInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    createInfo.queueFamilyIndex = m_context.GraphicsFamily();
    VKE_VK_CHECK(vk::vkCreateCommandPool(m_context.Device(), &createInfo, nullptr, &m_commandPool));
    return true;
}

bool Renderer::CreateCommandBuffers() {
    m_commandBuffers.resize(kMaxFramesInFlight, VK_NULL_HANDLE);
    VkCommandBufferAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocateInfo.commandPool = m_commandPool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = kMaxFramesInFlight;
    VKE_VK_CHECK(vk::vkAllocateCommandBuffers(m_context.Device(), &allocateInfo, m_commandBuffers.data()));
    return true;
}

bool Renderer::CreateSyncObjects() {
    VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    m_imageAvailable.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_inFlightFences.assign(kMaxFramesInFlight, VK_NULL_HANDLE);
    m_renderFinished.assign(m_swapchain.ImageCount(), VK_NULL_HANDLE);

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        VKE_VK_CHECK(vk::vkCreateSemaphore(m_context.Device(), &semaphoreInfo, nullptr, &m_imageAvailable[i]));
        VKE_VK_CHECK(vk::vkCreateFence(m_context.Device(), &fenceInfo, nullptr, &m_inFlightFences[i]));
    }
    for (VkSemaphore& semaphore : m_renderFinished) {
        VKE_VK_CHECK(vk::vkCreateSemaphore(m_context.Device(), &semaphoreInfo, nullptr, &semaphore));
    }
    return true;
}

bool Renderer::CreateQueryPool() {
    VkQueryPoolCreateInfo createInfo{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    createInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    createInfo.queryCount = kMaxFramesInFlight * kTimestampCount;
    VKE_VK_CHECK(vk::vkCreateQueryPool(m_context.Device(), &createInfo, nullptr, &m_queryPool));
    return true;
}

void Renderer::DestroySyncObjects() {
    VkDevice device = m_context.Device();
    if (device == VK_NULL_HANDLE) {
        return;
    }
    for (VkSemaphore semaphore : m_imageAvailable) {
        if (semaphore != VK_NULL_HANDLE) {
            vk::vkDestroySemaphore(device, semaphore, nullptr);
        }
    }
    for (VkSemaphore semaphore : m_renderFinished) {
        if (semaphore != VK_NULL_HANDLE) {
            vk::vkDestroySemaphore(device, semaphore, nullptr);
        }
    }
    for (VkFence fence : m_inFlightFences) {
        if (fence != VK_NULL_HANDLE) {
            vk::vkDestroyFence(device, fence, nullptr);
        }
    }
    m_imageAvailable.clear();
    m_renderFinished.clear();
    m_inFlightFences.clear();
}

} // namespace vke
