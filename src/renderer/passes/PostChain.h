#pragma once

#include "renderer/frame/DrawBatch.h"
#include "renderer/frame/FrameContext.h"
#include "renderer/gpu/GpuTypes.h"

#include <glm/glm.hpp>

#include <vector>

namespace vke {

class Renderer;

// 后处理链路：自动曝光统计、SSR、SSAO、Bloom、色调映射与抗锯齿。
// 每个方法只负责录制一个通道，顺序与时间戳由 Renderer 编排。
class PostChain {
public:
    // 后处理各阶段独占的渲染目标与运行状态。
    // 生命周期仍由 Renderer 的资源构建函数驱动，但数据归 PostChain 所有。
    struct Resources {
        // 色调映射输出（离屏视口）与对应的 ImGui 纹理句柄。
        std::vector<VkImage> viewportImages;
        std::vector<VkDeviceMemory> viewportMemories;
        std::vector<VkImageView> viewportViews;
        std::vector<VkFramebuffer> tonemapFramebuffers;
        std::vector<VkDescriptorSet> viewportTextureIds;

        // 抗锯齿输出与 TAA 乒乓历史帧。
        std::vector<VkImage> postImages;
        std::vector<VkDeviceMemory> postMemories;
        std::vector<VkImageView> postViews;
        std::vector<VkFramebuffer> postFramebuffers;
        std::vector<VkImage> aaHistoryImages;
        std::vector<VkDeviceMemory> aaHistoryMemories;
        std::vector<VkImageView> aaHistoryViews;
        std::vector<VkFramebuffer> aaHistoryFramebuffers;
        std::vector<VkDescriptorSet> postTextureIds;
        std::vector<VkDescriptorSet> aaHistoryTextureIds;
        bool aaHistoryValid[kFrameSlots] = {false, false};
        bool taaWriteToHistory[kFrameSlots] = {false, false};
        glm::mat4 prevViewProjection{1.0f};
        int lastAaMode = 0;
        uint32_t aaJitterIndex = 0;

        // SSAO 半分辨率纹理（原始 + 模糊）。
        std::vector<GpuTexture> aoTextures;
        std::vector<GpuTexture> aoBlurTextures;
        std::vector<VkFramebuffer> aoFramebuffers;
        std::vector<VkFramebuffer> aoBlurFramebuffers;

        // SSR 半分辨率反射纹理（rgb 反射颜色，a 命中遮罩）。
        std::vector<GpuTexture> ssrTextures;
        std::vector<VkFramebuffer> ssrFramebuffers;

        // SSGI 半分辨率间接光纹理（rgb 间接漫反射）。
        std::vector<GpuTexture> ssgiTextures;
        std::vector<VkFramebuffer> ssgiFramebuffers;

        // 自动曝光：64x64 log 亮度图 → 1x1 平均亮度 → 回读。
        std::vector<VkImage> luminanceImages;
        std::vector<VkDeviceMemory> luminanceMemories;
        std::vector<VkImageView> luminanceViews;
        std::vector<VkFramebuffer> luminanceFramebuffers;
        std::vector<VkImage> exposureImages;
        std::vector<VkDeviceMemory> exposureMemories;
        std::vector<VkImageView> exposureViews;
        std::vector<GpuBuffer> exposureReadbackBuffers;
        std::vector<void*> exposureReadbackMapped;
        float autoExposureValue = 1.0f;
        float lastFrameSeconds = 0.0f;
        bool hasFrameTime = false;

        // Bloom：半分辨率亮部 + 两级降采样，再逐级上采样叠加。
        std::vector<GpuTexture> brightTextures;
        std::vector<GpuTexture> bloomDown1Textures; // 1/4
        std::vector<GpuTexture> bloomDown2Textures; // 1/8
        std::vector<VkFramebuffer> brightFramebuffers;
        std::vector<VkFramebuffer> bloomDown1Framebuffers;
        std::vector<VkFramebuffer> bloomDown2Framebuffers;
        std::vector<VkFramebuffer> bloomUpBrightFramebuffers;
        std::vector<VkFramebuffer> bloomUpDown1Framebuffers;
    };

    Resources res;

    void RecordLuminance(Renderer& renderer, const FrameContext& context);
    void RecordSsr(Renderer& renderer, const FrameContext& context);
    void RecordSsgi(Renderer& renderer, const FrameContext& context);
    void RecordSsao(Renderer& renderer, const FrameContext& context);
    void RecordBloom(Renderer& renderer, const FrameContext& context);
    void RecordTonemap(Renderer& renderer, const FrameContext& context);
    void RecordAa(Renderer& renderer, const FrameContext& context);
};

} // namespace vke
