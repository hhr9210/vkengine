#pragma once

#include "renderer/frame/DrawBatch.h"
#include "renderer/frame/FrameContext.h"
#include "renderer/gpu/GpuTypes.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <vector>

#include <vulkan/vulkan.h>

namespace vke {

// 实验性光线追踪管线：同一套描述符布局下提供四种演示模式。
//   Beauty       —— 单次追踪 + 直接光照（原预览效果）
//   PathTracing  —— 多次弹射的漫反射路径追踪，跨帧渐进累积
//   Volume       —— 主射线求交后沿视线进行程序化体积雾/云积分
//   Whitted      —— 经典递归光线追踪：镜面反射 + 玻璃折射 + 硬阴影
class RayTracingPass {
public:
    enum Mode : int {
        kModeBeauty = 0,
        kModePathTracing = 1,
        kModeVolume = 2,
        kModeWhitted = 3,
        kModeCount = 4,
    };

    // 网格材质类别，写入 MeshTableEntry::padding 供 Whitted 模式选择分支。
    enum MaterialKind : uint32_t {
        kMaterialDiffuse = 0,
        kMaterialMirror = 1,
        kMaterialGlass = 2,
        kMaterialEmissive = 3,
    };

    // 与 raytracing.rchit 中的 MeshInfo 布局保持一致（std430: 8+8+4+4 = 24 字节）。
    struct MeshTableEntry {
        uint64_t vertexAddress = 0;
        uint64_t indexAddress = 0;
        uint32_t vertexStride = 0;
        // 材质类别（MaterialKind），供 Whitted 模式区分漫反射/镜面/玻璃/自发光。
        uint32_t padding = 0;
    };

    // 共 112 字节，低于 Vulkan 保证的 128 字节上限。
    struct PushConstants {
        glm::mat4 inverseViewProjection{1.0f};
        glm::vec4 cameraPosition{0.0f};
        glm::vec4 params{0.0f};  // x 时间, y near, z far
        glm::vec4 params2{0.0f}; // x 已累积样本数, y 最大弹射次数
    };

    bool Init(VkDevice device, VkPhysicalDevice physicalDevice,
              const VkPhysicalDeviceMemoryProperties& memoryProperties,
              const std::filesystem::path& shaderDir, VkPipelineCache pipelineCache);
    void Shutdown();

    bool Enabled() const { return m_enabled; }
    bool PipelineReady() const { return m_pipelines[kModeBeauty].pipeline != VK_NULL_HANDLE; }
    // 指定模式是否可用（着色器缺失时该模式回退到 Beauty）。
    bool ModeAvailable(int mode) const;

    // 按视口尺寸创建每帧一张的输出图像。
    bool CreateOutputs(VkExtent2D extent);
    void DestroyOutputs();
    VkImageView OutputView(uint32_t frameIndex) const;
    VkImage OutputImage(uint32_t frameIndex) const;
    bool HasOutputs() const { return !m_views.empty(); }

    // 更新 closest-hit 读取的网格设备地址表。
    void UpdateMeshTable(const std::vector<MeshTableEntry>& entries);

    // 录制一次 traceRays 并把图像切到可采样状态。
    // mode 超出范围或对应管线不可用时自动回退到 Beauty。
    void Record(VkCommandBuffer commandBuffer, uint32_t frameIndex,
                VkAccelerationStructureKHR tlas, VkExtent2D extent, int mode,
                const PushConstants& pushConstants);

private:
    // 一条完整管线的 SBT 资源。
    struct PipelineState {
        VkPipeline pipeline = VK_NULL_HANDLE;
        GpuBuffer sbtBuffer;
        uint64_t sbtAddress = 0;
        uint32_t raygenOffset = 0;
        uint32_t missOffset = 0;
        uint32_t hitOffset = 0;
        VkStridedDeviceAddressRegionKHR raygenRegion{};
        VkStridedDeviceAddressRegionKHR missRegion{};
        VkStridedDeviceAddressRegionKHR hitRegion{};
        VkStridedDeviceAddressRegionKHR callableRegion{};
    };

    bool CreateSampler();
    bool CreatePipeline(PipelineState& state, const char* rgenName, const char* rmissName,
                        const char* rchitName);
    bool CreateShaderBindingTable(PipelineState& state);
    void DestroyPipelineState(PipelineState& state);
    void DestroyDescriptorResources();

    VkDevice m_device = VK_NULL_HANDLE;
    // 与主渲染器共享的管线缓存（可能为空）。
    VkPipelineCache m_pipelineCache = VK_NULL_HANDLE;
    VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties m_memoryProperties{};
    std::filesystem::path m_shaderDir;

    VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_pool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_sets;
    VkPipelineLayout m_layout = VK_NULL_HANDLE;

    // 三种模式各一条管线与各自的 SBT。
    PipelineState m_pipelines[kModeCount];
    VkSampler m_sampler = VK_NULL_HANDLE;

    // SBT 布局参数（所有管线共用）。
    uint32_t m_handleSize = 0;
    uint32_t m_recordSize = 0;
    uint32_t m_baseAlignment = 64;

    // 网格设备地址表（host-visible 存储缓冲）。
    GpuBuffer m_meshTableBuffer;
    VkDeviceSize m_meshTableCapacity = 0;
    uint32_t m_meshTableCount = 0;

    // 每帧一张 RT 输出图像。
    std::vector<VkImage> m_images;
    std::vector<VkDeviceMemory> m_memories;
    std::vector<VkImageView> m_views;
    // 图像是否已至少完成一次布局转换（UNDEFINED → 可采样）。
    std::vector<bool> m_layoutReady;
    VkExtent2D m_extent{};

    bool m_enabled = false;
};

} // namespace vke
