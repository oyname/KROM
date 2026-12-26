#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace engine::platform {

enum class WindowMode
{
    Windowed,           // normales Fenster, optional resizable
    Maximized,          // normales Fenster, beim Start maximiert (passt sich dem Monitor an)
    BorderlessWindowed, // rahmenloses Fenster in Desktop-Auflösung
    Fullscreen,         // exklusives Fullscreen
};

// How finished frames reach the screen.
enum class PresentMode : uint8_t
{
    VSync,        // shown at the next refresh after the frame is done
    SmoothVSync,  // VSync, and every frame stays the same number of refreshes on
                  // screen (frame pacing: even frame times, e.g. 72 instead of
                  // alternating 144/48 fps when a frame needs a bit more than one refresh)
    Unlimited,    // no wait for the display: as many frames as CPU and GPU allow
};
inline constexpr int kPresentModeCount = 3;

[[nodiscard]] constexpr bool IsVSync(PresentMode mode) noexcept { return mode != PresentMode::Unlimited; }

enum class NativeWindowBackend : uint8_t
{
    None,
    Win32,
    GLFW,
    WebCanvas,
};

// Typed window interop contract. `native` is the operating-system handle
// (for example HWND); `toolkit` is the owning toolkit handle when applicable
// (for example GLFWwindow*). Renderer backends must inspect `backend` instead
// of guessing the pointee type of a void pointer.
struct NativeWindowHandle
{
    NativeWindowBackend backend = NativeWindowBackend::None;
    void* native = nullptr;
    void* toolkit = nullptr;

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return native != nullptr || toolkit != nullptr;
    }
};

// A monitor in virtual-desktop coordinates (physical pixels on Win32).
// `work*` is the usable area without taskbars/docks.
struct MonitorRect
{
    int32_t  x = 0;
    int32_t  y = 0;
    uint32_t width = 0u;
    uint32_t height = 0u;
    int32_t  workX = 0;
    int32_t  workY = 0;
    uint32_t workWidth = 0u;
    uint32_t workHeight = 0u;

    [[nodiscard]] bool IsValid() const noexcept { return width > 0u && height > 0u; }
};

struct WindowDesc
{
    uint32_t   width      = 1280u;
    uint32_t   height     = 720u;
    bool       visible    = true;
    bool       resizable  = true;
    // false: Windowed/Maximized window without the OS frame and title bar. The
    // application draws its own and marks the drag region with SetCaptionArea.
    // Platforms that cannot move such a window keep their frame (IsDecorated()).
    bool       decorated  = true;
    WindowMode windowMode = WindowMode::Windowed;
    uint32_t framebufferWidth = 1280u;
    uint32_t framebufferHeight = 720u;
    std::string title = "KROM Engine";

    // Monitor to open the window on. Invalid (default): the platform decides
    // (fullscreen uses the primary monitor). Windowed windows are centered in its
    // work area and shrunk to fit; borderless and fullscreen cover it.
    MonitorRect monitor{};

    PresentMode presentMode = PresentMode::SmoothVSync;
};

struct WindowEventState
{
    bool quitRequested = false;
    bool resized = false;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t framebufferWidth = 0u;
    uint32_t framebufferHeight = 0u;
};

class IInput;

class IWindow
{
public:
    virtual ~IWindow() = default;

    virtual bool Create(const WindowDesc& desc) = 0;
    virtual void Destroy() = 0;
    virtual WindowEventState PumpEvents(IInput& input) = 0;

    [[nodiscard]] virtual bool IsOpen() const = 0;
    [[nodiscard]] virtual bool ShouldClose() const { return !IsOpen(); }
    virtual void RequestClose() = 0;
    virtual void Resize(uint32_t width, uint32_t height) = 0;
    virtual void SetResizable(bool resizable) { (void)resizable; }
    virtual void Maximize() {}
    virtual void Minimize() {}
    virtual void Restore() {}
    [[nodiscard]] virtual bool IsWindowMaximized() const { return false; }
    virtual void SetDecorated(bool decorated) { (void)decorated; }
    [[nodiscard]] virtual bool IsDecorated() const { return true; }
    // Undecorated windows only: client rectangle in pixels that moves the window
    // like a title bar (drag, double-click maximizes, snapping). Zero size clears it.
    virtual void SetCaptionArea(int32_t x, int32_t y, int32_t width, int32_t height)
    {
        (void)x; (void)y; (void)width; (void)height;
    }
    virtual void SetTitle(const char* title) { (void)title; }

    [[nodiscard]] virtual NativeWindowHandle GetNativeWindowHandle() const = 0;
    [[nodiscard]] virtual uint32_t GetWidth() const = 0;
    [[nodiscard]] virtual uint32_t GetHeight() const = 0;
    [[nodiscard]] virtual uint32_t GetFramebufferWidth() const { return GetWidth(); }
    [[nodiscard]] virtual uint32_t GetFramebufferHeight() const { return GetHeight(); }
    [[nodiscard]] virtual float GetDPIScale() const { return 1.0f; }
    // Refresh rate of the monitor the window is on (Hz, e.g. 143.998); 0 = unknown.
    [[nodiscard]] virtual double GetRefreshRateHz() const { return 0.0; }
    [[nodiscard]] virtual const char* GetBackendName() const = 0;
    virtual std::vector<std::filesystem::path> ConsumeDroppedFiles() { return {}; }
};

class HeadlessWindow final : public IWindow
{
public:
    bool Create(const WindowDesc& desc) override;
    void Destroy() override;
    WindowEventState PumpEvents(IInput& input) override;

    [[nodiscard]] bool IsOpen() const override { return m_open; }
    [[nodiscard]] bool ShouldClose() const override { return !m_open || m_quitRequested; }
    void RequestClose() override { m_quitRequested = true; }
    void Resize(uint32_t width, uint32_t height) override;
    void SetTitle(const char* title) override;

    [[nodiscard]] NativeWindowHandle GetNativeWindowHandle() const override { return {}; }
    [[nodiscard]] uint32_t GetWidth() const override { return m_width; }
    [[nodiscard]] uint32_t GetHeight() const override { return m_height; }
    [[nodiscard]] uint32_t GetFramebufferWidth() const override { return m_fbWidth; }
    [[nodiscard]] uint32_t GetFramebufferHeight() const override { return m_fbHeight; }
    [[nodiscard]] float GetDPIScale() const override { return 1.0f; }
    [[nodiscard]] const char* GetBackendName() const override { return "HeadlessWindow"; }
    std::vector<std::filesystem::path> ConsumeDroppedFiles() override { return {}; }

private:
    bool m_open = false;
    bool m_quitRequested = false;
    bool m_resizePending = false;
    uint32_t m_width = 0u;
    uint32_t m_height = 0u;
    uint32_t m_fbWidth = 0u;
    uint32_t m_fbHeight = 0u;
    std::string m_title;
};

std::unique_ptr<IWindow> CreateHeadlessWindow();

} // namespace engine::platform
