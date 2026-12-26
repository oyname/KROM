#pragma once
#include <cstdlib>
#include <optional>
#include <string>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace engine::platform::web {

// Small UTF-8 save slots scoped to this origin, game directory and project.
// Storage may be disabled, quota-limited or cleared by the user.
inline bool Save(const std::string& project, const std::string& slot, const std::string& value)
{
#ifdef __EMSCRIPTEN__
    return EM_ASM_INT({
        try {
            const key = JSON.stringify(['KROM', new URL('.',location.href).pathname, UTF8ToString($0), UTF8ToString($1)]);
            localStorage.setItem(key, UTF8ToString($2));
            return 1;
        } catch { return 0; }
    }, project.c_str(),slot.c_str(),value.c_str()) != 0;
#else
    return false;
#endif
}

inline std::optional<std::string> Load(const std::string& project, const std::string& slot)
{
#ifdef __EMSCRIPTEN__
    auto* data = static_cast<char*>(EM_ASM_PTR({
        try {
            const key = JSON.stringify(['KROM', new URL('.',location.href).pathname, UTF8ToString($0), UTF8ToString($1)]);
            const value = localStorage.getItem(key);
            if (value === null) return 0;
            const size = lengthBytesUTF8(value) + 1;
            const ptr = _malloc(size);
            if (ptr) stringToUTF8(value,ptr,size);
            return ptr;
        } catch { return 0; }
    },project.c_str(),slot.c_str()));
    if (data) {
        std::string value(data);
        std::free(data);
        return value;
    }
#endif
    return std::nullopt;
}

} // namespace engine::platform::web
