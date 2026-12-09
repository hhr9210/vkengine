#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace vke {

// 场景与资产共享的数据模型：不依赖 Vulkan / ImGui，供 loader、资产缓存与渲染器共同使用。
// 该头文件是 assets 与 renderer 之间的唯一数据契约，避免资产层反向依赖渲染层。

// 与顶点着色器输入一一对应的顶点格式。
struct ModelVertex {
    glm::vec3 position;
    glm::vec4 color; // RGB 乘基础色，Alpha 参与镂空/混合
    glm::vec3 normal;
    glm::vec2 uv;
};

struct TextureData {
    std::vector<uint8_t> rgba;
    uint32_t width = 0;
    uint32_t height = 0;

    bool Valid() const { return !rgba.empty() && width > 0 && height > 0; }
};

// 材质可编辑参数：CPU 侧唯一权威定义，编辑器、序列化与 GPU 上传均使用它。
struct MaterialDesc {
    glm::vec4 baseColorFactor{1.0f};
    glm::vec3 emissiveFactor{0.0f};
    float metallic = 0.0f;
    float roughness = 1.0f;
    float normalScale = 1.0f;
    // 0 PBR / 1 清漆 / 2 布料 / 3 皮肤（次表面近似） / 4 Toon
    int shadingModel = 0;
    // 清漆层粗糙度（越小高光越锐利）。
    float clearcoatRoughness = 0.06f;
    // 各向异性拉丝：强度 0~1，角度以度为单位。
    float anisotropy = 0.0f;
    float anisotropyAngle = 0.0f;
    // 布料绒光强度与颜色。
    float sheenStrength = 1.0f;
    glm::vec3 sheenColor{1.0f};
    // 皮肤次表面散射强度。
    float sssStrength = 1.0f;
    int alphaMode = 0; // 0 Opaque, 1 Mask, 2 Blend
    float alphaCutoff = 0.5f;
    bool doubleSided = false;
    // Toon 描边（仅着色模型 4 使用）：粗细按像素计算。
    float outlineThickness = 1.5f;
    glm::vec3 outlineColor{0.05f, 0.05f, 0.07f};
    // 视差遮挡贴图（POM）：法线贴图 alpha 通道作为高度，0 表示关闭。
    float heightScale = 0.0f;
    // 平面反射：勾选后该表面采样地面镜面反射（需在渲染设置中开启）。
    bool planarReflection = false;
};

// 导入阶段的材质：在公共参数之外附带显示名与三张贴图。
// 继承 MaterialDesc 以便直接作为渲染参数使用，避免逐字段复制。
struct MaterialData : MaterialDesc {
    // 材质显示名：来自 glTF/Assimp 或演示场景显式指定；为空时由渲染器按参数派生。
    std::string name;
    TextureData baseColorTexture;
    TextureData metallicRoughnessTexture;
    TextureData normalTexture;
};

struct MeshPrimitive {
    std::vector<ModelVertex> vertices;
    std::vector<uint32_t> indices;
    uint32_t materialIndex = 0;
};

struct MeshInstance {
    glm::mat4 transform{1.0f};
    uint32_t primitiveIndex = 0;
    std::string name;
    // 贴花实例：不按普通网格绘制，而是投影到场景表面。
    bool decal = false;
};

// 一个模型：网格图元 + 材质 + 节点实例（已展平节点层级）。
struct ModelData {
    std::vector<MeshPrimitive> primitives;
    std::vector<MaterialData> materials;
    std::vector<MeshInstance> instances;
};

} // namespace vke
