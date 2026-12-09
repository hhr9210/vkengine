#pragma once

#include <imgui.h>

#include <string>

namespace vke {
namespace editor_detail {

// Font Awesome 6 Free Solid 图标（UTF-8 编码，需合并图标字体后使用）。
namespace Icons {
constexpr const char* Plus = "\xef\x81\xa7";   // plus
constexpr const char* Copy = "\xef\x83\x85";   // copy
constexpr const char* Trash = "\xef\x8b\xad";  // trash
constexpr const char* Cube = "\xef\x86\xb2";   // cube
constexpr const char* Light = "\xef\x83\xab";  // lightbulb
constexpr const char* Camera = "\xef\x80\xb0"; // camera
constexpr const char* Square = "\xef\x83\x88"; // square（空物体）
constexpr const char* Move = "\xef\x81\x87";   // arrows-up-down-left-right
constexpr const char* Rotate = "\xef\x8b\xb1"; // rotate
constexpr const char* Scale = "\xef\x81\xa5";  // expand
constexpr const char* Magnet = "\xef\x81\xb6"; // magnet
constexpr const char* Grid = "\xef\x80\x8a";   // table-cells-large
constexpr const char* Pause = "\xef\x81\x8c";  // pause
constexpr const char* Play = "\xef\x81\x8b";   // play
constexpr const char* Search = "\xef\x80\x82"; // magnifying-glass
constexpr const char* Sitemap = "\xef\x83\xa8";// sitemap
} // namespace Icons

// 分组标题专用粗体字体（Init 中加载；系统字体缺失时保持为空并使用正文字体）。
extern ImFont* g_sectionFont;

std::string ToLower(std::string value);
bool IsImageExtension(const std::string& ext);
bool IsModelExtension(const std::string& ext);
const char* AlphaModeName(int mode);

float SrgbChannelToLinear(float value);
ImVec4 ToLinear(const ImVec4& color);
ImVec4 Rgba(int r, int g, int b, int a = 255);
// 分组标题：粗体大字 + 常驻浅底 + 左侧蓝色强调条，和正文参数形成明显层级。
bool SectionHeader(const char* label, ImGuiTreeNodeFlags flags = 0);
// 深色专业风（Unity/Unreal 路线）：炭黑底、蓝色强调、方正紧凑。
void ApplyDarkProfessionalTheme();

} // namespace editor_detail
} // namespace vke
