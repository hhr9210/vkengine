#include "app/Application.h"

#include "core/Log.h"

#include <imgui.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <thread>

// imgui_impl_win32.h 默认注释掉了该声明，需要由使用方自行前置声明。
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam,
                                                             LPARAM lParam);

namespace vke {
namespace {

std::filesystem::path GetExecutableDirectory() {
    wchar_t buffer[MAX_PATH] = {};
    DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0 || length == MAX_PATH) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buffer).parent_path();
}

} // namespace

Application::~Application() {
    Shutdown();
}

bool Application::Init(const AppOptions& options) {
    m_options = options;

    // 高分屏下避免窗口被系统拉伸，保证交换链尺寸与窗口一致。
    SetProcessDPIAware();

    if (!m_window.Init(L"vkengine", 1280, 720)) {
        return false;
    }
    // 创建窗口时产生的首次 WM_SIZE 已在 Window 内记录实际客户区尺寸，
    // 渲染器直接按该尺寸初始化，无需在首帧重建交换链。
    m_window.ClearResized();

    const float aspect = m_window.Height() > 0
                             ? static_cast<float>(m_window.Width()) / static_cast<float>(m_window.Height())
                             : 16.0f / 9.0f;
    m_camera.SetPerspective(60.0f, aspect, 0.1f, 100.0f);

    const std::filesystem::path assetDir = GetExecutableDirectory() / "assets";
    if (!m_renderer.Init(m_window, assetDir, m_options.enableValidation)) {
        return false;
    }
    // 命令行开关在首帧前生效：DrawFrame 检测到路径变化后会重建场景资源。
    m_renderer.Settings().deferred = m_options.deferred;
    m_renderer.Settings().rayTracing = m_options.rayTracing;
    m_renderer.Settings().rayTracingMode = m_options.rayTracingMode;
    m_renderer.Settings().ssgi = m_options.ssgi;
    // NPR：命令行可开启描边与指定卡通色阶数。
    m_renderer.Settings().outline = m_options.outline;
    if (m_options.toonBands > 0) {
        m_renderer.Settings().toonBands = m_options.toonBands;
    }
    // SSGI 需要可采样的单采样深度，命令行开启时同步关闭 MSAA。
    if (m_options.ssgi) {
        m_renderer.Settings().msaa = false;
    }
    // OIT 需要可读写的 1x 深度与单采样附件，命令行开启时同步关闭 MSAA。
    if (m_options.oit) {
        m_renderer.Settings().oit = true;
        m_renderer.Settings().msaa = false;
    }
    if (!m_options.modelPath.empty() && !m_renderer.LoadModelFromFile(m_options.modelPath)) {
        VKE_LOG("命令行模型加载失败，保留默认场景: %s",
                m_options.modelPath.generic_string().c_str());
    }
    if (!m_options.scenePath.empty() && !m_renderer.LoadScene(m_options.scenePath)) {
        VKE_LOG("命令行场景加载失败，保留当前场景: %s",
                m_options.scenePath.generic_string().c_str());
    }
    if (!m_options.environmentPath.empty() &&
        !m_renderer.LoadEnvironmentMap(m_options.environmentPath)) {
        VKE_LOG("命令行环境贴图加载失败，保留程序化天空: %s",
                m_options.environmentPath.generic_string().c_str());
    }
    if (!m_options.capturePath.empty()) {
        m_renderer.SetCapturePath(m_options.capturePath);
    }
    m_editor.Init(m_renderer);

    // ImGui 接管窗口消息（鼠标/键盘输入）。
    m_window.SetMessageHook([](HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        return ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam) != 0;
    });

    VKE_LOG("引擎初始化完成：编辑器界面已就绪（视口内右键旋转，WASD 移动）");
    return true;
}

void Application::UpdateCamera(float deltaSeconds) {
    ImGuiIO& io = ImGui::GetIO();

    // 只要鼠标位于 3D 视口内就响应相机操作；视口本身是 ImGui 窗口，
    // 不能用 io.WantCaptureMouse 判断（悬停视口时它始终为 true）。
    // Gizmo 正在拖拽/悬停时，把鼠标交给编辑器，避免同时旋转相机。
    const bool viewportActive = m_editor.ViewportHovered() && !m_editor.GizmoActive() &&
                                !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    if (viewportActive) {
        constexpr float kLookSensitivity = 0.15f;
        if (m_window.IsMouseButtonDown(1)) {
            // 右键：自由环视
            m_camera.Rotate(io.MouseDelta.x * kLookSensitivity, -io.MouseDelta.y * kLookSensitivity);
        } else if (m_window.IsMouseButtonDown(0) && m_window.IsKeyDown(VK_MENU)) {
            // Alt + 左键：围绕相机前方轴心环绕旋转
            m_camera.Orbit(io.MouseDelta.x * kLookSensitivity, -io.MouseDelta.y * kLookSensitivity, 8.0f);
        } else if (m_window.IsMouseButtonDown(2)) {
            // 中键：屏幕平移
            constexpr float kPanSpeed = 0.012f;
            m_camera.MoveLocal(-io.MouseDelta.x * kPanSpeed, io.MouseDelta.y * kPanSpeed, 0.0f, 1.0f, 1.0f);
        }

        if (io.MouseWheel != 0.0f) {
            // 滚轮：向上推近、向下拉远（按住 Shift 加速）
            const float step = m_window.IsKeyDown(VK_SHIFT) ? 1.2f : 0.35f;
            m_camera.Dolly(io.MouseWheel * step);
        }
    }

    if (io.WantCaptureKeyboard || m_editor.GizmoActive() ||
        (!m_editor.ViewportHovered() && !m_editor.ViewportFocused())) {
        return;
    }

    const float forward = (m_window.IsKeyDown('W') ? 1.0f : 0.0f) - (m_window.IsKeyDown('S') ? 1.0f : 0.0f);
    const float right = (m_window.IsKeyDown('D') ? 1.0f : 0.0f) - (m_window.IsKeyDown('A') ? 1.0f : 0.0f);
    const float up = (m_window.IsKeyDown('E') ? 1.0f : 0.0f) - (m_window.IsKeyDown('Q') ? 1.0f : 0.0f);

    if (forward != 0.0f || right != 0.0f || up != 0.0f) {
        const float speed = m_window.IsKeyDown(VK_SHIFT) ? 8.0f : 3.0f;
        m_camera.MoveLocal(right, up, forward, deltaSeconds, speed);
    }
}

void Application::BuildUI() {
    m_editor.Draw(m_renderer, m_camera, m_fps, m_frameMs);
}

void Application::Run() {
    uint64_t renderedFrames = 0;
    auto previousTime = std::chrono::steady_clock::now();

    while (!m_window.ShouldClose()) {
        m_window.PollEvents();

        const auto currentTime = std::chrono::steady_clock::now();
        float deltaSeconds = std::chrono::duration<float>(currentTime - previousTime).count();
        previousTime = currentTime;
        deltaSeconds = std::min(deltaSeconds, 0.1f);
        m_elapsedSeconds += deltaSeconds;

        if (m_window.WasResized()) {
            m_renderer.OnResize(m_window.Width(), m_window.Height());
            if (m_window.Height() > 0) {
                m_camera.SetAspect(static_cast<float>(m_window.Width()) / static_cast<float>(m_window.Height()));
            }
            m_window.ClearResized();
        }

        m_renderer.BeginUIFrame();
        BuildUI();
        // 场景摄像机视角下不响应编辑相机输入，避免误改镜头。
        if (!m_editor.RenderPaused() && !m_editor.SceneCameraActive()) {
            UpdateCamera(deltaSeconds);
        }
        Camera viewCamera = m_camera;
        if (m_editor.SceneCameraActive()) {
            viewCamera = m_renderer.BuildCameraForObject(m_editor.ViewCameraObject(),
                                                         m_editor.ViewportAspect());
        }
        m_renderer.DrawFrame(viewCamera, m_elapsedSeconds);

        ++m_statsFrames;
        m_statsSeconds += deltaSeconds;
        if (m_statsSeconds >= 1.0f) {
            m_fps = static_cast<float>(m_statsFrames / m_statsSeconds);
            m_frameMs = static_cast<float>((m_statsSeconds * 1000.0) / m_statsFrames);
            // 帧率仅在编辑器内显示，窗口标题保持固定为 vkengine。

            m_statsFrames = 0;
            m_statsSeconds = 0.0f;
        }

        // 限制最高帧率，避免窗口不可见时空转占满 CPU/GPU。
        constexpr double kMaxFps = 240.0;
        const auto deadline =
            currentTime +
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::duration<double>(1.0 / kMaxFps));
        for (;;) {
            const auto remaining = deadline - std::chrono::steady_clock::now();
            if (remaining <= std::chrono::steady_clock::duration::zero()) {
                break;
            }
            if (remaining > std::chrono::milliseconds(2)) {
                std::this_thread::sleep_for(remaining - std::chrono::milliseconds(1));
            } else {
                std::this_thread::yield();
            }
        }

        ++renderedFrames;
        if (m_options.maxFrames != 0 && renderedFrames >= m_options.maxFrames) {
            break;
        }
    }

    m_renderer.WaitIdle();
    if (m_elapsedSeconds > 0.0f) {
        VKE_LOG("渲染循环结束，共 %llu 帧 | 平均 %.1f FPS | 平均 %.2f ms/帧",
                static_cast<unsigned long long>(renderedFrames), renderedFrames / m_elapsedSeconds,
                (m_elapsedSeconds * 1000.0) / renderedFrames);
    }
}

void Application::Shutdown() {
    m_renderer.Shutdown();
    m_window.Shutdown();
}

} // namespace vke
