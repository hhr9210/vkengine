#pragma once

#include "scene/Types.h"

#include <filesystem>
#include <string>

namespace vke {

// 加载 glTF/GLB（支持节点层级、多图元、多材质与 PBR 贴图）；失败返回 false。
bool LoadGltfModel(const std::filesystem::path& path, ModelData& out);

// 按扩展名加载模型：gltf/glb 走 cgltf，obj/fbx 走 Assimp。
bool LoadModelFile(const std::filesystem::path& path, ModelData& out);

// 是否为支持的模型文件扩展名（gltf/glb/obj/fbx）。
bool IsModelFileExtension(const std::string& lowerExtension);

// 使用 Assimp 导入 OBJ/FBX（静态网格与基础材质）；失败返回 false。
bool LoadAssimpModel(const std::filesystem::path& path, ModelData& out);

// 为导入材质的缺失贴图填充 1x1 白色/平坦法线，避免 GPU 上传空数据。
void FillDefaultImportedTextures(MaterialData& material);

// 追加地面并摆放多个立方体实例，用于展示阴影与多物体渲染。
void AppendDemoScene(ModelData& model);

// 资源缺失时的兜底场景（立方体 + 地面）。
void BuildDefaultScene(ModelData& model);

} // namespace vke
