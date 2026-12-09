#pragma once

#include <cstdint>

namespace vke {

// 每帧槽数量（Render、上传缓冲与阴影缓存均按此分槽）。
constexpr uint32_t kFrameSlots = 2;
// 方向光级联数量。
constexpr uint32_t kShadowCascadeCount = 3;

// 已按网格+材质合批的可见实例组，对应一次实例化绘制。
struct SceneDrawGroup {
    uint32_t meshIndex = 0;
    uint32_t materialIndex = 0;
    uint32_t firstInstance = 0;
    uint32_t instanceCount = 0;
};

// 透明实例按相机距离排序后逐个绘制（需要保持单一材质绑定）。
struct TransparentDraw {
    uint32_t meshIndex = 0;
    uint32_t materialIndex = 0;
    uint32_t instanceIndex = 0;
    float distanceSquared = 0.0f;
};

} // namespace vke
