#pragma once

#include <windows.h>
#include <cstdint>

namespace vke {

// Win32 窗口封装：负责创建窗口、消息泵，以及把尺寸变化暴露给上层。
class Window {
public:
    Window() = default;
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    bool Init(const wchar_t* title, uint32_t width, uint32_t height);
    void Shutdown();

    // 处理当前所有待处理消息（非阻塞）。
    void PollEvents();

    bool ShouldClose() const { return m_shouldClose; }

    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }

    bool WasResized() const { return m_resized; }
    void ClearResized() { m_resized = false; }

    // 输入状态
    bool IsKeyDown(int virtualKey) const;
    // button: 0 左键, 1 右键, 2 中键
    bool IsMouseButtonDown(int button) const;

    void SetTitle(const wchar_t* title);

    // 消息钩子：返回 true 表示消息已被处理，窗口不再继续分发。
    using MessageHook = bool (*)(HWND, UINT, WPARAM, LPARAM);
    void SetMessageHook(MessageHook hook) { m_messageHook = hook; }

    HWND Hwnd() const { return m_hwnd; }
    HINSTANCE Hinstance() const { return m_hinstance; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    HWND m_hwnd = nullptr;
    HINSTANCE m_hinstance = nullptr;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    bool m_resized = false;
    bool m_shouldClose = false;
    bool m_classRegistered = false;
    MessageHook m_messageHook = nullptr;

    bool m_keys[256] = {};
    bool m_mouseButtons[3] = {};
};

} // namespace vke
