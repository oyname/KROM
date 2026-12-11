#pragma once

#include "platform/Win32Platform.hpp"
#include "platform/PlatformInput.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#   define WIN32_LEAN_AND_MEAN
#   define NOMINMAX
#   include <windows.h>
#   include <windowsx.h>
#   ifdef CreateWindow
#       undef CreateWindow
#   endif
#   ifdef CreateWindowEx
#       undef CreateWindowEx
#   endif
#   ifdef CreateMutex
#       undef CreateMutex
#   endif
#endif

namespace engine::platform::win32 {

#ifdef _WIN32

class Win32Input final : public StandardInput
{
public:
    void BeginFrame() override;
    void SetCursorMode(bool captured, bool hidden) override;
    MousePosition GetMousePosition() const override;
    bool PollEvent(InputEvent& out) override;
    bool GamepadDown(GamepadButton button) const override;

    void AttachWindow(HWND hwnd) { m_hwnd = hwnd; }
    void PostKeyEvent(Key key, bool pressed, bool repeat);
    // One UTF-16 unit of WM_CHAR; pairs are joined.
    void PostCharacter(wchar_t unit);
    [[nodiscard]] std::string ClipboardText() const override;
    void SetClipboardText(std::string_view utf8) const override;

    void PostMouseMove(int32_t x, int32_t y);
    void PostMouseButton(MouseButton btn, bool pressed, int32_t x, int32_t y);
    void PostMouseScroll(float delta);

private:
    mutable std::mutex m_mutex;
    std::queue<InputEvent> m_queue;
    HWND m_hwnd = nullptr;
    int32_t m_lastX = 0;
    int32_t m_lastY = 0;
    wchar_t m_highSurrogate = 0;
    uint32_t m_frame = 0u;
    uint16_t m_padButtons = 0u;                // of all gamepads, read once per frame
    std::array<bool, 4> m_padConnected{};
};

class Win32Mutex final : public IMutex
{
public:
    Win32Mutex();
    ~Win32Mutex() override;
    void Lock() override;
    void Unlock() override;
    bool TryLock() override;
private:
    CRITICAL_SECTION m_cs;
};

class Win32Thread final : public IThread
{
public:
    ~Win32Thread() override;
    void Start(const std::function<void()>& fn) override;
    void Join() override;
    void SetPriority(ThreadPriority p) override;
    void SetAffinity(const ThreadAffinity& a) override;
    void SetName(const char* name) override;
    bool IsRunning() const override;
private:
    std::thread m_thread;
    std::atomic<bool> m_running{false};
};

class Win32ThreadFactory final : public IThreadFactory
{
public:
    IThread* CreateThread() override;
    void DestroyThread(IThread* t) override;
    int GetHardwareConcurrency() const override;
    void SleepMs(int ms) const override;
    IMutex* CreateMutex() override;
};

class Win32Window final : public IWindow
{
public:
    bool Create(const WindowDesc& desc) override;
    void AttachInput(Win32Input* input) { m_input = input; if (m_input && m_hwnd) m_input->AttachWindow(m_hwnd); }
    void Destroy() override;
    WindowEventState PumpEvents(IInput& input) override;
    bool IsOpen() const override;
    void RequestClose() override;
    void Resize(uint32_t w, uint32_t h) override;
    void SetResizable(bool resizable) override;
    void Maximize() override;
    void Minimize() override;
    void Restore() override;
    bool IsWindowMaximized() const override;
    void SetDecorated(bool decorated) override;
    bool IsDecorated() const override { return m_decorated; }
    void SetCaptionArea(int32_t x, int32_t y, int32_t width, int32_t height) override;
    void SetTitle(const char* title) override;
    NativeWindowHandle GetNativeWindowHandle() const override;
    uint32_t GetWidth() const override;
    uint32_t GetHeight() const override;
    double GetRefreshRateHz() const override;
    const char* GetBackendName() const override;
    std::vector<std::filesystem::path> ConsumeDroppedFiles() override;

    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    static void RegisterClassOnce();

private:
    HWND m_hwnd = nullptr;
    uint32_t m_width = 0u;
    uint32_t m_height = 0u;
    bool m_open = false;
    bool m_closeReq = false;
    bool m_resizePending = false;
    bool m_resizable = true;
    bool m_decorated = true;
    RECT m_captionArea{};
    std::string m_title;
    Win32Input* m_input = nullptr;
    std::vector<std::filesystem::path> m_droppedFiles;
    // Refresh rate cache: the query is not free, the monitor rarely changes.
    mutable HMONITOR m_refreshMonitor = nullptr;
    mutable double m_refreshHz = 0.0;
    mutable ULONGLONG m_refreshQueriedMs = 0u;
};

#endif

} // namespace engine::platform::win32
