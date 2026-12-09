#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiImageLibrary.hpp
// Pictures of UI layouts by asset path, with mip levels. CPU only; every UiRenderer
// makes its own textures of them. The alpha is premultiplied, so the edges of
// transparent pictures do not pick up the hidden color around them.
// =============================================================================
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace engine::addons::ui {

struct UiImage
{
    uint32_t width = 0u, height = 0u;
    uint64_t version = 0u;                      // another one for every read
    std::vector<std::vector<uint8_t>> mips;     // RGBA8, sRGB values times alpha; largest first
};

class UiImageLibrary
{
public:
    void SetAssetRoot(const std::filesystem::path& root);
    // nullptr if the file is missing or no picture. Valid until Refresh.
    [[nodiscard]] const UiImage* Get(const std::string& assetPath);
    // Reads files again that have changed. Call it now and then.
    void Refresh();
    // Changes whenever a picture did.
    [[nodiscard]] uint32_t Generation() const noexcept { return m_generation; }

private:
    struct Entry
    {
        std::unique_ptr<UiImage> image;         // null = not usable
        std::filesystem::file_time_type written{};
    };
    [[nodiscard]] std::filesystem::path PathOf(const std::string& assetPath) const;
    void Read(const std::string& assetPath, Entry& entry);

    std::filesystem::path m_root;
    std::unordered_map<std::string, Entry> m_entries;
    uint32_t m_generation = 1u;
};

} // namespace engine::addons::ui
