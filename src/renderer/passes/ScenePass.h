#pragma once

#include "renderer/frame/DrawBatch.h"
#include "renderer/frame/FrameContext.h"
#include "renderer/gpu/GpuTypes.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace vke {

class Camera;
class Renderer;

// 场景主通道：天空盒 + 不透明/Alpha Mask + 透明混合。
// 负责相机视锥剔除、按网格+材质合批，并把可见实例矩阵写入实例缓冲。
// 同一套剔除 / 合批缓存也供延迟渲染的 G-Buffer 与透明叠加通道路复用。
class ScenePass {
public:
    // 场景主通道的 HDR / 深度附件与帧缓冲。
    struct Resources {
        std::vector<VkImage> hdrColorImages;
        std::vector<VkDeviceMemory> hdrColorMemories;
        std::vector<VkImageView> hdrColorViews;
        std::vector<VkImage> hdrResolveImages;
        std::vector<VkDeviceMemory> hdrResolveMemories;
        std::vector<VkImageView> hdrResolveViews;
        std::vector<VkImage> depthImages;
        std::vector<VkDeviceMemory> depthMemories;
        std::vector<VkImageView> depthViews;
        std::vector<VkFramebuffer> sceneFramebuffers;
        // OIT 附件：累积颜色矩（RGBA16F）与透射率（RGBA16F，仅用 r 通道）。
        // 仅在 1x 采样时创建，MSAA 下回退距离排序混合。
        std::vector<VkImage> oitAccumImages;
        std::vector<VkDeviceMemory> oitAccumMemories;
        std::vector<VkImageView> oitAccumViews;
        std::vector<VkImage> oitRevealImages;
        std::vector<VkDeviceMemory> oitRevealMemories;
        std::vector<VkImageView> oitRevealViews;
        std::vector<VkFramebuffer> oitFramebuffers;
        // MSAA 开启时深度无法采样，绑定 1x1 占位深度保证描述符合法。
        GpuTexture dummyDepthTexture;
    };

    Resources res;

    // 前向：天空 + 不透明 + 透明。
    void Record(Renderer& renderer, const FrameContext& context);
    // 延迟通道 A：仅把不透明 / Alpha Mask 写入 G-Buffer（无天空、无透明）。
    void RecordGBuffer(Renderer& renderer, const FrameContext& context);
    // 延迟通道 C：在已光照的 HDR 上叠加透明物体（深度测试但不写入）。
    void RecordOverlay(Renderer& renderer, const FrameContext& context);
    // 加权混合 OIT：透明物体累积到独立附件后全屏合成到 HDR。
    void RecordOit(Renderer& renderer, const FrameContext& context);
    // 当前帧槽是否可用 OIT（需要 1x 采样、管线与附件/描述符就绪）。
    bool OitActive(const Renderer& renderer, uint32_t frameIndex) const;
    // 平面反射：用镜像相机把不透明场景再渲染一遍到半分辨率反射纹理。
    void RecordReflection(Renderer& renderer, const FrameContext& context);

private:
    // 更新剔除 / 合批缓存并写入实例矩阵（每帧槽只计算一次）。
    void PrepareBatches(Renderer& renderer, const Camera& camera, uint32_t frameIndex);
    // GPU-driven：收集全部不透明实例（含 CPU 选定的 LOD），上传剔除输入与间接命令静态字段。
    void PrepareGpuBatches(Renderer& renderer, const Camera& camera, uint32_t frameIndex);
    void DrawGroup(Renderer& renderer, VkCommandBuffer commandBuffer, const SceneDrawGroup& group,
                   VkPipeline pipeline);
    // 用 GPU 生成的间接命令绘制一个合批组。
    void DrawGroupIndirect(Renderer& renderer, VkCommandBuffer commandBuffer,
                           const SceneDrawGroup& group, VkPipeline pipeline, uint32_t groupIndex,
                           uint32_t frameIndex);
    void DrawTransparent(Renderer& renderer, VkCommandBuffer commandBuffer,
                         const TransparentDraw& draw);
    // 低分辨率深度预通道（仅遮挡剔除开启时），并把深度回读到主机缓冲。
    void RecordOcclusionDepth(Renderer& renderer, const FrameContext& context);
    uint64_t ComputeSignature(const Renderer& renderer, const glm::mat4& viewProjection,
                              uint32_t frameIndex) const;

    std::vector<SceneDrawGroup> m_groups[kFrameSlots];
    // GPU-driven 合批组：仅包含不透明 / Alpha Mask，实例数为 GPU 端统计结果。
    std::vector<SceneDrawGroup> m_gpuGroups[kFrameSlots];
    uint32_t m_gpuGroupCount[kFrameSlots] = {0, 0};
    uint32_t m_gpuInstanceCount[kFrameSlots] = {0, 0};
    std::vector<TransparentDraw> m_transparentDraws[kFrameSlots];
    uint32_t m_visibleCountPerFrame[kFrameSlots] = {0, 0};
    uint64_t m_lastSignature = 0;
    bool m_cacheInitialized = false;
    bool m_cacheValid[kFrameSlots] = {false, false};
};

} // namespace vke
