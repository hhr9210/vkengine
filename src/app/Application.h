#pragma once

#include "core/Camera.h"
#include "core/Window.h"
#include "editor/EditorUI.h"
#include "renderer/Renderer.h"

#include <cstdint>
#include <filesystem>

namespace vke {

struct AppOptions {
    // 0 表示无限循环；用于自动测试时限制渲染帧数。
    uint32_t maxFrames = 0;
    bool enableValidation = false;
    // 启动时启用混合延迟渲染（相当于在设置面板勾选 Deferred Rendering）。
    bool deferred = false;
    // 启动时启用光追预览（需要设备支持光追管线）。
    bool rayTracing = false;
    // 启动时启用屏幕空间全局光照（SSGI）。
    bool ssgi = false;
    // 启动时启用加权混合 OIT（需要 1x 采样，会同步关闭 MSAA）。
    bool oit = false;
    // 启动时启用 NPR 屏幕空间描边。
    bool outline = false;
    // 卡通色阶数（0 表示使用默认值）。
    int toonBands = 0;
    // 启动时的光追模式：0 Beauty / 1 Path Tracing / 2 Volume / 3 Whitted。
    int rayTracingMode = 0;
    // 启动时加载的模型文件（gltf/glb/obj/fbx），为空则加载默认演示场景。
    std::filesystem::path modelPath;
    // 启动时加载的场景文件（模型不同时走异步加载）。
    std::filesystem::path scenePath;
    // 可选的 HDR 环境贴图（等距柱状 .hdr）。
    std::filesystem::path environmentPath;
    // 截图输出路径（PPM）。设置后在第 30 帧保存一帧用于回归对比。
    std::filesystem::path capturePath;
};

// 应用层：组织窗口、渲染器与主循环，是引擎的入口对象。
class Application {
public:
    Application() = default;
    ~Application();

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    bool Init(const AppOptions& options);
    void Run();
    void Shutdown();

private:
    void UpdateCamera(float deltaSeconds);
    void BuildUI();

    AppOptions m_options;
    Window m_window;
    Camera m_camera;
    Renderer m_renderer;
    EditorUI m_editor;
    float m_elapsedSeconds = 0.0f;
    float m_statsSeconds = 0.0f;
    uint32_t m_statsFrames = 0;
    float m_fps = 0.0f;
    float m_frameMs = 0.0f;
};

} // namespace vke
