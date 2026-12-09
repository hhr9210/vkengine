#pragma once

#include "renderer/frame/DrawBatch.h"
#include "renderer/frame/FrameContext.h"
#include "renderer/gpu/GpuTypes.h"

#include <glm/glm.hpp>
#include <vulkan/vulkan.h>

#include <cstdint>
#include <vector>

namespace vke {

class Renderer;

// 阴影通道：方向光级联 + 聚光/点光阴影。
// 负责投射者剔除、网格合批、级联签名缓存与实例矩阵区域写入。
class ShadowPass {
public:
    // 方向光级联与聚光/点光阴影图，以及逐帧实例矩阵缓冲。
    struct Resources {
        std::vector<VkImage> shadowImages;
        std::vector<VkDeviceMemory> shadowMemories;
        std::vector<VkImageView> shadowArrayViews;
        std::vector<VkImageView> shadowLayerViews;
        std::vector<VkFramebuffer> shadowFramebuffers;
        VkSampler shadowSampler = VK_NULL_HANDLE;

        // 聚光/点光阴影图（D32 2D 数组，聚光 1 层、点光 6 层）。
        std::vector<VkImage> lightShadowImages;
        std::vector<VkDeviceMemory> lightShadowMemories;
        std::vector<VkImageView> lightShadowArrayViews;
        std::vector<VkImageView> lightShadowLayerViews;
        std::vector<VkFramebuffer> lightShadowFramebuffers;
        VkSampler lightShadowSampler = VK_NULL_HANDLE;
        std::vector<GpuBuffer> lightShadowMatrixBuffers;
        std::vector<void*> lightShadowMatrixMapped;

        // 每帧记录的级联光照矩阵，用于阴影剔除与静态缓存签名。
        glm::mat4 lightViewProjection[kShadowCascadeCount]{};

        // 阴影实例矩阵：每个级联一段区域，支持一次实例化绘制。
        std::vector<GpuBuffer> shadowInstanceBuffers;
        std::vector<void*> shadowInstanceMapped;
    };

    Resources res;

    void Record(Renderer& renderer, const FrameContext& context);

private:
    uint64_t ComputeSignature(const Renderer& renderer, uint32_t cascade) const;

    uint64_t m_cascadeSignatures[kFrameSlots][kShadowCascadeCount]{};
    bool m_cascadeValid[kFrameSlots][kShadowCascadeCount]{};
    std::vector<uint32_t> m_casters;
    std::vector<SceneDrawGroup> m_groups;
};

} // namespace vke
