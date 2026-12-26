#pragma once
#include "platform/IPlatform.hpp"
#include "platform/PlatformInput.hpp"
#include "platform/IWindow.hpp"
#include <emscripten/html5.h>
#include <functional>
#include <algorithm>
#include "platform/ITouchInput.hpp"
#include <emscripten.h>
#include <vector>

namespace engine::platform
{
class WebPlatform final : public IPlatform, public IWindow
{
    struct WebInput final : StandardInput, ITouchInput
    {
        std::vector<TouchPoint> contacts;
        std::span<const TouchPoint> Contacts() const override { return contacts; }
    } input;
    bool open{};
    uint32_t width{}, height{};
    std::vector<std::function<void()>> pending;
    static Key Translate(std::string_view code)
    {
        if (code.size() == 4 && code.starts_with("Key"))
            return Key(int(Key::A) + code[3] - 'A');
        if (code.size() == 6 && code.starts_with("Digit"))
            return Key(int(Key::Num0) + code[5] - '0');
        static constexpr std::pair<std::string_view, Key> keys[]{{"Space", Key::Space},
                                                                 {"Escape", Key::Escape},
                                                                 {"Enter", Key::Enter},
                                                                 {"ArrowLeft", Key::Left},
                                                                 {"ArrowRight", Key::Right},
                                                                 {"ArrowUp", Key::Up},
                                                                 {"ArrowDown", Key::Down},
                                                                 {"ShiftLeft", Key::LeftShift},
                                                                 {"ControlLeft", Key::LeftCtrl},
                                                                 {"Backspace", Key::Backspace},
                                                                 {"Tab", Key::Tab}};
        for (auto [name, key] : keys)
            if (code == name)
                return key;
        return Key::Unknown;
    }
    static bool Keyboard(int type, const EmscriptenKeyboardEvent *e, void *data)
    {
        auto &self = *static_cast<WebPlatform *>(data);
        auto key = Translate(e->code);
        if (key == Key::Unknown || e->metaKey || e->ctrlKey)
            return false;
        InputKeyEvent ev{key, type == EMSCRIPTEN_EVENT_KEYDOWN, bool(e->repeat)};
        self.pending.push_back([&self, ev] { self.input.OnKeyEvent(ev); });
        return true;
    }

  public:
    void Pointer(int id, int phase, int x, int y, int button)
    {
        pending.push_back([=, this] {
            if (id != 0)
            {
                auto &contacts = input.contacts;
                auto it = std::find_if(contacts.begin(), contacts.end(), [id](TouchPoint p) { return p.id == id; });
                if (phase == 0)
                {
                    if (it != contacts.end())
                        contacts.erase(it);
                }
                else if (it != contacts.end())
                    *it = {id, x, y};
                else if (phase == 1)
                    contacts.push_back({id, x, y});
                if (phase == 1 && !primary)
                    primary = id;
                if (id != primary)
                    return;
                if (phase == 0)
                    primary = 0;
            }
            input.OnMouseMoveEvent({x, y, x - lastX, y - lastY});
            lastX = x;
            lastY = y;
            if (phase != 2)
                input.OnMouseButtonEvent({button == 2 ? MouseButton::Right : MouseButton::Left, phase == 1, x, y});
        });
    }
    int primary{}, lastX{}, lastY{};
    bool Initialize() override
    {
        return true;
    }
    void Shutdown() override
    {
        Destroy();
    }
    void PumpEvents() override
    {
    }
    double GetTimeSeconds() const override
    {
        return emscripten_get_now() * 0.001;
    }
    IWindow *CreateWindow(const WindowDesc &desc) override
    {
        return Create(desc) ? this : nullptr;
    }
    IInput *GetInput() override
    {
        return &input;
    }
    IThreadFactory *GetThreadFactory() override
    {
        return nullptr;
    }
    bool Create(const WindowDesc &desc) override
    {
        emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, true, Keyboard);
        emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, true, Keyboard);
        emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, this, true,
                                     [](int, const EmscriptenFocusEvent *, void *data) {
                                         auto &s = *static_cast<WebPlatform *>(data);
                                         s.pending.clear();
                                         s.input.ResetState();
                                         s.input.contacts.clear();
                                         s.primary = 0;
                                         return false;
                                     });
        // clang-format off
        EM_ASM({
            const canvas=document.querySelector('#canvas');
            canvas.style.touchAction='none';
            const token=Module.kromPointerEvents=new AbortController();
            for(const type of ['pointerdown','pointermove','pointerup','pointercancel']) {
                canvas.addEventListener(type, e=>{
                    if(type==='pointerdown') canvas.setPointerCapture(e.pointerId);
                    const r=canvas.getBoundingClientRect();
                    _kromPointer($0,e.pointerType==='mouse'?0:e.pointerId,
                      type==='pointerdown'?1:type==='pointermove'?2:0,
                      (e.clientX-r.left)*canvas.width/r.width,(e.clientY-r.top)*canvas.height/r.height,e.button);
                },{signal:token.signal});
            }
        },this);
        // clang-format on
        Resize(desc.width, desc.height);
        return open = true;
    }
    void Destroy() override
    {
        // clang-format off
        EM_ASM({Module.kromPointerEvents?.abort()});
        // clang-format on
        emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, true, nullptr);
        emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, true, nullptr);
        emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, true, nullptr);
        open = false;
    }
    WindowEventState PumpEvents(IInput &) override
    {
        input.BeginFrame();
        for (auto &action : pending)
            action();
        pending.clear();
        // clang-format off
        const uint32_t w=EM_ASM_INT({return Math.max(1,innerWidth*Math.min(devicePixelRatio,4096/Math.max(1,innerWidth,innerHeight)))});
        const uint32_t h=EM_ASM_INT({return Math.max(1,innerHeight*Math.min(devicePixelRatio,4096/Math.max(1,innerWidth,innerHeight)))});
        // clang-format on
        bool changed = w != width || h != height;
        if (changed)
            Resize(w, h);
        return {!open, changed, width, height, width, height};
    }
    bool IsOpen() const override
    {
        return open;
    }
    void RequestClose() override
    {
        open = false;
    }
    void Resize(uint32_t w, uint32_t h) override
    {
        width = w;
        height = h;
        emscripten_set_canvas_element_size("#canvas", w, h);
    }
    NativeWindowHandle GetNativeWindowHandle() const override
    {
        return {NativeWindowBackend::WebCanvas, nullptr, const_cast<WebPlatform *>(this)};
    }
    uint32_t GetWidth() const override
    {
        return width;
    }
    uint32_t GetHeight() const override
    {
        return height;
    }
    const char *GetBackendName() const override
    {
        return "WebCanvas";
    }
};
extern "C" EMSCRIPTEN_KEEPALIVE inline void kromPointer(WebPlatform *p, int id, int phase, int x, int y, int button)
{
    p->Pointer(id, phase, x, y, button);
}
} // namespace engine::platform
