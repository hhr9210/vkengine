#pragma once

#include "renderer/gpu/GpuTypes.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

#include <vulkan/vulkan.h>

namespace vke {

// 单个网格的 BLAS 构建输入（顶点/索引缓冲已上传到 GPU，且带设备地址用途）。
struct AsMeshInput {
    VkBuffer vertexBuffer = VK_NULL_HANDLE;
    VkBuffer indexBuffer = VK_NULL_HANDLE;
    uint32_t vertexCount = 0;
    uint32_t indexCount = 0;
    VkDeviceSize vertexStride = 0;
};

// TLAS 实例输入：世界矩阵与对应的 BLAS 索引（meshIndex）。
struct AsInstanceInput {
    glm::mat4 transform{1.0f};
    uint32_t meshIndex = 0;
};

// 实验性 BLAS/TLAS 加速结构管理。
// 本阶段只负责构建与持有加速结构，不接入着色器；失败时引擎保持纯光栅渲染。
class AccelerationStructure {
public:
    bool Init(VkDevice device, VkPhysicalDevice physicalDevice,
              const VkPhysicalDeviceMemoryProperties& memoryProperties, VkCommandPool commandPool,
              VkQueue queue);
    void Shutdown();

    bool Enabled() const { return m_enabled; }
    uint32_t BlasCount() const { return static_cast<uint32_t>(m_blases.size()); }
    uint32_t TlasInstanceCount() const { return m_tlasInstanceCount; }
    VkAccelerationStructureKHR Tlas() const { return m_tlas.as; }

    // 按网格顺序重建全部 BLAS，旧结构会被替换。
    bool BuildBlases(const std::vector<AsMeshInput>& meshes);
    // 按实例列表重建 TLAS；实例为空时销毁 TLAS。
    bool BuildTlas(const std::vector<AsInstanceInput>& instances);

    void DestroyBlases();
    void DestroyTlas();

private:
    struct TlasResource {
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        GpuBuffer buffer;
        GpuBuffer instanceBuffer;
        uint64_t address = 0;
        uint32_t instanceCount = 0;
    };

    // 创建 AS 存储缓冲与加速结构句柄；outAddress 为设备地址（后续 TLAS / 着色器使用）。
    bool CreateAccelerationStructure(VkDeviceSize size, VkAccelerationStructureTypeKHR type,
                                     GpuBuffer& buffer, VkAccelerationStructureKHR& outAs,
                                     uint64_t& outAddress);
    void DestroyAccelerationStructureResource(GpuBuffer& buffer, VkAccelerationStructureKHR& as);
    bool CreateScratchBuffer(VkDeviceSize size, GpuBuffer& outBuffer) const;

    VkDevice m_device = VK_NULL_HANDLE;
    VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties m_memoryProperties{};
    VkCommandPool m_commandPool = VK_NULL_HANDLE;
    VkQueue m_queue = VK_NULL_HANDLE;
    uint32_t m_scratchAlignment = 256;
    bool m_enabled = false;

    struct BlasResource {
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        GpuBuffer buffer;
        uint64_t address = 0;
    };

    std::vector<BlasResource> m_blases;
    TlasResource m_tlas;
    uint32_t m_tlasInstanceCount = 0;
};

} // namespace vke
