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

void EditorUI::DrawDebug(Renderer& renderer) {
    // 独立的调试/诊断窗口：调试视图、GPU Passes 与硬件能力。
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(460.0f, viewport->WorkSize.y * 0.8f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(320.0f, 260.0f), ImVec2(8192.0f, 8192.0f));
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - 480.0f,
                                   viewport->WorkPos.y + 40.0f),
                            ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Debug", &m_showDebug)) {
        ImGui::End();
        return;
    }

    Renderer::DebugSettings& settings = renderer.Settings();

    if (SectionHeader("调试视图", ImGuiTreeNodeFlags_DefaultOpen)) {
        const char* debugModes[] = {"Shaded", "Albedo", "Normal", "Roughness", "Metallic", "Cascades",
                                    "Depth", "Emissive"};
        ImGui::Combo("Debug View", &settings.debugMode, debugModes, 8);
        const char* postDebugViews[] = {"Off", "HDR", "Bloom", "SSAO", "SSR", "SSGI"};
        ImGui::Combo("Post Debug", &settings.debugView, postDebugViews, 6);
        if (settings.debugView != 0) {
            ImGui::TextDisabled("直接显示后期缓冲；SSAO/SSR/SSGI 需对应功能开启");
        }
    }

    if (SectionHeader("GPU Passes", ImGuiTreeNodeFlags_DefaultOpen)) {
        static const char* passNames[] = {"Shadow", "Scene", "SSR", "SSGI", "SSAO", "Bloom", "Tonemap", "AA", "UI"};
        for (int i = 0; i < static_cast<int>(Renderer::kGpuPassCount); ++i) {
            ImGui::Text("%-9s %.3f ms", passNames[i], renderer.GpuPassMs(static_cast<uint32_t>(i)));
        }
        ImGui::Separator();
        ImGui::Text("Total     %.3f ms", renderer.GpuFrameMs());
    }

    if (SectionHeader("硬件能力", ImGuiTreeNodeFlags_DefaultOpen)) {
        const GpuCapabilities& capabilities = renderer.Capabilities();
        ImGui::Text("Instance API: %u.%u   Device API: %u.%u",
                    VK_API_VERSION_MAJOR(capabilities.instanceApiVersion),
                    VK_API_VERSION_MINOR(capabilities.instanceApiVersion),
                    VK_API_VERSION_MAJOR(capabilities.deviceApiVersion),
                    VK_API_VERSION_MINOR(capabilities.deviceApiVersion));
        auto capability = [](const char* label, bool supported) {
            ImGui::BulletText("%s: %s", label, supported ? "Ready" : "Unavailable");
        };
        capability("Compute", capabilities.compute);
        capability("Buffer Device Address", capabilities.bufferDeviceAddress);
        capability("Acceleration Structure", capabilities.accelerationStructure);
        capability("Ray Query", capabilities.rayQuery);
        capability("RT Pipeline", capabilities.rayTracingPipeline);
        capability("RT Device Extensions", capabilities.rtExtensionsEnabled);
        ImGui::Separator();
        ImGui::Text("BLAS: %u   TLAS 实例: %u", renderer.BlasCount(), renderer.TlasInstanceCount());
        ImGui::TextDisabled(renderer.RayTracingEnabled()
                                ? "加速结构已启用（尚未接入着色器）"
                                : "加速结构未启用，保持光栅渲染");
        ImGui::TextDisabled("着色器构建已支持 .comp / .rgen / .rmiss / .rchit");
    }

    ImGui::End();
}

void EditorUI::DrawConsole() {
    if (!ImGui::Begin("Console", &m_showConsole)) {
        ImGui::End();
        return;
    }

    if (ImGui::Button("Clear")) {
        ClearLogHistory();
        m_logCache.clear();
    }
    ImGui::SameLine();
    ImGui::Checkbox("Auto Scroll", &m_logAutoScroll);

    const float footerHeight = ImGui::GetStyle().ItemSpacing.y + ImGui::GetFrameHeightWithSpacing();
    ImGui::BeginChild("LogScroll", ImVec2(0.0f, -footerHeight), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_HorizontalScrollbar);

    const uint64_t version = LogVersion();
    if (version != m_logVersion) {
        m_logCache = CopyLogHistory(m_logVersion);
    }
    const bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;
    for (const LogEntry& entry : m_logCache) {
        if (entry.error) {
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(240, 120, 110, 255));
        }
        ImGui::TextUnformatted(entry.text.c_str());
        if (entry.error) {
            ImGui::PopStyleColor();
        }
    }
    if (m_logAutoScroll && atBottom) {
        ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();

    ImGui::TextDisabled("%zu 条日志", m_logCache.size());
    ImGui::End();
}


} // namespace vke
