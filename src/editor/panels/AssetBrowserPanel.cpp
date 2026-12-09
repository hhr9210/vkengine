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

void EditorUI::ScanAssets(Renderer& renderer) {
    m_assets.clear();
    m_folders.clear();
    m_selectedAsset = -1;
    m_selectedFolder = -1;

    const std::filesystem::path& root = renderer.AssetDir();
    std::error_code error;
    if (!std::filesystem::exists(root, error)) {
        m_assetsScanned = true;
        return;
    }

    std::filesystem::recursive_directory_iterator iterator(root, error);
    const std::filesystem::recursive_directory_iterator end;
    while (!error && iterator != end) {
        const std::filesystem::directory_entry& entry = *iterator;
        if (entry.is_regular_file(error)) {
            const std::string extension = ToLower(entry.path().extension().string());
            const bool isImage = IsImageExtension(extension);
            const bool isModel = IsModelExtension(extension);
            if (isImage || isModel) {
                AssetEntry asset;
                asset.path = entry.path();
                asset.name = entry.path().filename().string();
                asset.extension = extension;
                asset.isImage = isImage;
                asset.isModel = isModel;
                asset.fileSize = entry.file_size(error);
                const std::filesystem::path relative = entry.path().parent_path().lexically_relative(root);
                asset.folder = relative.empty() ? "/" : relative.generic_string();
                if (isModel) {
                    ModelData model;
                    if (LoadModelFile(entry.path(), model)) {
                        asset.primitives = static_cast<uint32_t>(model.primitives.size());
                        asset.materials = static_cast<uint32_t>(model.materials.size());
                        asset.instances = static_cast<uint32_t>(model.instances.size());
                    }
                }
                m_assets.push_back(std::move(asset));
                if (std::find(m_folders.begin(), m_folders.end(), relative.generic_string()) == m_folders.end() &&
                    !relative.empty()) {
                    m_folders.push_back(relative.generic_string());
                }
            }
        }
        iterator.increment(error);
    }

    std::sort(m_assets.begin(), m_assets.end(), [](const AssetEntry& a, const AssetEntry& b) {
        if (a.folder != b.folder) {
            return a.folder < b.folder;
        }
        return a.name < b.name;
    });
    std::sort(m_folders.begin(), m_folders.end());
    m_assetsScanned = true;
}

void EditorUI::DrawAssets(Renderer& renderer) {
    if (!ImGui::Begin("Assets", &m_showAssets)) {
        ImGui::End();
        return;
    }

    if (ImGui::Button("Refresh")) {
        ScanAssets(renderer);
    }
    ImGui::SameLine();
    if (ImGui::Button("All")) {
        m_selectedFolder = -1;
    }

    ImGui::BeginChild("AssetFolders", ImVec2(150.0f, 0.0f), ImGuiChildFlags_Borders);
    for (size_t i = 0; i < m_folders.size(); ++i) {
        if (ImGui::Selectable(m_folders[i].c_str(), m_selectedFolder == static_cast<int>(i))) {
            m_selectedFolder = static_cast<int>(i);
        }
    }
    if (m_folders.empty()) {
        ImGui::TextDisabled("无子目录");
    }
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("AssetGrid", ImVec2(-240.0f, 0.0f), ImGuiChildFlags_Borders);
    const float cellSize = 92.0f;
    const int columns = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x / (cellSize + 16.0f)));
    if (ImGui::BeginTable("assets", columns, ImGuiTableFlags_SizingStretchSame)) {
        for (size_t i = 0; i < m_assets.size(); ++i) {
            const AssetEntry& asset = m_assets[i];
            if (m_selectedFolder >= 0 && static_cast<size_t>(m_selectedFolder) < m_folders.size() &&
                asset.folder != m_folders[static_cast<size_t>(m_selectedFolder)]) {
                continue;
            }
            ImGui::TableNextColumn();
            ImGui::PushID(static_cast<int>(i));

            const ImVec2 thumbSize(cellSize, cellSize);
            bool clicked = false;
            if (asset.isImage) {
                uint32_t imageWidth = 0;
                uint32_t imageHeight = 0;
                const VkDescriptorSet texture = renderer.LoadAssetPreview(asset.path, imageWidth, imageHeight);
                if (texture != VK_NULL_HANDLE) {
                    clicked = ImGui::ImageButton("thumb", reinterpret_cast<ImTextureID>(texture), thumbSize);
                } else {
                    clicked = ImGui::Button("IMG", thumbSize);
                }
            } else {
                std::string badge = ToLower(asset.extension);
                if (!badge.empty() && badge.front() == '.') {
                    badge.erase(badge.begin());
                }
                std::transform(badge.begin(), badge.end(), badge.begin(),
                               [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
                clicked = ImGui::Button(badge.c_str(), thumbSize);
            }
            if (clicked) {
                m_selectedAsset = static_cast<int>(i);
            }
            // 模型/图片可作为拖拽源，拖到 Hierarchy 或视口。
            if (ImGui::BeginDragDropSource()) {
                const std::string path = asset.path.string();
                ImGui::SetDragDropPayload("VKE_ASSET_PATH", path.c_str(), path.size() + 1);
                ImGui::TextUnformatted(asset.name.c_str());
                ImGui::EndDragDropSource();
            }
            ImGui::TextWrapped("%s", asset.name.c_str());
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (m_assets.empty()) {
        ImGui::TextDisabled("Assets 目录中没有可预览的模型或图片");
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("AssetPreview", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    ImGui::TextDisabled("Preview");
    ImGui::Separator();
    if (m_selectedAsset >= 0 && static_cast<size_t>(m_selectedAsset) < m_assets.size()) {
        const AssetEntry& asset = m_assets[static_cast<size_t>(m_selectedAsset)];
        ImGui::TextWrapped("%s", asset.name.c_str());
        ImGui::TextDisabled("%s", asset.folder.c_str());
        ImGui::Text("Size: %.1f KB", static_cast<double>(asset.fileSize) / 1024.0);

        if (asset.isImage) {
            uint32_t imageWidth = 0;
            uint32_t imageHeight = 0;
            const VkDescriptorSet texture = renderer.LoadAssetPreview(asset.path, imageWidth, imageHeight);
            if (texture != VK_NULL_HANDLE) {
                const float maxSize = 180.0f;
                const float scale = std::min(1.0f, maxSize / static_cast<float>(std::max(imageWidth, imageHeight)));
                ImGui::Image(reinterpret_cast<ImTextureID>(texture),
                             ImVec2(static_cast<float>(imageWidth) * scale,
                                    static_cast<float>(imageHeight) * scale));
                ImGui::Text("%u x %u", imageWidth, imageHeight);
            }
        } else if (asset.isModel) {
            ImGui::Text("Primitives: %u", asset.primitives);
            ImGui::Text("Materials: %u", asset.materials);
            ImGui::Text("Instances: %u", asset.instances);
            ImGui::Spacing();
            if (ImGui::Button("加载到场景")) {
                // 异步加载：后台解析，完成后渲染线程替换场景。
                if (renderer.LoadModelFromFileAsync(asset.path, [](bool ok) {
                        if (ok) {
                            VKE_LOG("资源模型已加载到场景");
                        }
                    })) {
                    m_selected = kNoSelection;
                }
            }
        }
        ImGui::Spacing();
        ImGui::TextWrapped("%s", asset.path.generic_string().c_str());
    } else {
        ImGui::TextDisabled("选择资源查看预览");
    }
    ImGui::EndChild();

    ImGui::End();
}


} // namespace vke
