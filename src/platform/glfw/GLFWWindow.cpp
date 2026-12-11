#include "GLFWInternal.hpp"
#include "core/PathUtf8.hpp"

#include <algorithm>
#include <cassert>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

namespace engine::platform {

namespace {

Key TranslateKey(int key)
{
    switch (key)
    {
    case GLFW_KEY_ESCAPE: return Key::Escape;
    case GLFW_KEY_SPACE: return Key::Space;
    case GLFW_KEY_ENTER: return Key::Enter;
    case GLFW_KEY_KP_ENTER: return Key::Enter;
    case GLFW_KEY_TAB: return Key::Tab;
    case GLFW_KEY_BACKSPACE: return Key::Backspace;
    case GLFW_KEY_LEFT_SHIFT: return Key::LeftShift;
    case GLFW_KEY_RIGHT_SHIFT: return Key::RightShift;
    case GLFW_KEY_LEFT_CONTROL: return Key::LeftCtrl;
    case GLFW_KEY_RIGHT_CONTROL: return Key::RightCtrl;
    case GLFW_KEY_LEFT_ALT: return Key::LeftAlt;
    case GLFW_KEY_RIGHT_ALT: return Key::RightAlt;
    case GLFW_KEY_LEFT: return Key::Left;
    case GLFW_KEY_RIGHT: return Key::Right;
    case GLFW_KEY_UP: return Key::Up;
    case GLFW_KEY_DOWN: return Key::Down;
    case GLFW_KEY_HOME: return Key::Home;
    case GLFW_KEY_END: return Key::End;
    case GLFW_KEY_PAGE_UP: return Key::PageUp;
    case GLFW_KEY_PAGE_DOWN: return Key::PageDown;
    case GLFW_KEY_INSERT: return Key::Insert;
    case GLFW_KEY_DELETE: return Key::Delete;
    case GLFW_KEY_KP_ADD: return Key::Plus;
    case GLFW_KEY_EQUAL: return Key::Equals;
    case GLFW_KEY_KP_EQUAL: return Key::Equals;
    case GLFW_KEY_MINUS: return Key::Minus;
    case GLFW_KEY_KP_SUBTRACT: return Key::Minus;
    case GLFW_KEY_F1: return Key::F1;
    case GLFW_KEY_F2: return Key::F2;
    case GLFW_KEY_F3: return Key::F3;
    case GLFW_KEY_F4: return Key::F4;
    case GLFW_KEY_F5: return Key::F5;
    case GLFW_KEY_F6: return Key::F6;
    case GLFW_KEY_F7: return Key::F7;
    case GLFW_KEY_F8: return Key::F8;
    case GLFW_KEY_F9: return Key::F9;
    case GLFW_KEY_F10: return Key::F10;
    case GLFW_KEY_F11: return Key::F11;
    case GLFW_KEY_F12: return Key::F12;
    default: break;
    }

    if (key >= GLFW_KEY_A && key <= GLFW_KEY_Z)
        return static_cast<Key>(static_cast<uint16_t>(Key::A) + static_cast<uint16_t>(key - GLFW_KEY_A));
    if (key >= GLFW_KEY_0 && key <= GLFW_KEY_9)
        return static_cast<Key>(static_cast<uint16_t>(Key::Num0) + static_cast<uint16_t>(key - GLFW_KEY_0));

    return Key::Unknown;
}

MouseButton TranslateMouseButton(int button)
{
    switch (button)
    {
    case GLFW_MOUSE_BUTTON_LEFT: return MouseButton::Left;
    case GLFW_MOUSE_BUTTON_RIGHT: return MouseButton::Right;
    case GLFW_MOUSE_BUTTON_MIDDLE: return MouseButton::Middle;
    case GLFW_MOUSE_BUTTON_4: return MouseButton::X1;
    case GLFW_MOUSE_BUTTON_5: return MouseButton::X2;
    default: return MouseButton::Left;
    }
}

float ComputeDPIScale(GLFWwindow* handle, int width, int fbWidth)
{
    if (width <= 0)
        return 1.0f;

#if defined(__APPLE__)
    return static_cast<float>(fbWidth) / static_cast<float>(width);
#else
    float xscale = 1.0f;
    float yscale = 1.0f;
    glfwGetWindowContentScale(handle, &xscale, &yscale);
    return xscale > 0.0f ? xscale : 1.0f;
#endif
}

} // namespace

GLFWWindow::GLFWWindow(GLFWInput& input)
    : m_input(input)
{
}

GLFWWindow::~GLFWWindow()
{
    Destroy();
}

bool GLFWWindow::Create(const WindowDesc& desc)
{
    glfwDefaultWindowHints();

    // The renderer backends (Vulkan) create their own surface; no GL context.
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, desc.visible ? GLFW_TRUE : GLFW_FALSE);
    glfwWindowHint(GLFW_RESIZABLE, desc.resizable ? GLFW_TRUE : GLFW_FALSE);
    glfwWindowHint(GLFW_DECORATED, desc.windowMode == WindowMode::BorderlessWindowed ? GLFW_FALSE : GLFW_TRUE);
#if defined(__APPLE__)
    glfwWindowHint(GLFW_COCOA_RETINA_FRAMEBUFFER, GLFW_TRUE);
#endif

    const MonitorRect& target = desc.monitor;
    const bool placeOnTarget = target.IsValid() && desc.windowMode != WindowMode::Fullscreen;
    if (placeOnTarget)
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE); // shown after positioning

    GLFWmonitor* monitor = nullptr;
    int w = static_cast<int>(desc.width);
    int h = static_cast<int>(desc.height);
    if (desc.windowMode == WindowMode::Fullscreen)
    {
        monitor = glfwGetPrimaryMonitor();
        if (target.IsValid())
        {
            // Fullscreen on the GLFW monitor whose origin matches the target.
            int count = 0;
            GLFWmonitor** monitors = glfwGetMonitors(&count);
            for (int i = 0; i < count; ++i)
            {
                int mx = 0, my = 0;
                glfwGetMonitorPos(monitors[i], &mx, &my);
                if (mx == target.x && my == target.y)
                {
                    monitor = monitors[i];
                    break;
                }
            }
        }
        const GLFWvidmode* mode = glfwGetVideoMode(monitor);
        if (mode) { w = mode->width; h = mode->height; }
    }
    else if (placeOnTarget)
    {
        const uint32_t areaW = desc.windowMode == WindowMode::BorderlessWindowed ? target.width : target.workWidth;
        const uint32_t areaH = desc.windowMode == WindowMode::BorderlessWindowed ? target.height : target.workHeight;
        w = std::min(w, static_cast<int>(areaW));
        h = std::min(h, static_cast<int>(areaH));
    }
    m_handle = glfwCreateWindow(w, h, desc.title.c_str(), monitor, nullptr);
    if (!m_handle)
        return false;

    if (placeOnTarget)
    {
        if (desc.windowMode == WindowMode::BorderlessWindowed)
        {
            glfwSetWindowPos(m_handle, target.x, target.y);
        }
        else
        {
            // Center the outer window (client + frame) in the work area; shrink
            // the client when the frame would push it past the work area.
            int left = 0, top = 0, right = 0, bottom = 0;
            glfwGetWindowFrameSize(m_handle, &left, &top, &right, &bottom);
            const int workW = static_cast<int>(target.workWidth);
            const int workH = static_cast<int>(target.workHeight);
            const int clientW = std::max(1, std::min(w, workW - left - right));
            const int clientH = std::max(1, std::min(h, workH - top - bottom));
            if (clientW != w || clientH != h)
                glfwSetWindowSize(m_handle, clientW, clientH);
            const int outerW = clientW + left + right;
            const int outerH = clientH + top + bottom;
            glfwSetWindowPos(m_handle,
                             target.workX + (workW - outerW) / 2 + left,
                             target.workY + (workH - outerH) / 2 + top);
        }
        if (desc.windowMode == WindowMode::Maximized)
            glfwMaximizeWindow(m_handle);
        if (desc.visible)
            glfwShowWindow(m_handle);
    }

    m_title = desc.title;
    glfwSetWindowUserPointer(m_handle, this);
    m_input.AttachWindow(m_handle);

    glfwGetWindowSize(m_handle, reinterpret_cast<int*>(&m_width), reinterpret_cast<int*>(&m_height));
    glfwGetFramebufferSize(m_handle, reinterpret_cast<int*>(&m_fbWidth), reinterpret_cast<int*>(&m_fbHeight));
    m_dpiScale = ComputeDPIScale(m_handle, static_cast<int>(m_width), static_cast<int>(m_fbWidth));

    glfwSetFramebufferSizeCallback(m_handle, [](GLFWwindow* window, int w, int h) {
        auto* self = static_cast<GLFWWindow*>(glfwGetWindowUserPointer(window));
        if (self)
            self->HandleFramebufferResize(w, h);
    });
    glfwSetWindowSizeCallback(m_handle, [](GLFWwindow* window, int w, int h) {
        auto* self = static_cast<GLFWWindow*>(glfwGetWindowUserPointer(window));
        if (self)
            self->HandleWindowResize(w, h);
    });
    glfwSetKeyCallback(m_handle, [](GLFWwindow* window, int key, int, int action, int) {
        auto* self = static_cast<GLFWWindow*>(glfwGetWindowUserPointer(window));
        if (!self)
            return;
        const bool pressed = action != GLFW_RELEASE;
        self->m_input.OnKeyEvent(InputKeyEvent{TranslateKey(key), pressed, action == GLFW_REPEAT});
    });
    glfwSetCharCallback(m_handle, [](GLFWwindow* window, unsigned int codepoint) {
        if (auto* self = static_cast<GLFWWindow*>(glfwGetWindowUserPointer(window)))
            self->m_input.OnCharacter(codepoint);
    });
    glfwSetCursorPosCallback(m_handle, [](GLFWwindow* window, double x, double y) {
        auto* self = static_cast<GLFWWindow*>(glfwGetWindowUserPointer(window));
        if (!self)
            return;
        const int32_t xi = static_cast<int32_t>(x);
        const int32_t yi = static_cast<int32_t>(y);
        const int32_t dx = xi - self->m_input.MouseX();
        const int32_t dy = yi - self->m_input.MouseY();
        self->m_input.OnMouseMoveEvent(InputMouseMoveEvent{xi, yi, dx, dy});
    });
    glfwSetMouseButtonCallback(m_handle, [](GLFWwindow* window, int button, int action, int) {
        auto* self = static_cast<GLFWWindow*>(glfwGetWindowUserPointer(window));
        if (!self)
            return;
        double x = 0.0;
        double y = 0.0;
        glfwGetCursorPos(window, &x, &y);
        self->m_input.OnMouseButtonEvent(InputMouseButtonEvent{
            TranslateMouseButton(button),
            action == GLFW_PRESS,
            static_cast<int32_t>(x),
            static_cast<int32_t>(y)
        });
    });
    glfwSetScrollCallback(m_handle, [](GLFWwindow* window, double, double yoffset) {
        auto* self = static_cast<GLFWWindow*>(glfwGetWindowUserPointer(window));
        if (!self)
            return;
        self->m_input.OnMouseScrollEvent(InputMouseScrollEvent{static_cast<float>(yoffset)});
    });
    glfwSetDropCallback(m_handle, [](GLFWwindow* window, int pathCount, const char** paths) {
        auto* self = static_cast<GLFWWindow*>(glfwGetWindowUserPointer(window));
        if (!self || !paths)
            return;
        for (int i = 0; i < pathCount; ++i)
        {
            if (paths[i] && paths[i][0] != '\0')
                self->m_droppedFiles.emplace_back(PathFromUtf8(paths[i]));
        }
    });

    return true;
}

void GLFWWindow::Destroy()
{
    if (m_handle)
    {
        glfwDestroyWindow(m_handle);
        m_handle = nullptr;
    }
}

WindowEventState GLFWWindow::PumpEvents(IInput& input)
{
    (void)input;
    const WindowEventState state{
        .quitRequested = ShouldClose(),
        .resized = m_resizePending,
        .width = m_width,
        .height = m_height,
        .framebufferWidth = m_fbWidth,
        .framebufferHeight = m_fbHeight
    };
    m_resizePending = false;
    return state;
}

bool GLFWWindow::IsOpen() const
{
    return m_handle != nullptr;
}

bool GLFWWindow::ShouldClose() const
{
    return m_handle == nullptr || glfwWindowShouldClose(m_handle) != 0;
}

void GLFWWindow::RequestClose()
{
    if (m_handle)
        glfwSetWindowShouldClose(m_handle, GLFW_TRUE);
}

void GLFWWindow::Maximize()
{
    if (m_handle) glfwMaximizeWindow(m_handle);
}

void GLFWWindow::SetResizable(bool resizable)
{
    if (m_handle)
        glfwSetWindowAttrib(m_handle, GLFW_RESIZABLE, resizable ? GLFW_TRUE : GLFW_FALSE);
}

void GLFWWindow::Resize(uint32_t width, uint32_t height)
{
    if (m_handle)
        glfwSetWindowSize(m_handle, static_cast<int>(width), static_cast<int>(height));
}

void GLFWWindow::SetTitle(const char* title)
{
    m_title = title ? title : "";
    if (m_handle)
        glfwSetWindowTitle(m_handle, m_title.c_str());
}


NativeWindowHandle GLFWWindow::GetNativeWindowHandle() const
{
    if (!m_handle)
        return {};

    NativeWindowHandle result{};
    result.backend = NativeWindowBackend::GLFW;
    result.toolkit = static_cast<void*>(m_handle);
    // Keep the OS handle opaque. Asking GLFW to create graphics surfaces avoids
    // baking X11/Wayland/Cocoa selection into KROM's public window contract.
    return result;
}

std::vector<std::filesystem::path> GLFWWindow::ConsumeDroppedFiles()
{
    std::vector<std::filesystem::path> out;
    out.swap(m_droppedFiles);
    return out;
}

void GLFWWindow::HandleFramebufferResize(int w, int h)
{
    m_fbWidth = static_cast<uint32_t>(w);
    m_fbHeight = static_cast<uint32_t>(h);
    m_dpiScale = ComputeDPIScale(m_handle, static_cast<int>(m_width), w);
    m_resizePending = true;
}

void GLFWWindow::HandleWindowResize(int w, int h)
{
    m_width = static_cast<uint32_t>(w);
    m_height = static_cast<uint32_t>(h);
    m_dpiScale = ComputeDPIScale(m_handle, w, static_cast<int>(m_fbWidth));
    m_resizePending = true;
}


// Refresh rate of the monitor under the window centre (GLFW reports whole hertz).
double GLFWWindow::GetRefreshRateHz() const
{
    if (!m_handle)
        return 0.0;
    int wx = 0, wy = 0, ww = 0, wh = 0;
    glfwGetWindowPos(m_handle, &wx, &wy);
    glfwGetWindowSize(m_handle, &ww, &wh);
    const int cx = wx + ww / 2, cy = wy + wh / 2;
    int count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&count);
    GLFWmonitor* best = glfwGetPrimaryMonitor();
    for (int i = 0; i < count; ++i)
    {
        int mx = 0, my = 0;
        glfwGetMonitorPos(monitors[i], &mx, &my);
        const GLFWvidmode* mode = glfwGetVideoMode(monitors[i]);
        if (mode && cx >= mx && cx < mx + mode->width && cy >= my && cy < my + mode->height)
        {
            best = monitors[i];
            break;
        }
    }
    const GLFWvidmode* mode = best ? glfwGetVideoMode(best) : nullptr;
    return (mode && mode->refreshRate > 1) ? static_cast<double>(mode->refreshRate) : 0.0;
}

} // namespace engine::platform
