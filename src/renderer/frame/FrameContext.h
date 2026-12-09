#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>

namespace vke {

class Camera;

// 每帧录制命令时共享的只读上下文。
// pass 通过它取得命令缓冲、帧槽与相机，避免直接依赖 Renderer 的成员状态。
struct FrameContext {
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    uint32_t frameIndex = 0;
    uint32_t imageIndex = 0;
    const Camera* camera = nullptr;
    float timeSeconds = 0.0f;
    VkExtent2D viewportExtent{};
    // 为真时由图形命令缓冲在开头内联派发聚簇 compute（异步队列不可用时的兜底）。
    bool clusterDispatch = false;
};

} // namespace vke
