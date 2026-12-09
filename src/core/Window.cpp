#include "core/Window.h"

#include "core/Log.h"

#include <windowsx.h>

namespace vke {
namespace {

constexpr wchar_t kWindowClassName[] = L"VkEngineWindow";

} // namespace

Window::~Window() {
    Shutdown();
}

bool Window::Init(const wchar_t* title, uint32_t width, uint32_t height) {
    m_hinstance = GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &Window::WndProc;
    wc.hInstance = m_hinstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClassName;

    if (!RegisterClassExW(&wc)) {
        VKE_ERROR("RegisterClassExW 失败, 错误码 %lu", GetLastError());
        return false;
    }
    m_classRegistered = true;

    // 让客户区尺寸正好等于请求的渲染尺寸。
    RECT rect{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);

    m_hwnd = CreateWindowExW(0, kWindowClassName, title, WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT, CW_USEDEFAULT,
                             rect.right - rect.left, rect.bottom - rect.top,
                             nullptr, nullptr, m_hinstance, this);
    if (!m_hwnd) {
        VKE_ERROR("CreateWindowExW 失败, 错误码 %lu", GetLastError());
        return false;
    }

    m_width = width;
    m_height = height;

    ShowWindow(m_hwnd, SW_SHOW);
    UpdateWindow(m_hwnd);
    VKE_LOG("窗口已创建: %ux%u", m_width, m_height);
    return true;
}

void Window::Shutdown() {
    if (m_hwnd) {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    if (m_classRegistered && m_hinstance) {
        UnregisterClassW(kWindowClassName, m_hinstance);
        m_classRegistered = false;
    }
}

void Window::SetTitle(const wchar_t* title) {
    if (m_hwnd != nullptr && title != nullptr) {
        SetWindowTextW(m_hwnd, title);
    }
}

void Window::PollEvents() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            m_shouldClose = true;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

bool Window::IsKeyDown(int virtualKey) const {
    return virtualKey >= 0 && virtualKey < 256 && m_keys[virtualKey];
}

bool Window::IsMouseButtonDown(int button) const {
    return button >= 0 && button < 3 && m_mouseButtons[button];
}

LRESULT CALLBACK Window::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Window* self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<Window*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->m_hwnd = hwnd;
    }

    if (self != nullptr && self->m_messageHook != nullptr &&
        self->m_messageHook(hwnd, msg, wParam, lParam)) {
        return 0;
    }

    switch (msg) {
    case WM_SIZE:
        if (self) {
            self->m_width = LOWORD(lParam);
            self->m_height = HIWORD(lParam);
            self->m_resized = true;
        }
        return 0;

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (self && wParam < 256) {
            self->m_keys[wParam] = true;
        }
        return 0;

    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (self && wParam < 256) {
            self->m_keys[wParam] = false;
        }
        return 0;

    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN: {
        if (self) {
            const int button = (msg == WM_LBUTTONDOWN) ? 0 : (msg == WM_RBUTTONDOWN) ? 1 : 2;
            self->m_mouseButtons[button] = true;
            SetCapture(hwnd);
        }
        return 0;
    }

    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP: {
        if (self) {
            const int button = (msg == WM_LBUTTONUP) ? 0 : (msg == WM_RBUTTONUP) ? 1 : 2;
            self->m_mouseButtons[button] = false;
            ReleaseCapture();
        }
        return 0;
    }

    case WM_MOUSEMOVE:
        return 0;

    case WM_KILLFOCUS:
        if (self) {
            for (bool& pressed : self->m_keys) {
                pressed = false;
            }
            for (bool& pressed : self->m_mouseButtons) {
                pressed = false;
            }
        }
        return 0;

    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (self) {
            self->m_shouldClose = true;
        }
        PostQuitMessage(0);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        EndPaint(hwnd, &ps);
        return 0;
    }

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace vke
