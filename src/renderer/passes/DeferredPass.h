#pragma once

#include "renderer/frame/FrameContext.h"

#include <vulkan/vulkan.h>

#include <vector>

namespace vke {

class Renderer;

// 混合延迟渲染的 G-Buffer 与全屏光照通道。
// 不透明 / Alpha Mask 写入 G-Buffer，随后用全屏着色重建光照，透明物体仍走前向叠加。
class DeferredPass {
public:
    // G-Buffer 附件格式：反照率+金属度、世界空间法线+粗糙度、自发光、材质扩展 A/B。
    static constexpr VkFormat kAlbedoFormat = VK_FORMAT_R8G8B8A8_UNORM;
    static constexpr VkFormat kNormalFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    static constexpr VkFormat kEmissiveFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    // x 着色模型, y 清漆粗糙度, z 各向异性, w 各向异性角度。
    static constexpr VkFormat kMaterialAFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    // rgb 绒光颜色, a 次表面散射强度。
    static constexpr VkFormat kMaterialBFormat = VK_FORMAT_R8G8B8A8_UNORM;

    // 每帧槽的 G-Buffer 纹理与三个通道的帧缓冲。
    struct Resources {
        std::vector<VkImage> albedoImages;
        std::vector<VkDeviceMemory> albedoMemories;
        std::vector<VkImageView> albedoViews;
        std::vector<VkImage> normalImages;
        std::vector<VkDeviceMemory> normalMemories;
        std::vector<VkImageView> normalViews;
        std::vector<VkImage> emissiveImages;
        std::vector<VkDeviceMemory> emissiveMemories;
        std::vector<VkImageView> emissiveViews;
        std::vector<VkImage> materialAImages;
        std::vector<VkDeviceMemory> materialAMemories;
        std::vector<VkImageView> materialAViews;
        std::vector<VkImage> materialBImages;
        std::vector<VkDeviceMemory> materialBMemories;
        std::vector<VkImageView> materialBViews;
        std::vector<VkFramebuffer> gbufferFramebuffers;
        std::vector<VkFramebuffer> lightFramebuffers;
        std::vector<VkFramebuffer> overlayFramebuffers;
    };

    Resources res;

    // 全屏光照通道：采样 G-Buffer + 深度，输出 HDR 到场景解决纹理。
    void RecordLighting(Renderer& renderer, const FrameContext& context);
};

} // namespace vke
