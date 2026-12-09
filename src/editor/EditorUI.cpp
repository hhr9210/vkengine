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

void EditorUI::Init(Renderer& renderer) {
    ApplyDarkProfessionalTheme();

    // 使用 Segoe UI + 微软雅黑合并：拉丁更清爽，中文保持可读。
    ImGuiIO& io = ImGui::GetIO();
    const char* segoePath = "C:\\Windows\\Fonts\\segoeui.ttf";
    const char* yaheiPath = "C:\\Windows\\Fonts\\msyh.ttc";
    const bool hasSegoe = std::filesystem::exists(segoePath);
    const bool hasYahei = std::filesystem::exists(yaheiPath);

    ImFontConfig baseConfig;
    baseConfig.OversampleH = 2;
    baseConfig.OversampleV = 1;
    baseConfig.PixelSnapH = true;
    if (hasSegoe) {
        io.Fonts->AddFontFromFileTTF(segoePath, 16.0f, &baseConfig);
    }
    if (hasYahei) {
        ImFontConfig chineseConfig;
        chineseConfig.MergeMode = hasSegoe;
        chineseConfig.PixelSnapH = true;
        io.Fonts->AddFontFromFileTTF(yaheiPath, 16.0f, &chineseConfig,
                                     io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    }
    if (!hasSegoe && !hasYahei) {
        io.Fonts->AddFontDefault();
    }

    // 合并 Font Awesome 图标字体（文件缺失时跳过，避免界面出现方框）。
    const char* iconPath = "assets/fonts/fa-solid-900.ttf";
    if (std::filesystem::exists(iconPath)) {
        static const ImWchar iconRanges[] = {
            0xF002, 0xF00A, 0xF013, 0xF047, 0xF04B, 0xF04C, 0xF065, 0xF067,
            0xF076, 0xF078, 0xF07B, 0xF0C5, 0xF0E8, 0xF0EB, 0xF15B, 0xF1B2,
            0xF2ED, 0xF2F1, 0};
        ImFontConfig iconConfig;
        iconConfig.MergeMode = true;
        iconConfig.PixelSnapH = true;
        iconConfig.GlyphMinAdvanceX = 15.0f;
        iconConfig.GlyphOffset = ImVec2(0.0f, 1.0f);
        io.Fonts->AddFontFromFileTTF(iconPath, 15.0f, &iconConfig, iconRanges);
    }

    // 分组标题：粗体 + 更大字号，和正文形成明显的字重/字号层级。
    const char* segoeBoldPath = "C:\\Windows\\Fonts\\segoeuib.ttf";
    const char* yaheiBoldPath = "C:\\Windows\\Fonts\\msyhbd.ttc";
    const bool hasSegoeBold = std::filesystem::exists(segoeBoldPath);
    const bool hasYaheiBold = std::filesystem::exists(yaheiBoldPath);
    if (hasSegoeBold || hasYaheiBold) {
        ImFontConfig headerConfig;
        headerConfig.OversampleH = 2;
        headerConfig.OversampleV = 1;
        headerConfig.PixelSnapH = true;
        if (hasSegoeBold) {
            g_sectionFont = io.Fonts->AddFontFromFileTTF(segoeBoldPath, 17.5f, &headerConfig);
        }
        if (hasYaheiBold) {
            ImFontConfig headerChinese;
            headerChinese.MergeMode = hasSegoeBold;
            headerChinese.PixelSnapH = true;
            g_sectionFont = io.Fonts->AddFontFromFileTTF(
                yaheiBoldPath, 17.5f, &headerChinese,
                io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
        }
    }

    // 没有布局文件时构建一次默认布局。
    m_buildDefaultLayout = !std::filesystem::exists("vkengine-editor.ini");
    LoadRecentScenes();
    ScanAssets(renderer);
    // 默认场景自带 Toon 材质时，启动即呈现描边。
    SyncToonOutline(renderer);
}

void EditorUI::SyncToonOutline(Renderer& renderer) {
    // 只要存在 Toon 着色模型（4）的材质就自动开启 NPR 描边；
    // 描边依赖延迟渲染的 G-Buffer 材质掩码，因此一并切到延迟模式。
    bool anyToon = false;
    for (uint32_t i = 0; i < renderer.MaterialCount(); ++i) {
        if (renderer.GetMaterial(i).shadingModel == 4) {
            anyToon = true;
            break;
        }
    }
    Renderer::DebugSettings& settings = renderer.Settings();
    if (anyToon && !m_toonOutlineActive) {
        m_toonSavedOutline = settings.outline;
        m_toonSavedDeferred = settings.deferred;
        settings.outline = true;
        settings.deferred = true;
        m_toonOutlineActive = true;
    } else if (!anyToon && m_toonOutlineActive) {
        // 取消最后一个 Toon 材质后恢复用户原来的设置。
        settings.outline = m_toonSavedOutline;
        settings.deferred = m_toonSavedDeferred;
        m_toonOutlineActive = false;
    }
}

void EditorUI::Draw(Renderer& renderer, Camera& camera, float fps, float frameMs) {
    ImGuizmo::BeginFrame();

    // Ctrl+Z / Ctrl+Y：撤销 / 重做 Gizmo 变换。
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl && !io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
            UndoTransform(renderer);
        } else if (ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
            RedoTransform(renderer);
        } else if (ImGui::IsKeyPressed(ImGuiKey_S, false)) {
            if (renderer.SaveScene(m_scenePath)) {
                AddRecentScene(m_scenePath);
            }
        }
    }
    if (!io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
            DeleteSelected(renderer);
        } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) {
            DuplicateSelected(renderer);
        }
    }

    DrawMenuBar(renderer);
    DrawSceneFileDialogs(renderer);

    // 自动保存：仅在启用且已有场景路径时周期性写入备份。
    m_autosaveTimer += frameMs * 0.001f;
    if (m_autosaveEnabled && m_autosaveTimer >= 120.0f && !m_scenePath.empty()) {
        m_autosaveTimer = 0.0f;
        renderer.SaveScene(m_scenePath + ".autosave");
    }

    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::BeginViewportSideBar("##StatusBar", viewport, ImGuiDir_Down,
                                ImGui::GetFrameHeight() + 6.0f,
                                ImGuiWindowFlags_NoSavedSettings);
    DrawStatusBar(renderer, fps, frameMs);
    ImGui::End();

    const ImGuiID dockId = ImHashStr("VkeDockSpace");
    ImGui::DockSpaceOverViewport(dockId, viewport);
    if (m_buildDefaultLayout) {
        BuildDefaultLayout(dockId);
        m_buildDefaultLayout = false;
    }

    if (m_showHierarchy) {
        DrawHierarchy(renderer);
    }
    if (m_showViewport) {
        DrawViewport(renderer, camera, fps);
    }
    if (m_showInspector) {
        DrawInspector(renderer);
    }
    if (m_showRenderSettings) {
        DrawRenderSettings(renderer);
    }
    if (m_showDebug) {
        DrawDebug(renderer);
    }
    if (m_showAssets) {
        DrawAssets(renderer);
    }
    if (m_showConsole) {
        DrawConsole();
    }

    // 首次运行时默认显示资源面板（与 Console 同一停靠区域的两个标签页）。
    if (m_initialFocus) {
        ImGui::SetWindowFocus("Assets");
        m_initialFocus = false;
    }

    if (m_showAbout) {
        ImGui::OpenPopup("About vkengine");
        m_showAbout = false;
    }
    if (ImGui::BeginPopupModal("About vkengine", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("vkengine");
        ImGui::TextUnformatted("Vulkan 前向渲染器 + 编辑器界面");
        ImGui::TextUnformatted("PBR / CSM / SSAO / Bloom / IBL");
        ImGui::Separator();
        if (ImGui::Button("Close")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

bool EditorUI::GizmoActive() const {
    return ImGuizmo::IsUsing() || ImGuizmo::IsOver();
}

void EditorUI::DrawMenuBar(Renderer& renderer) {
    if (!ImGui::BeginMainMenuBar()) {
        return;
    }
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("保存场景", "Ctrl+S")) {
            if (renderer.SaveScene(m_scenePath)) {
                AddRecentScene(m_scenePath);
            }
        }
        if (ImGui::MenuItem("另存为...")) {
            std::snprintf(m_scenePathBuffer, sizeof(m_scenePathBuffer), "%s", m_scenePath.c_str());
            m_saveAsModal = true;
        }
        if (ImGui::MenuItem("打开场景...")) {
            std::snprintf(m_scenePathBuffer, sizeof(m_scenePathBuffer), "%s", m_scenePath.c_str());
            m_openSceneModal = true;
        }
        if (!m_recentScenes.empty() && ImGui::BeginMenu("最近文件")) {
            const std::vector<std::string> recents = m_recentScenes;
            for (const std::string& recent : recents) {
                if (ImGui::MenuItem(recent.c_str())) {
                    if (renderer.LoadScene(recent)) {
                        m_scenePath = recent;
                        AddRecentScene(recent);
                        ClearSelection();
                    }
                }
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        ImGui::MenuItem("自动保存（每 2 分钟）", nullptr, &m_autosaveEnabled);
        ImGui::TextDisabled("当前: %s", m_scenePath.c_str());
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        ImGui::MenuItem("Hierarchy", nullptr, &m_showHierarchy);
        ImGui::MenuItem("Inspector", nullptr, &m_showInspector);
        ImGui::MenuItem("渲染设置", nullptr, &m_showRenderSettings);
        ImGui::MenuItem("调试面板", nullptr, &m_showDebug);
        ImGui::MenuItem("Viewport", nullptr, &m_showViewport);
        ImGui::MenuItem("Assets", nullptr, &m_showAssets);
        ImGui::MenuItem("Console", nullptr, &m_showConsole);
        ImGui::Separator();
        if (ImGui::MenuItem("Reset Layout")) {
            m_buildDefaultLayout = true;
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Help")) {
        if (ImGui::MenuItem("About")) {
            m_showAbout = true;
        }
        ImGui::EndMenu();
    }

    ImGui::SameLine(ImGui::GetWindowWidth() - 340.0f);
    ImGui::TextDisabled("RMB look | Alt+LMB orbit | MMB pan | Wheel zoom | WASD move | Q/E up/down");
    ImGui::EndMainMenuBar();
}

void EditorUI::DrawSceneFileDialogs(Renderer& renderer) {
    if (m_saveAsModal) {
        ImGui::OpenPopup("另存为");
        m_saveAsModal = false;
    }
    if (m_openSceneModal) {
        ImGui::OpenPopup("打开场景");
        m_openSceneModal = false;
    }

    if (ImGui::BeginPopupModal("另存为", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextDisabled("输入场景文件路径");
        ImGui::SetNextItemWidth(420.0f);
        ImGui::InputText("##saveAsPath", m_scenePathBuffer, sizeof(m_scenePathBuffer));
        if (ImGui::Button("保存", ImVec2(90.0f, 0.0f))) {
            const std::string path = m_scenePathBuffer;
            if (!path.empty() && renderer.SaveScene(path)) {
                m_scenePath = path;
                AddRecentScene(path);
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("取消", ImVec2(90.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal("打开场景", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextDisabled("输入场景文件路径");
        ImGui::SetNextItemWidth(420.0f);
        ImGui::InputText("##openScenePath", m_scenePathBuffer, sizeof(m_scenePathBuffer));
        if (ImGui::Button("打开", ImVec2(90.0f, 0.0f))) {
            const std::string path = m_scenePathBuffer;
            if (!path.empty() && renderer.LoadScene(path)) {
                m_scenePath = path;
                AddRecentScene(path);
                ClearSelection();
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("取消", ImVec2(90.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        if (!m_recentScenes.empty()) {
            ImGui::SeparatorText("最近文件");
            const std::vector<std::string> recents = m_recentScenes;
            for (const std::string& recent : recents) {
                if (ImGui::Selectable(recent.c_str())) {
                    if (renderer.LoadScene(recent)) {
                        m_scenePath = recent;
                        AddRecentScene(recent);
                        ClearSelection();
                    }
                    ImGui::CloseCurrentPopup();
                }
            }
        }
        ImGui::EndPopup();
    }
}

void EditorUI::BuildDefaultLayout(unsigned int dockspaceId) {
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::DockBuilderRemoveNode(dockspaceId);
    ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspaceId, viewport->WorkSize);

    ImGuiID center = dockspaceId;
    ImGuiID left = 0;
    ImGuiID right = 0;
    ImGuiID bottom = 0;
    ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.18f, &left, &center);
    ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.30f, &right, &center);
    ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.28f, &bottom, &center);

    ImGui::DockBuilderDockWindow("Hierarchy", left);
    ImGui::DockBuilderDockWindow("Inspector", right);
    ImGui::DockBuilderDockWindow("Render Settings", right);
    ImGui::DockBuilderDockWindow("Debug", right);
    ImGui::DockBuilderDockWindow("Viewport", center);
    ImGui::DockBuilderDockWindow("Assets", bottom);
    ImGui::DockBuilderDockWindow("Console", bottom);
    ImGui::DockBuilderFinish(dockspaceId);
}

void EditorUI::DrawStatusBar(Renderer& renderer, float fps, float frameMs) {
    ImGui::Text("%.1f FPS", fps);
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    ImGui::Text("%.2f ms", frameMs);
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    ImGui::Text("GPU %.2f ms", renderer.GpuFrameMs());

    ImGui::SameLine(ImGui::GetWindowWidth() - 520.0f);
    ImGui::TextDisabled("Visible %u/%u", renderer.VisibleInstanceCount(), renderer.InstanceCount());
    ImGui::SameLine();
    ImGui::TextDisabled("Draws %u", renderer.DrawCallCount());
    ImGui::SameLine();
    ImGui::TextDisabled("Tris %u", renderer.TriangleCount());

    const char* selection = "None";
    char selectionBuffer[128] = {};
    if (m_selected >= 0) {
        Renderer::SceneObjectDesc* object = renderer.SceneObjectAt(static_cast<size_t>(m_selected));
        if (m_selection.size() > 1) {
            std::snprintf(selectionBuffer, sizeof(selectionBuffer), "%zu selected (%s)",
                          m_selection.size(), object != nullptr ? object->name.c_str() : "?");
            selection = selectionBuffer;
        } else {
            selection = object != nullptr ? object->name.c_str() : "None";
        }
    } else if (m_selected == kLightSelection) {
        selection = "Directional Light";
    } else if (LightIndexForSelection(m_selected) >= 0) {
        std::snprintf(selectionBuffer, sizeof(selectionBuffer), "Light %d",
                      LightIndexForSelection(m_selected));
        selection = selectionBuffer;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("|  %s", selection);
}

} // namespace vke
