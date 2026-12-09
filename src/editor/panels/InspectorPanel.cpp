#define GLM_ENABLE_EXPERIMENTAL

#include "editor/EditorUI.h"
#include "editor/EditorUIInternal.h"

#include "core/Camera.h"
#include "renderer/loader/ModelLoader.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/euler_angles.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>

namespace vke {
using namespace editor_detail;

void EditorUI::DrawInspector(Renderer& renderer) {
    if (!ImGui::Begin("Inspector", &m_showInspector)) {
        ImGui::End();
        return;
    }

    Renderer::DebugSettings& settings = renderer.Settings();

    if (m_selected == kLightSelection) {
        if (SectionHeader("Directional Light", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::DragFloat3("Direction", &settings.lightDirection.x, 0.01f, -1.0f, 1.0f);
            ImGui::ColorEdit3("Color", &settings.lightColor.x);
            ImGui::DragFloat("Intensity", &settings.lightIntensity, 0.05f, 0.0f, 8.0f);
            ImGui::DragFloat("Shadow Softness", &settings.shadowSoftness, 0.01f, 0.0f, 2.0f);
            ImGui::DragFloat("Light Size", &settings.shadowLightSize, 0.01f, 0.1f, 4.0f);
        }
    } else if (LightIndexForSelection(m_selected) >= 0) {
        const int lightIndex = LightIndexForSelection(m_selected);
        std::vector<Renderer::LightDesc>& lights = renderer.Lights();
        if (lightIndex >= static_cast<int>(lights.size())) {
            m_selected = kNoSelection;
        } else {
            Renderer::LightDesc& light = lights[static_cast<size_t>(lightIndex)];
            char lightLabel[64];
            std::snprintf(lightLabel, sizeof(lightLabel), "%s Light %d",
                          light.type == 2 ? "Spot" : "Point", lightIndex);
            if (SectionHeader(lightLabel, ImGuiTreeNodeFlags_DefaultOpen)) {
                int type = light.type == 2 ? 1 : 0;
                const char* types[] = {"Point", "Spot"};
                if (ImGui::Combo("Type", &type, types, 2)) {
                    light.type = type + 1;
                }
                ImGui::DragFloat3("Position", &light.position.x, 0.05f);
                ImGui::ColorEdit3("Color", &light.color.x);
                ImGui::DragFloat("Intensity", &light.intensity, 0.1f, 0.0f, 300.0f);
                ImGui::DragFloat("Range", &light.range, 0.05f, 0.1f, 100.0f);
                if (light.type == 2) {
                    ImGui::DragFloat3("Direction", &light.direction.x, 0.01f, -1.0f, 1.0f);
                    ImGui::DragFloat("Inner Cone", &light.innerConeDeg, 0.2f, 0.0f, 89.0f);
                    ImGui::DragFloat("Outer Cone", &light.outerConeDeg, 0.2f, 0.0f, 89.0f);
                }
                ImGui::Separator();
                if (ImGui::Button("Duplicate Light")) {
                    std::vector<Renderer::LightDesc> before = renderer.SnapshotLights();
                    const Renderer::LightDesc copy = light;
                    lights.push_back(copy);
                    PushLightUndo(renderer, std::move(before));
                    m_selection.clear();
                    m_selected = SelectionForLight(static_cast<int>(lights.size()) - 1);
                }
                ImGui::SameLine();
                if (ImGui::Button("Remove Light")) {
                    std::vector<Renderer::LightDesc> before = renderer.SnapshotLights();
                    lights.erase(lights.begin() + lightIndex);
                    PushLightUndo(renderer, std::move(before));
                    m_selected = kNoSelection;
                }
            }
        }
    } else if (m_selected >= 0) {
        if (m_selection.size() > 1) {
            ImGui::Text("%zu objects selected", m_selection.size());
            bool allVisible = true;
            for (int selectedIndex : m_selection) {
                if (const Renderer::SceneObjectDesc* selectedObject =
                        renderer.SceneObjectAt(static_cast<size_t>(selectedIndex))) {
                    allVisible = allVisible && selectedObject->visible;
                }
            }
            bool visible = allVisible;
            if (ImGui::Checkbox("Visible (selection)", &visible)) {
                std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
                for (int selectedIndex : m_selection) {
                    if (Renderer::SceneObjectDesc* selectedObject =
                            renderer.SceneObjectAt(static_cast<size_t>(selectedIndex))) {
                        selectedObject->visible = visible;
                    }
                }
                PushSceneUndo(renderer, std::move(before));
            }
            ImGui::TextDisabled("Delete / Ctrl+D 作用于全部选中对象");
            ImGui::SeparatorText("Primary Object");
        }
        Renderer::SceneObjectDesc* object = renderer.SceneObjectAt(static_cast<size_t>(m_selected));
        if (object == nullptr) {
            m_selected = kNoSelection;
        } else {
            char nameBuffer[128] = {};
            std::snprintf(nameBuffer, sizeof(nameBuffer), "%s", object->name.c_str());
            // 可见性勾选与名称同一行左对齐（类似 Unity 的对象标题行）。
            bool visible = object->visible;
            if (ImGui::Checkbox("##visible", &visible)) {
                std::vector<Renderer::SceneObjectDesc> before = renderer.SnapshotSceneObjects();
                object->visible = visible;
                PushSceneUndo(renderer, std::move(before));
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputText("##objectName", nameBuffer, sizeof(nameBuffer))) {
                object->name = nameBuffer;
            }
            ImGui::SetNextItemWidth(160.0f);
            if (object->IsCamera()) {
                ImGui::TextDisabled("摄像机");
            } else if (object->meshIndex == Renderer::kInvalidMesh) {
                ImGui::TextDisabled("空物体（无网格）");
            } else {
                ImGui::TextDisabled("网格 #%u / 材质：%s", object->meshIndex,
                                    renderer.MaterialName(object->materialIndex).c_str());
            }

            if (SectionHeader("Transform", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::DragFloat3("Position", &object->transform.position.x, 0.02f);
                ImGui::DragFloat3("Rotation", &object->transform.rotation.x, 0.5f);
                if (ImGui::DragFloat3("Scale", &object->transform.scale.x, 0.01f, 0.001f,
                                      100.0f)) {
                    object->transform.scale =
                        glm::max(object->transform.scale, glm::vec3(0.001f));
                }
            }

            if (object->IsCamera()) {
                if (SectionHeader("Camera", ImGuiTreeNodeFlags_DefaultOpen)) {
                    Renderer::CameraComponent& cameraComponent = *object->GetCamera();
                    ImGui::DragFloat("Field of View", &cameraComponent.fov, 0.2f, 5.0f, 170.0f);
                    ImGui::DragFloat("Near", &cameraComponent.nearZ, 0.002f, 0.01f, 100.0f);
                    ImGui::DragFloat("Far", &cameraComponent.farZ, 1.0f, 0.1f, 10000.0f);
                    if (cameraComponent.farZ <= cameraComponent.nearZ) {
                        cameraComponent.farZ = cameraComponent.nearZ + 0.1f;
                    }
                    bool isMainCamera = cameraComponent.isMain;
                    if (ImGui::Checkbox("Main Camera", &isMainCamera)) {
                        std::vector<Renderer::SceneObjectDesc> before =
                            renderer.SnapshotSceneObjects();
                        renderer.SetMainCamera(isMainCamera ? m_selected : -1);
                        PushSceneUndo(renderer, std::move(before));
                    }
                    if (ImGui::Button("从此摄像机查看")) {
                        m_viewCameraObject = m_selected;
                    }
                }
            } else {
            if (SectionHeader("Mesh", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::Text("Triangles: %u", renderer.MeshTriangleCount(object->meshIndex));
                ImGui::Text("Bounds radius: %.2f", renderer.MeshBoundsRadius(object->meshIndex));
            }

            if (SectionHeader("Material", ImGuiTreeNodeFlags_DefaultOpen)) {
            // 材质资产：从现有材质列表中指派，并为当前材质重命名。
            std::string materialLabel = renderer.MaterialName(object->materialIndex);
            MaterialDesc material = renderer.GetMaterial(object->materialIndex);
            bool changed = false;
            // 字段名在左、控件在右的两列布局。
            if (ImGui::BeginTable("##materialProps", 2, ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthFixed, 118.0f);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
                auto materialRow = [](const char* label) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(label);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::SetNextItemWidth(-1.0f);
                };

                materialRow("Material Asset");
                if (ImGui::BeginCombo("##materialAsset", materialLabel.c_str())) {
                    for (uint32_t i = 0; i < renderer.MaterialCount(); ++i) {
                        const bool selected = i == object->materialIndex;
                        if (ImGui::Selectable(renderer.MaterialName(i).c_str(), selected)) {
                            if (i != object->materialIndex) {
                                std::vector<Renderer::SceneObjectDesc> before =
                                    renderer.SnapshotSceneObjects();
                                object->materialIndex = i;
                                PushSceneUndo(renderer, std::move(before));
                                // 换成 Toon 材质时同样触发自动描边。
                                SyncToonOutline(renderer);
                            }
                        }
                    }
                    ImGui::EndCombo();
                    materialLabel = renderer.MaterialName(object->materialIndex);
                }

                static int nameMaterial = -1;
                static char materialName[128] = {};
                if (nameMaterial != static_cast<int>(object->materialIndex)) {
                    nameMaterial = static_cast<int>(object->materialIndex);
                    std::snprintf(materialName, sizeof(materialName), "%s",
                                  materialLabel.c_str());
                }
                materialRow("Material Name");
                if (ImGui::InputText("##materialName", materialName, sizeof(materialName))) {
                    renderer.SetMaterialName(object->materialIndex, materialName);
                }

                materialRow("Base Color");
                changed |= ImGui::ColorEdit4("##baseColor", &material.baseColorFactor.x);
                materialRow("Metallic");
                changed |= ImGui::DragFloat("##metallic", &material.metallic, 0.01f, 0.0f, 1.0f);
                materialRow("Roughness");
                changed |= ImGui::DragFloat("##roughness", &material.roughness, 0.01f, 0.0f, 1.0f);
                materialRow("Emissive");
                changed |= ImGui::ColorEdit3("##emissive", &material.emissiveFactor.x);

                int alphaMode = material.alphaMode;
                const char* modes[] = {"Opaque", "Mask", "Blend"};
                materialRow("Alpha Mode");
                if (ImGui::Combo("##alphaMode", &alphaMode, modes, 3)) {
                    material.alphaMode = alphaMode;
                    changed = true;
                }
                if (material.alphaMode == 1) {
                    materialRow("Alpha Cutoff");
                    changed |= ImGui::DragFloat("##alphaCutoff", &material.alphaCutoff, 0.005f,
                                                0.0f, 1.0f);
                }
                materialRow("Double Sided");
                changed |= ImGui::Checkbox("##doubleSided", &material.doubleSided);
                int shadingModel = material.shadingModel;
                const char* shadingModels[] = {"PBR", "Clearcoat", "Cloth", "Skin", "Toon"};
                materialRow("Shading Model");
                if (ImGui::Combo("##shadingModel", &shadingModel, shadingModels, 5)) {
                    material.shadingModel = shadingModel;
                    changed = true;
                }
                // 各着色模型的扩展参数。
                if (material.shadingModel == 1) {
                    materialRow("Clearcoat Roughness");
                    changed |= ImGui::DragFloat("##clearcoatRoughness",
                                                &material.clearcoatRoughness, 0.005f, 0.02f, 1.0f);
                }
                if (material.shadingModel == 0 || material.shadingModel == 2) {
                    materialRow("Anisotropy");
                    changed |= ImGui::DragFloat("##anisotropy", &material.anisotropy, 0.01f, 0.0f,
                                                1.0f);
                    materialRow("Aniso Angle");
                    changed |= ImGui::DragFloat("##anisoAngle", &material.anisotropyAngle, 1.0f,
                                                -180.0f, 180.0f, "%.1f deg");
                }
                if (material.shadingModel == 2) {
                    materialRow("Sheen Strength");
                    changed |= ImGui::DragFloat("##sheenStrength", &material.sheenStrength, 0.01f,
                                                0.0f, 4.0f);
                    materialRow("Sheen Color");
                    changed |= ImGui::ColorEdit3("##sheenColor", &material.sheenColor.x);
                }
                if (material.shadingModel == 3) {
                    materialRow("SSS Strength");
                    changed |= ImGui::DragFloat("##sssStrength", &material.sssStrength, 0.01f, 0.0f,
                                                4.0f);
                }
                if (material.shadingModel == 4) {
                    materialRow("Outline Thickness");
                    changed |= ImGui::DragFloat("##outlineThickness", &material.outlineThickness,
                                                0.05f, 0.0f, 8.0f);
                    materialRow("Outline Color");
                    changed |= ImGui::ColorEdit3("##outlineColor", &material.outlineColor.x);
                }
                // 视差遮挡贴图：法线贴图 alpha 作为高度，0 表示关闭。
                materialRow("Height Scale");
                changed |= ImGui::DragFloat("##heightScale", &material.heightScale, 0.001f, 0.0f,
                                            0.2f, "%.3f");
                materialRow("Planar Reflection");
                changed |= ImGui::Checkbox("##planarReflection", &material.planarReflection);
                ImGui::EndTable();
            }
            if (changed) {
                renderer.SetMaterial(object->materialIndex, material);
                // 着色模型切换为/离开 Toon 时同步自动描边。
                SyncToonOutline(renderer);
            }
            ImGui::TextDisabled("Alpha: %s", AlphaModeName(material.alphaMode));

            // 贴图槽位跟随材质展示（Unity 风格：贴图属于材质的子项）。
            if (ImGui::TreeNodeEx("Textures",
                                  ImGuiTreeNodeFlags_DefaultOpen |
                                      ImGuiTreeNodeFlags_SpanAvailWidth)) {
            static int textureMaterial = -1;
            static char texturePaths[3][512] = {};
            if (textureMaterial != static_cast<int>(object->materialIndex)) {
                textureMaterial = static_cast<int>(object->materialIndex);
                for (int slot = 0; slot < 3; ++slot) {
                    std::snprintf(texturePaths[slot], sizeof(texturePaths[slot]), "%s",
                                  renderer.MaterialTexturePath(object->materialIndex, slot).c_str());
                }
            }
            const char* textureLabels[3] = {"Base Color", "Metallic-Roughness", "Normal"};
            for (int slot = 0; slot < 3; ++slot) {
                ImGui::PushID(slot);
                ImGui::TextUnformatted(textureLabels[slot]);
                ImGui::SameLine(140.0f);
                // 当前贴图缩略图（来自路径或拖入的图片）。
                const std::string currentPath =
                    renderer.MaterialTexturePath(object->materialIndex, slot);
                if (!currentPath.empty() && IsImageExtension(ToLower(std::filesystem::path(currentPath).extension().string()))) {
                    uint32_t previewWidth = 0;
                    uint32_t previewHeight = 0;
                    const VkDescriptorSet preview =
                        renderer.LoadAssetPreview(currentPath, previewWidth, previewHeight);
                    if (preview != VK_NULL_HANDLE) {
                        ImGui::Image(reinterpret_cast<ImTextureID>(preview), ImVec2(24.0f, 24.0f));
                        ImGui::SameLine();
                    }
                }
                ImGui::SetNextItemWidth(-64.0f);
                ImGui::InputText("##texturePath", texturePaths[slot], sizeof(texturePaths[slot]));
                // 从 Assets 拖入图片直接替换该槽位贴图。
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload =
                            ImGui::AcceptDragDropPayload("VKE_ASSET_PATH")) {
                        const std::string path(static_cast<const char*>(payload->Data));
                        if (renderer.SetMaterialTexture(object->materialIndex, slot, path)) {
                            textureMaterial = -1;
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("加载")) {
                    if (renderer.SetMaterialTexture(object->materialIndex, slot,
                                                    std::filesystem::path(texturePaths[slot]))) {
                        textureMaterial = -1; // 下一帧同步路径显示
                    }
                }
                ImGui::PopID();
            }
            ImGui::TreePop();
            } // Textures
            } // Material
            } // 非摄像机节点：网格与材质面板
        }
    } else {
        ImGui::TextDisabled("未选中对象");
        ImGui::TextWrapped("在 Hierarchy 中选择实例或灯光以编辑属性。");
    }

    ImGui::End();
}


} // namespace vke
