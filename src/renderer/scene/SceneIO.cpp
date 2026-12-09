#include "renderer/Renderer.h"

#include "core/Log.h"

#include <nlohmann/json.hpp>

#include <exception>
#include <fstream>
#include <string>

namespace vke {

// 场景文件读写：模型路径、实例 TRS 与材质参数。

bool Renderer::SaveScene(const std::filesystem::path& path) {
    nlohmann::json root;
    root["version"] = 2;
    // 模型引用以 GUID 为主，路径字段保留用于人类可读与旧版本兼容。
    const AssetGuid modelGuid = m_loadedModelPath.empty()
                                    ? kInvalidAssetGuid
                                    : m_assets.Ensure(m_loadedModelPath);
    root["modelGuid"] = GuidToString(modelGuid);
    root["model"] = m_loadedModelPath.generic_string();

    nlohmann::json objects = nlohmann::json::array();
    for (const SceneObjectDesc& object : m_drawInstances) {
        nlohmann::json entry;
        entry["name"] = object.name;
        entry["position"] = {object.transform.position.x, object.transform.position.y,
                             object.transform.position.z};
        entry["rotation"] = {object.transform.rotation.x, object.transform.rotation.y,
                             object.transform.rotation.z};
        entry["scale"] = {object.transform.scale.x, object.transform.scale.y,
                          object.transform.scale.z};
        entry["mesh"] = object.meshIndex;
        entry["material"] = object.materialIndex;
        entry["visible"] = object.visible;
        entry["parent"] = object.parent;
        entry["kind"] = object.kind;
        entry["decal"] = object.decal;
        if (const CameraComponent* camera = object.GetCamera()) {
            entry["hasCamera"] = true;
            entry["cameraFov"] = camera->fov;
            entry["cameraNear"] = camera->nearZ;
            entry["cameraFar"] = camera->farZ;
            entry["cameraMain"] = camera->isMain;
        }
        objects.push_back(std::move(entry));
    }
    root["objects"] = std::move(objects);

    nlohmann::json lights = nlohmann::json::array();
    for (const LightDesc& light : m_lights) {
        nlohmann::json entry;
        entry["type"] = light.type;
        entry["position"] = {light.position.x, light.position.y, light.position.z};
        entry["direction"] = {light.direction.x, light.direction.y, light.direction.z};
        entry["color"] = {light.color.x, light.color.y, light.color.z};
        entry["intensity"] = light.intensity;
        entry["range"] = light.range;
        entry["innerCone"] = light.innerConeDeg;
        entry["outerCone"] = light.outerConeDeg;
        entry["enabled"] = light.enabled;
        lights.push_back(std::move(entry));
    }
    root["lights"] = std::move(lights);

    nlohmann::json materials = nlohmann::json::array();
    for (const GpuMaterial& gpuMaterial : m_materials) {
        const MaterialDesc& material = gpuMaterial.params;
        nlohmann::json entry;
        entry["name"] = gpuMaterial.name;
        entry["baseColor"] = {material.baseColorFactor.x, material.baseColorFactor.y,
                              material.baseColorFactor.z, material.baseColorFactor.w};
        entry["emissive"] = {material.emissiveFactor.x, material.emissiveFactor.y,
                             material.emissiveFactor.z};
        entry["metallic"] = material.metallic;
        entry["roughness"] = material.roughness;
        entry["normalScale"] = material.normalScale;
        entry["shadingModel"] = material.shadingModel;
        entry["clearcoatRoughness"] = material.clearcoatRoughness;
        entry["anisotropy"] = material.anisotropy;
        entry["anisotropyAngle"] = material.anisotropyAngle;
        entry["sheenStrength"] = material.sheenStrength;
        entry["sheenColor"] = {material.sheenColor.x, material.sheenColor.y, material.sheenColor.z};
        entry["sssStrength"] = material.sssStrength;
        entry["alphaMode"] = material.alphaMode;
        entry["alphaCutoff"] = material.alphaCutoff;
        entry["doubleSided"] = material.doubleSided;
        entry["outlineThickness"] = material.outlineThickness;
        entry["outlineColor"] = {material.outlineColor.x, material.outlineColor.y,
                                 material.outlineColor.z};
        entry["heightScale"] = material.heightScale;
        entry["planarReflection"] = material.planarReflection;
        nlohmann::json textureGuids = nlohmann::json::array();
        for (int slot = 0; slot < 3; ++slot) {
            AssetGuid guid = gpuMaterial.textureGuids[slot];
            if (guid == kInvalidAssetGuid && !gpuMaterial.texturePaths[slot].empty()) {
                guid = m_assets.Ensure(gpuMaterial.texturePaths[slot]);
            }
            textureGuids.push_back(GuidToString(guid));
        }
        entry["textureGuids"] = std::move(textureGuids);
        entry["textures"] = {gpuMaterial.texturePaths[0], gpuMaterial.texturePaths[1],
                             gpuMaterial.texturePaths[2]};
        materials.push_back(std::move(entry));
    }
    root["materials"] = std::move(materials);

    std::ofstream file(path, std::ios::out | std::ios::trunc);
    if (!file.is_open()) {
        VKE_ERROR("无法写入场景文件: %s", path.generic_string().c_str());
        return false;
    }
    file << root.dump(2);
    if (!file.good()) {
        VKE_ERROR("场景文件写入失败: %s", path.generic_string().c_str());
        return false;
    }
    VKE_LOG("场景已保存: %s（%zu 对象 / %zu 材质）", path.generic_string().c_str(),
            m_drawInstances.size(), m_materials.size());
    // 场景引用的新资产可能刚刚登记，随场景一起落盘。
    m_assets.Save();
    return true;
}

bool Renderer::LoadScene(const std::filesystem::path& path) {
    // 先解析场景引用的模型；需要切换模型时异步加载，完成后在主线程应用其余数据。
    std::filesystem::path modelPath;
    {
        std::ifstream file(path, std::ios::in | std::ios::binary);
        if (!file.is_open()) {
            VKE_ERROR("无法打开场景文件: %s", path.generic_string().c_str());
            return false;
        }
        nlohmann::json root;
        try {
            file >> root;
        } catch (const std::exception& exception) {
            VKE_ERROR("场景 JSON 解析失败: %s (%s)", path.generic_string().c_str(),
                      exception.what());
            return false;
        }
        // 优先按 GUID 解析，旧场景（只有路径）回退到路径字段。
        const std::string modelGuidText = root.value("modelGuid", std::string());
        if (!modelGuidText.empty()) {
            const AssetGuid guid = GuidFromString(modelGuidText);
            if (const AssetRecord* record = m_assets.Record(guid)) {
                modelPath = m_assets.AbsolutePath(*record);
            } else {
                VKE_ERROR("场景引用的模型 GUID 未登记: %s", modelGuidText.c_str());
            }
        }
        if (modelPath.empty()) {
            modelPath = root.value("model", std::string());
        }
    }

    if (!modelPath.empty() && modelPath != m_loadedModelPath) {
        return LoadModelFromFileAsync(modelPath, [this, path](bool ok) {
            if (!ok) {
                VKE_ERROR("场景模型加载失败，场景未应用: %s", path.generic_string().c_str());
                return;
            }
            if (!ApplySceneFile(path)) {
                VKE_ERROR("场景应用失败: %s", path.generic_string().c_str());
            }
        });
    }
    return ApplySceneFile(path);
}

bool Renderer::ApplySceneFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::in | std::ios::binary);
    if (!file.is_open()) {
        VKE_ERROR("无法打开场景文件: %s", path.generic_string().c_str());
        return false;
    }

    nlohmann::json root;
    try {
        file >> root;
    } catch (const std::exception& exception) {
        VKE_ERROR("场景 JSON 解析失败: %s (%s)", path.generic_string().c_str(), exception.what());
        return false;
    }

    // 模型已由 LoadScene 在进入本函数前准备好，这里只应用场景数据。
    if (root.contains("materials") && root["materials"].is_array()) {
        const auto& materials = root["materials"];
        for (size_t i = 0; i < materials.size() && i < m_materials.size(); ++i) {
            const auto& entry = materials[i];
            MaterialDesc material = m_materials[i].params;
            if (entry.contains("baseColor") && entry["baseColor"].is_array() &&
                entry["baseColor"].size() == 4) {
                material.baseColorFactor = glm::vec4(entry["baseColor"][0].get<float>(),
                                                     entry["baseColor"][1].get<float>(),
                                                     entry["baseColor"][2].get<float>(),
                                                     entry["baseColor"][3].get<float>());
            }
            if (entry.contains("emissive") && entry["emissive"].is_array() &&
                entry["emissive"].size() == 3) {
                material.emissiveFactor = glm::vec3(entry["emissive"][0].get<float>(),
                                                    entry["emissive"][1].get<float>(),
                                                    entry["emissive"][2].get<float>());
            }
            material.metallic = entry.value("metallic", material.metallic);
            material.roughness = entry.value("roughness", material.roughness);
            material.normalScale = entry.value("normalScale", material.normalScale);
            material.shadingModel = entry.value("shadingModel", material.shadingModel);
            material.clearcoatRoughness =
                entry.value("clearcoatRoughness", material.clearcoatRoughness);
            material.anisotropy = entry.value("anisotropy", material.anisotropy);
            material.anisotropyAngle = entry.value("anisotropyAngle", material.anisotropyAngle);
            material.sheenStrength = entry.value("sheenStrength", material.sheenStrength);
            if (entry.contains("sheenColor") && entry["sheenColor"].is_array() &&
                entry["sheenColor"].size() == 3) {
                material.sheenColor = glm::vec3(entry["sheenColor"][0].get<float>(),
                                                entry["sheenColor"][1].get<float>(),
                                                entry["sheenColor"][2].get<float>());
            }
            material.sssStrength = entry.value("sssStrength", material.sssStrength);
            material.alphaMode = entry.value("alphaMode", material.alphaMode);
            material.alphaCutoff = entry.value("alphaCutoff", material.alphaCutoff);
            material.doubleSided = entry.value("doubleSided", material.doubleSided);
            material.outlineThickness =
                entry.value("outlineThickness", material.outlineThickness);
            material.heightScale = entry.value("heightScale", material.heightScale);
            material.planarReflection = entry.value("planarReflection", material.planarReflection);
            if (entry.contains("outlineColor") && entry["outlineColor"].is_array() &&
                entry["outlineColor"].size() == 3) {
                material.outlineColor = glm::vec3(entry["outlineColor"][0].get<float>(),
                                                  entry["outlineColor"][1].get<float>(),
                                                  entry["outlineColor"][2].get<float>());
            }
            SetMaterial(i, material);
            m_materials[i].name = entry.value("name", m_materials[i].name);

            // 恢复编辑器替换过的贴图（空 GUID / 空路径表示沿用模型自带贴图）。
            const nlohmann::json* guids = nullptr;
            if (entry.contains("textureGuids") && entry["textureGuids"].is_array() &&
                entry["textureGuids"].size() == 3) {
                guids = &entry["textureGuids"];
            }
            for (int slot = 0; slot < 3; ++slot) {
                std::filesystem::path texturePath;
                if (guids != nullptr) {
                    const AssetGuid guid =
                        GuidFromString((*guids)[slot].get<std::string>());
                    if (guid != kInvalidAssetGuid) {
                        if (const AssetRecord* record = m_assets.Record(guid)) {
                            texturePath = m_assets.AbsolutePath(*record);
                        } else {
                            VKE_ERROR("材质贴图 GUID 未登记: %s",
                                      GuidToString(guid).c_str());
                        }
                    }
                }
                // 旧场景或 GUID 缺失时回退到路径字段。
                if (texturePath.empty() && entry.contains("textures") &&
                    entry["textures"].is_array() && entry["textures"].size() == 3) {
                    const std::string legacyPath = entry["textures"][slot].get<std::string>();
                    if (!legacyPath.empty()) {
                        texturePath = legacyPath;
                    }
                }
                if (!texturePath.empty()) {
                    SetMaterialTexture(i, slot, texturePath);
                }
            }
        }
    }

    if (root.contains("lights") && root["lights"].is_array()) {
        std::vector<LightDesc> lights;
        for (const auto& entry : root["lights"]) {
            LightDesc light;
            light.type = entry.value("type", light.type);
            auto readVec3 = [&entry](const char* key, glm::vec3& value) {
                if (entry.contains(key) && entry[key].is_array() && entry[key].size() == 3) {
                    value = glm::vec3(entry[key][0].get<float>(), entry[key][1].get<float>(),
                                      entry[key][2].get<float>());
                }
            };
            readVec3("position", light.position);
            readVec3("direction", light.direction);
            readVec3("color", light.color);
            light.intensity = entry.value("intensity", light.intensity);
            light.range = entry.value("range", light.range);
            light.innerConeDeg = entry.value("innerCone", light.innerConeDeg);
            light.outerConeDeg = entry.value("outerCone", light.outerConeDeg);
            light.enabled = entry.value("enabled", light.enabled);
            lights.push_back(light);
        }
        m_lights = std::move(lights);
    }

    if (root.contains("objects") && root["objects"].is_array()) {
        const auto& objects = root["objects"];
        // 先清空旧层级，避免文件未覆盖的对象保留过期父级或与新区形成环。
        for (SceneObjectDesc& object : m_drawInstances) {
            object.parent = -1;
        }
        for (size_t i = 0; i < objects.size() && i < m_drawInstances.size(); ++i) {
            const auto& entry = objects[i];
            SceneObjectDesc& object = m_drawInstances[i];
            object.name = entry.value("name", object.name);
            auto readVec3 = [&entry](const char* key, glm::vec3& value) {
                if (entry.contains(key) && entry[key].is_array() && entry[key].size() == 3) {
                    value = glm::vec3(entry[key][0].get<float>(), entry[key][1].get<float>(),
                                      entry[key][2].get<float>());
                }
            };
            readVec3("position", object.transform.position);
            readVec3("rotation", object.transform.rotation);
            readVec3("scale", object.transform.scale);
            object.visible = entry.value("visible", object.visible);
            object.decal = entry.value("decal", object.decal);
            // 旧场景用 kind == 2 表示摄像机，这里兼容转换为 Camera 组件。
            const int savedKind = entry.value("kind", object.kind);
            object.kind = savedKind == 2 ? 1 : savedKind;
            const bool hasCamera = entry.value("hasCamera", savedKind == 2);
            CameraComponent* camera = object.GetCamera();
            if (hasCamera && camera == nullptr) {
                object.components.emplace_back(CameraComponent{});
                camera = object.GetCamera();
            }
            if (camera != nullptr) {
                camera->fov = entry.value("cameraFov", camera->fov);
                camera->nearZ = entry.value("cameraNear", camera->nearZ);
                camera->farZ = entry.value("cameraFar", camera->farZ);
                camera->isMain = entry.value("cameraMain", camera->isMain);
            }
            // 通过 SetParent 校验范围与成环，非法父级自动回退为根。
            SetParent(i, entry.value("parent", -1));
        }

        // 场景最多一台主摄像机：文件里出现多个时只保留第一个。
        bool foundMain = false;
        for (SceneObjectDesc& object : m_drawInstances) {
            CameraComponent* camera = object.GetCamera();
            if (camera != nullptr && camera->isMain) {
                if (foundMain) {
                    camera->isMain = false;
                } else {
                    foundMain = true;
                }
            }
        }
    }

    VKE_LOG("场景已加载: %s", path.generic_string().c_str());
    return true;
}

} // namespace vke
