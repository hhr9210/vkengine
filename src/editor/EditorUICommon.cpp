#include "editor/EditorUIInternal.h"

#include "renderer/loader/ModelLoader.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace vke {
namespace editor_detail {

std::string ToLower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

bool IsImageExtension(const std::string& ext) {
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tga";
}

bool IsModelExtension(const std::string& ext) {
    return IsModelFileExtension(ext);
}

const char* AlphaModeName(int mode) {
    switch (mode) {
    case 1:
        return "Mask";
    case 2:
        return "Blend";
    default:
        return "Opaque";
    }
}

// 分组标题专用粗体字体（Init 中加载；系统字体缺失时保持为空并使用正文字体）。
ImFont* g_sectionFont = nullptr;

float SrgbChannelToLinear(float value) {
    return value <= 0.04045f ? value / 12.92f
                              : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

ImVec4 ToLinear(const ImVec4& color) {
    return ImVec4(SrgbChannelToLinear(color.x), SrgbChannelToLinear(color.y),
                  SrgbChannelToLinear(color.z), color.w);
}

ImVec4 Rgba(int r, int g, int b, int a) {
    const ImVec4 srgb(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f,
                      static_cast<float>(b) / 255.0f, static_cast<float>(a) / 255.0f);
    // 交换链是 sRGB 格式：颜色需按线性空间写入，否则会被二次提亮、整体发灰。
    return ToLinear(srgb);
}

// 分组标题：粗体大字 + 常驻浅底 + 左侧蓝色强调条，和正文参数形成明显层级。
bool SectionHeader(const char* label, ImGuiTreeNodeFlags flags) {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 9.0f));
    if (g_sectionFont != nullptr) {
        ImGui::PushFont(g_sectionFont);
    }
    const ImVec2 position = ImGui::GetCursorScreenPos();
    const float height = ImGui::GetFrameHeight();
    const float width = ImGui::GetContentRegionAvail().x;
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled(position, ImVec2(position.x + width, position.y + height),
                            ImGui::GetColorU32(Rgba(58, 66, 80)), 4.0f);
    drawList->AddRectFilled(ImVec2(position.x + 4.0f, position.y + 5.0f),
                            ImVec2(position.x + 8.0f, position.y + height - 5.0f),
                            ImGui::GetColorU32(Rgba(88, 150, 255)), 2.0f);
    drawList->AddLine(ImVec2(position.x, position.y + height - 1.0f),
                      ImVec2(position.x + width, position.y + height - 1.0f),
                      ImGui::GetColorU32(Rgba(24, 27, 32)), 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Header, Rgba(68, 77, 93));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, Rgba(79, 89, 107));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, Rgba(92, 103, 124));
    ImGui::PushStyleColor(ImGuiCol_Text, Rgba(250, 252, 255));
    const bool open = ImGui::CollapsingHeader(label, flags);
    ImGui::PopStyleColor(4);
    if (g_sectionFont != nullptr) {
        ImGui::PopFont();
    }
    ImGui::PopStyleVar();
    return open;
}

// 深色专业风（Unity/Unreal 路线）：炭黑底、蓝色强调、方正紧凑。
void ApplyDarkProfessionalTheme() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    for (ImVec4& color : style.Colors) {
        color = ToLinear(color);
    }

    style.WindowRounding = 5.0f;
    style.ChildRounding = 5.0f;
    style.FrameRounding = 4.0f;
    style.PopupRounding = 5.0f;
    style.ScrollbarRounding = 5.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 4.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.WindowPadding = ImVec2(10.0f, 8.0f);
    style.FramePadding = ImVec2(8.0f, 5.0f);
    style.CellPadding = ImVec2(6.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    style.IndentSpacing = 16.0f;
    style.ScrollbarSize = 11.0f;
    style.GrabMinSize = 9.0f;
    style.SeparatorTextBorderSize = 1.0f;
    style.SeparatorTextPadding = ImVec2(10.0f, 4.0f);
    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    style.WindowMenuButtonPosition = ImGuiDir_None;

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = Rgba(228, 232, 240);
    c[ImGuiCol_TextDisabled] = Rgba(146, 154, 169);
    c[ImGuiCol_WindowBg] = Rgba(29, 32, 38);
    c[ImGuiCol_ChildBg] = Rgba(36, 40, 47);
    c[ImGuiCol_PopupBg] = Rgba(44, 49, 58, 250);
    c[ImGuiCol_Border] = Rgba(43, 47, 55);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = Rgba(40, 44, 52);
    c[ImGuiCol_FrameBgHovered] = Rgba(49, 54, 63);
    c[ImGuiCol_FrameBgActive] = Rgba(58, 64, 75);
    c[ImGuiCol_TitleBg] = Rgba(16, 18, 22);
    c[ImGuiCol_TitleBgActive] = Rgba(48, 55, 68);
    c[ImGuiCol_TitleBgCollapsed] = Rgba(16, 18, 22);
    c[ImGuiCol_MenuBarBg] = Rgba(16, 18, 22);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = Rgba(68, 76, 89);
    c[ImGuiCol_ScrollbarGrabHovered] = Rgba(86, 95, 111);
    c[ImGuiCol_ScrollbarGrabActive] = Rgba(103, 113, 131);
    c[ImGuiCol_CheckMark] = Rgba(76, 141, 255);
    c[ImGuiCol_SliderGrab] = Rgba(76, 141, 255);
    c[ImGuiCol_SliderGrabActive] = Rgba(100, 160, 255);
    c[ImGuiCol_Button] = Rgba(44, 49, 58);
    c[ImGuiCol_ButtonHovered] = Rgba(54, 60, 71);
    c[ImGuiCol_ButtonActive] = Rgba(65, 72, 85);
    c[ImGuiCol_Header] = Rgba(44, 49, 58);
    c[ImGuiCol_HeaderHovered] = Rgba(54, 60, 71);
    c[ImGuiCol_HeaderActive] = Rgba(65, 72, 85);
    c[ImGuiCol_Separator] = Rgba(44, 48, 56);
    c[ImGuiCol_SeparatorHovered] = Rgba(72, 82, 100);
    c[ImGuiCol_SeparatorActive] = Rgba(76, 141, 255);
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_Tab] = Rgba(20, 23, 28);
    c[ImGuiCol_TabHovered] = Rgba(60, 68, 82);
    c[ImGuiCol_TabSelected] = Rgba(48, 55, 68);
    c[ImGuiCol_TabSelectedOverline] = Rgba(88, 150, 255);
    c[ImGuiCol_TabDimmed] = Rgba(16, 18, 22);
    c[ImGuiCol_TabDimmedSelected] = Rgba(44, 50, 61);
    c[ImGuiCol_DockingPreview] = Rgba(76, 141, 255, 120);
    c[ImGuiCol_DockingEmptyBg] = Rgba(22, 24, 29);
    c[ImGuiCol_PlotLines] = Rgba(76, 141, 255);
    c[ImGuiCol_TableHeaderBg] = Rgba(44, 49, 58);
    c[ImGuiCol_TableBorderStrong] = Rgba(43, 47, 55);
    c[ImGuiCol_TableBorderLight] = Rgba(38, 42, 49);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = Rgba(255, 255, 255, 8);
    c[ImGuiCol_TextSelectedBg] = Rgba(76, 141, 255, 80);
    c[ImGuiCol_DragDropTarget] = Rgba(76, 141, 255);
    c[ImGuiCol_NavHighlight] = Rgba(76, 141, 255);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.5f);
}

} // namespace editor_detail
} // namespace vke
