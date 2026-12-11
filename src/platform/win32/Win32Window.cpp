#include "Win32Internal.hpp"
#include "core/PathUtf8.hpp"

#include "core/Debug.hpp"
#include <shellapi.h>
#include <dwmapi.h>
#include <algorithm>
#include <mutex>
#include <vector>

namespace engine::platform::win32 {

#ifdef _WIN32

namespace {
constexpr wchar_t kWindowClassName[] = L"KromEngineWin32Window";

// Undecorated windows keep the framed style (snapping, Win+arrow keys, taskbar
// minimize, animations, DWM shadow); WM_NCCALCSIZE turns the whole window into
// client area and WM_NCHITTEST provides the resize edges and the caption.
DWORD FramedStyle(bool resizable)
{
    DWORD style = WS_OVERLAPPEDWINDOW;
    if (!resizable)
        style &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    return style;
}

std::wstring WidenUtf8(const char* text)
{
    if (!text)
        return {};
    const int count = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (count <= 0)
        return {};
    std::wstring out(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, out.data(), count);
    if (!out.empty() && out.back() == L'\0')
        out.pop_back();
    return out;
}

Key VkToKey(WPARAM vk, LPARAM lp)
{
    const UINT sc = (lp >> 16) & 0xFF;
    const bool extended = (lp & (1u << 24)) != 0;
    switch (vk) {
    case VK_ESCAPE: return Key::Escape;
    case VK_SPACE: return Key::Space;
    case VK_RETURN: return Key::Enter;
    case VK_SEPARATOR: return Key::Enter;
    case VK_TAB: return Key::Tab;
    case VK_BACK: return Key::Backspace;
    case VK_SHIFT: return MapVirtualKeyW(sc, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT ? Key::RightShift : Key::LeftShift;
    case VK_CONTROL: return extended ? Key::RightCtrl : Key::LeftCtrl;
    case VK_MENU: return extended ? Key::RightAlt : Key::LeftAlt;
    case VK_LEFT: return Key::Left;
    case VK_RIGHT: return Key::Right;
    case VK_UP: return Key::Up;
    case VK_DOWN: return Key::Down;
    case VK_HOME: return Key::Home;
    case VK_END: return Key::End;
    case VK_PRIOR: return Key::PageUp;
    case VK_NEXT: return Key::PageDown;
    case VK_INSERT: return Key::Insert;
    case VK_DELETE: return Key::Delete;
    case VK_ADD: return Key::Plus;
    case VK_OEM_PLUS: return Key::Equals;
    case VK_SUBTRACT: return Key::Minus;
    case VK_OEM_MINUS: return Key::Minus;
    case VK_F1: return Key::F1; case VK_F2: return Key::F2; case VK_F3: return Key::F3; case VK_F4: return Key::F4;
    case VK_F5: return Key::F5; case VK_F6: return Key::F6; case VK_F7: return Key::F7; case VK_F8: return Key::F8;
    case VK_F9: return Key::F9; case VK_F10: return Key::F10; case VK_F11: return Key::F11; case VK_F12: return Key::F12;
    default: break;
    }
    if (vk >= 'A' && vk <= 'Z') return static_cast<Key>(static_cast<uint16_t>(Key::A) + static_cast<uint16_t>(vk - 'A'));
    if (vk >= '0' && vk <= '9') return static_cast<Key>(static_cast<uint16_t>(Key::Num0) + static_cast<uint16_t>(vk - '0'));
    return Key::Unknown;
}

MouseButton ToMouseButton(UINT msg)
{
    switch (msg) {
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: return MouseButton::Left;
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: return MouseButton::Right;
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: return MouseButton::Middle;
    default: return MouseButton::Left;
    }
}
}

void Win32Window::RegisterClassOnce()
{
    static std::once_flag once;
    std::call_once(once, []() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
        wc.lpfnWndProc = &Win32Window::WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        // Optional application icon resource (same name GLFW looks for).
        // Executables without it get nullptr and fall back to the default icon.
        wc.hIcon = static_cast<HICON>(LoadImageW(wc.hInstance, L"GLFW_ICON", IMAGE_ICON,
            GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
        wc.hIconSm = static_cast<HICON>(LoadImageW(wc.hInstance, L"GLFW_ICON", IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        wc.lpszClassName = kWindowClassName;
        RegisterClassExW(&wc);
    });
}

bool Win32Window::Create(const WindowDesc& desc)
{
    RegisterClassOnce();
    m_width = desc.width;
    m_height = desc.height;
    m_title = desc.title;
    const auto titleW = WidenUtf8(desc.title.c_str());

    const bool borderless = (desc.windowMode == WindowMode::BorderlessWindowed ||
                             desc.windowMode == WindowMode::Fullscreen);
    m_resizable = desc.resizable;
    m_decorated = borderless || desc.decorated;
    m_captionArea = {};
    DWORD style   = borderless ? WS_POPUP : FramedStyle(m_resizable);
    DWORD exStyle = borderless ? WS_EX_APPWINDOW : 0;

    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    int w = static_cast<int>(desc.width);
    int h = static_cast<int>(desc.height);

    const MonitorRect& target = desc.monitor;
    if (target.IsValid() && desc.windowMode != WindowMode::Windowed &&
        desc.windowMode != WindowMode::Maximized)
    {
        // Borderless/fullscreen: cover the chosen monitor from its top-left corner.
        x = target.x;
        y = target.y;
        if (desc.windowMode == WindowMode::Fullscreen)
        {
            w = static_cast<int>(target.width);
            h = static_cast<int>(target.height);
        }
        else
        {
            w = std::min(w, static_cast<int>(target.width));
            h = std::min(h, static_cast<int>(target.height));
        }
        m_width  = static_cast<uint32_t>(w);
        m_height = static_cast<uint32_t>(h);
    }
    else if (desc.windowMode == WindowMode::Fullscreen)
    {
        HMONITOR mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{}; mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi))
        {
            x = mi.rcMonitor.left;
            y = mi.rcMonitor.top;
            w = mi.rcMonitor.right  - mi.rcMonitor.left;
            h = mi.rcMonitor.bottom - mi.rcMonitor.top;
            m_width  = static_cast<uint32_t>(w);
            m_height = static_cast<uint32_t>(h);
        }
    }
    else if (desc.windowMode == WindowMode::Windowed ||
             desc.windowMode == WindowMode::Maximized)
    {
        RECT rect{0, 0, w, h};
        if (m_decorated)
            AdjustWindowRect(&rect, style, FALSE);
        w = rect.right - rect.left;
        h = rect.bottom - rect.top;
        RECT work{};
        bool haveWork = false;
        if (target.IsValid() && target.workWidth > 0u && target.workHeight > 0u)
        {
            work = {target.workX, target.workY,
                    target.workX + static_cast<int>(target.workWidth),
                    target.workY + static_cast<int>(target.workHeight)};
            haveWork = true;
        }
        else if (!m_decorated)
        {
            // CW_USEDEFAULT does not apply to popup windows (they land at 0,0,
            // possibly under a taskbar docked at the top or left). Use the
            // primary monitor's work area, wherever the taskbar is.
            MONITORINFO mi{}; mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi))
            {
                work = mi.rcWork;
                haveWork = true;
            }
        }
        if (haveWork)
        {
            // Fit the outer window into the monitor's work area and center it;
            // the client area shrinks by what the frame needs.
            const int workW = work.right - work.left;
            const int workH = work.bottom - work.top;
            const int frameW = w - static_cast<int>(desc.width);
            const int frameH = h - static_cast<int>(desc.height);
            w = std::min(w, workW);
            h = std::min(h, workH);
            x = work.left + (workW - w) / 2;
            y = work.top + (workH - h) / 2;
            m_width  = static_cast<uint32_t>(std::max(1, w - frameW));
            m_height = static_cast<uint32_t>(std::max(1, h - frameH));
        }
    }

    m_hwnd = CreateWindowExW(exStyle, kWindowClassName, titleW.c_str(), style,
                             x, y, w, h,
                             nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!m_hwnd)
        return false;
    SetWindowLongPtrW(m_hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    if (!m_decorated)
    {
        // The first WM_NCCALCSIZE ran before GWLP_USERDATA was set; recompute
        // without the frame. A 1 px DWM frame keeps the drop shadow.
        const MARGINS shadow{0, 0, 0, 1};
        DwmExtendFrameIntoClientArea(m_hwnd, &shadow);
        SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    if (desc.visible)
    {
        const int showCmd = (desc.windowMode == WindowMode::Maximized)
                            ? SW_SHOWMAXIMIZED : SW_SHOW;
        ShowWindow(m_hwnd, showCmd);
    }
    if (m_hwnd)
        UpdateWindow(m_hwnd);
    DragAcceptFiles(m_hwnd, TRUE);
    Debug::Log("Win32Window::Create: hwnd=%p visible=%d size=%ux%u", static_cast<void*>(m_hwnd), desc.visible ? 1 : 0, desc.width, desc.height);
    m_open = true;
    m_closeReq = false;
    return true;
}

void Win32Window::Destroy()
{
    if (m_hwnd)
        DestroyWindow(m_hwnd);
    m_hwnd = nullptr;
    m_open = false;
}

WindowEventState Win32Window::PumpEvents(IInput& input)
{
    m_input = dynamic_cast<Win32Input*>(&input);
    if (m_input && m_hwnd)
        m_input->AttachWindow(m_hwnd);

    WindowEventState state{};
    state.quitRequested = m_closeReq;
    state.resized = m_resizePending;
    state.width = m_width;
    state.height = m_height;
    state.framebufferWidth = m_width;
    state.framebufferHeight = m_height;
    m_resizePending = false;
    return state;
}

bool Win32Window::IsOpen() const { return m_open; }
void Win32Window::RequestClose() { m_closeReq = true; m_open = false; }
void Win32Window::Resize(uint32_t w, uint32_t h) { if (m_hwnd) SetWindowPos(m_hwnd, nullptr, 0, 0, static_cast<int>(w), static_cast<int>(h), SWP_NOMOVE | SWP_NOZORDER); }
void Win32Window::SetResizable(bool resizable)
{
    if (!m_hwnd)
        return;
    m_resizable = resizable;
    LONG_PTR style = GetWindowLongPtrW(m_hwnd, GWL_STYLE);
    if (style & WS_POPUP)
        return;
    const LONG_PTR resizeStyle = WS_THICKFRAME | WS_MAXIMIZEBOX;
    const LONG_PTR nextStyle = resizable ? (style | resizeStyle) : (style & ~resizeStyle);
    if (nextStyle == style)
        return;

    SetWindowLongPtrW(m_hwnd, GWL_STYLE, nextStyle);
    if (!m_decorated)
    {
        // No OS frame: the window rect already is the client rect.
        SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        return;
    }
    RECT client{};
    GetClientRect(m_hwnd, &client);
    RECT frame{0, 0, client.right, client.bottom};
    const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE));
    AdjustWindowRectEx(&frame, static_cast<DWORD>(nextStyle), FALSE, exStyle);
    SetWindowPos(m_hwnd, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}
void Win32Window::Maximize() { if (m_hwnd) ShowWindow(m_hwnd, SW_MAXIMIZE); }
void Win32Window::Minimize() { if (m_hwnd) ShowWindow(m_hwnd, SW_MINIMIZE); }
void Win32Window::Restore() { if (m_hwnd) ShowWindow(m_hwnd, SW_RESTORE); }
bool Win32Window::IsWindowMaximized() const { return m_hwnd && IsZoomed(m_hwnd); }

void Win32Window::SetDecorated(bool decorated)
{
    if (!m_hwnd || decorated == m_decorated)
        return;
    // Borderless/fullscreen windows stay frameless.
    if (GetWindowLongPtrW(m_hwnd, GWL_STYLE) & WS_POPUP)
        return;

    // Only the non-client area changes (WM_NCCALCSIZE); keep the client size.
    if (IsZoomed(m_hwnd) || IsIconic(m_hwnd))
        ShowWindow(m_hwnd, SW_RESTORE);
    RECT client{};
    GetClientRect(m_hwnd, &client);
    POINT origin{0, 0};
    ClientToScreen(m_hwnd, &origin);
    RECT frame{origin.x, origin.y, origin.x + client.right, origin.y + client.bottom};
    if (decorated)
        AdjustWindowRectEx(&frame, static_cast<DWORD>(GetWindowLongPtrW(m_hwnd, GWL_STYLE)), FALSE,
                           static_cast<DWORD>(GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE)));
    m_decorated = decorated;
    m_captionArea = {};
    const MARGINS shadow{0, 0, 0, decorated ? 0 : 1};
    DwmExtendFrameIntoClientArea(m_hwnd, &shadow);
    SetWindowPos(m_hwnd, nullptr, frame.left, frame.top, frame.right - frame.left, frame.bottom - frame.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void Win32Window::SetCaptionArea(int32_t x, int32_t y, int32_t width, int32_t height)
{
    if (width <= 0 || height <= 0)
        m_captionArea = {};
    else
        m_captionArea = {x, y, x + width, y + height};
}
void Win32Window::SetTitle(const char* title) { m_title = title ? title : ""; if (m_hwnd) { const auto w = WidenUtf8(m_title.c_str()); SetWindowTextW(m_hwnd, w.c_str()); } }
NativeWindowHandle Win32Window::GetNativeWindowHandle() const
{
    return { NativeWindowBackend::Win32, m_hwnd, nullptr };
}
uint32_t Win32Window::GetWidth() const { return m_width; }
uint32_t Win32Window::GetHeight() const { return m_height; }
const char* Win32Window::GetBackendName() const { return "Win32Window"; }

namespace {

// Exact refresh rate of a monitor (e.g. 59.94 or 143.998 Hz) from its active
// display path; EnumDisplaySettings only reports whole hertz.
double QueryMonitorRefreshRate(HMONITOR monitor)
{
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info))
        return 0.0;

    UINT32 pathCount = 0u, modeCount = 0u;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) == ERROR_SUCCESS)
    {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(),
                               &modeCount, modes.data(), nullptr) == ERROR_SUCCESS)
        {
            for (UINT32 i = 0u; i < pathCount; ++i)
            {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
                source.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                source.header.size      = sizeof(source);
                source.header.adapterId = paths[i].sourceInfo.adapterId;
                source.header.id        = paths[i].sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
                    wcscmp(source.viewGdiDeviceName, info.szDevice) != 0)
                    continue;
                const DISPLAYCONFIG_RATIONAL rate = paths[i].targetInfo.refreshRate;
                if (rate.Numerator != 0u && rate.Denominator != 0u)
                    return static_cast<double>(rate.Numerator) / static_cast<double>(rate.Denominator);
            }
        }
    }

    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1u)
        return static_cast<double>(mode.dmDisplayFrequency);
    return 0.0;
}

} // namespace

double Win32Window::GetRefreshRateHz() const
{
    if (!m_hwnd)
        return 0.0;
    // Re-read when the window moves to another monitor and once per second
    // (display settings can change while running).
    const HMONITOR monitor = MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST);
    const ULONGLONG now = GetTickCount64();
    if (monitor != m_refreshMonitor || now - m_refreshQueriedMs >= 1000u)
    {
        m_refreshMonitor   = monitor;
        m_refreshQueriedMs = now;
        m_refreshHz        = QueryMonitorRefreshRate(monitor);
    }
    return m_refreshHz;
}

std::vector<std::filesystem::path> Win32Window::ConsumeDroppedFiles()
{
    std::vector<std::filesystem::path> out;
    out.swap(m_droppedFiles);
    return out;
}

LRESULT CALLBACK Win32Window::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    auto* self = reinterpret_cast<Win32Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self) {
        switch (msg) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (self->m_input) self->m_input->PostKeyEvent(VkToKey(wParam, lParam), true, (lParam & (1u << 30)) != 0);
            return 0;
        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (self->m_input) self->m_input->PostKeyEvent(VkToKey(wParam, lParam), false, false);
            return 0;
        case WM_CHAR:
            if (self->m_input) self->m_input->PostCharacter(static_cast<wchar_t>(wParam));
            return 0;
        case WM_MOUSEMOVE:
            if (self->m_input) self->m_input->PostMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
            if (self->m_input) self->m_input->PostMouseButton(ToMouseButton(msg), true, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;
        case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
            if (self->m_input) self->m_input->PostMouseButton(ToMouseButton(msg), false, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            return 0;
        case WM_MOUSEWHEEL:
            if (self->m_input) self->m_input->PostMouseScroll(static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / 120.0f);
            return 0;
        case WM_DROPFILES:
        {
            HDROP drop = reinterpret_cast<HDROP>(wParam);
            const UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0u);
            for (UINT i = 0u; i < count; ++i)
            {
                const UINT len = DragQueryFileW(drop, i, nullptr, 0u);
                if (len == 0u)
                    continue;

                std::wstring wide(static_cast<size_t>(len) + 1u, L'\0');
                DragQueryFileW(drop, i, wide.data(), len + 1u);
                if (!wide.empty() && wide.back() == L'\0')
                    wide.pop_back();

                const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
                if (bytes <= 0)
                    continue;

                std::string utf8(static_cast<size_t>(bytes), '\0');
                WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, utf8.data(), bytes, nullptr, nullptr);
                if (!utf8.empty() && utf8.back() == '\0')
                    utf8.pop_back();
                self->m_droppedFiles.emplace_back(PathFromUtf8(utf8));
            }
            DragFinish(drop);
            return 0;
        }
        case WM_SIZE:
            self->m_width = static_cast<uint32_t>(LOWORD(lParam));
            self->m_height = static_cast<uint32_t>(HIWORD(lParam));
            self->m_resizePending = true;
            return 0;
        case WM_NCCALCSIZE:
            if (wParam && !self->m_decorated)
            {
                // Whole window is client area. Maximized windows overhang the
                // monitor by the frame size, so clamp to the work area then.
                if (IsZoomed(hwnd))
                {
                    // Pick the monitor from the proposed window rect, not from
                    // the window: while it is restored from minimized it still
                    // sits at (-32000,-32000), and the nearest monitor to that
                    // is the leftmost one, which puts the client area outside
                    // the window on a multi-monitor setup.
                    RECT& proposed = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam)->rgrc[0];
                    MONITORINFO mi{}; mi.cbSize = sizeof(mi);
                    if (GetMonitorInfoW(MonitorFromRect(&proposed, MONITOR_DEFAULTTONEAREST), &mi))
                        proposed = mi.rcWork;
                }
                return 0;
            }
            break;
        case WM_NCACTIVATE:
            // Keep Windows from painting a classic caption on (de)activation.
            if (!self->m_decorated)
                return DefWindowProcW(hwnd, msg, wParam, -1);
            break;
        case WM_NCHITTEST:
            if (!self->m_decorated)
            {
                POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd, &point);
                RECT client{};
                GetClientRect(hwnd, &client);
                if ((GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME) && !IsZoomed(hwnd))
                {
                    const int border = MulDiv(6, static_cast<int>(GetDpiForWindow(hwnd)), 96);
                    const bool left = point.x < border;
                    const bool right = point.x >= client.right - border;
                    const bool top = point.y < border;
                    const bool bottom = point.y >= client.bottom - border;
                    if (top && left) return HTTOPLEFT;
                    if (top && right) return HTTOPRIGHT;
                    if (bottom && left) return HTBOTTOMLEFT;
                    if (bottom && right) return HTBOTTOMRIGHT;
                    if (left) return HTLEFT;
                    if (right) return HTRIGHT;
                    if (top) return HTTOP;
                    if (bottom) return HTBOTTOM;
                }
                if (self->m_captionArea.right > self->m_captionArea.left &&
                    PtInRect(&self->m_captionArea, point))
                    return HTCAPTION;
                return HTCLIENT;
            }
            break;
        case WM_DPICHANGED: {
            // Per-Monitor-V2: Windows schlaegt beim Wechsel auf einen Monitor mit
            // anderer Skalierung eine passende Fenstergroesse vor.
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            Debug::LogVerbose("Win32Window::WndProc: WM_PAINT hwnd=%p", static_cast<void*>(hwnd));
            return 0;
        }
        case WM_ERASEBKGND:
            Debug::LogVerbose("Win32Window::WndProc: WM_ERASEBKGND hwnd=%p", static_cast<void*>(hwnd));
            return 1;
        case WM_CLOSE:
            self->m_closeReq = true;
            self->m_open = false;
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default: break;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

#endif

} // namespace engine::platform::win32
