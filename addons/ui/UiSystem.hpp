#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiSystem.hpp
// The UI layouts of a running scene: loads the files of the UiLayoutComponents,
// follows changes on disk and gives the solved layouts in drawing order.
// CPU only; UiRenderer draws the result.
// =============================================================================
#include "addons/text/FontLibrary.hpp"
#include "addons/ui/UiLayout.hpp"
#include "ecs/World.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace engine::addons::ui {

struct UiFrame
{
    std::vector<const UiSolved*> layouts;   // drawing order; valid until the next Update
    uint32_t width = 0u;                    // pixels
    uint32_t height = 0u;
    uint64_t revision = 0u;                 // changes whenever the picture may have changed
    bool present = false;                   // the scene has layouts, shown or not
};

class UiSystem
{
public:
    void SetAssetRoot(const std::filesystem::path& root);
    // Files tried in this order for text without a font of its own.
    void SetDefaultFonts(std::vector<std::filesystem::path> candidates) { m_fonts.SetDefaultCandidates(std::move(candidates)); }
    void SetReferenceSize(float width, float height) noexcept { m_referenceWidth = width; m_referenceHeight = height; }

    // Layouts of active entities for a screen of this size.
    const UiFrame& Update(ecs::World& world, uint32_t width, uint32_t height);
    [[nodiscard]] text::FontLibrary& Fonts() noexcept { return m_fonts; }
    [[nodiscard]] UiScreen Screen(uint32_t width, uint32_t height) const noexcept
    {
        return {width, height, m_referenceWidth, m_referenceHeight};
    }

    // Reads a layout file. layoutPath is relative to the asset root.
    bool LoadLayout(const std::string& layoutPath, UiLayout& out, std::string& error) const;

private:
    struct File
    {
        UiLayout layout;
        bool     usable = false;
        bool     read = false;
        std::filesystem::file_time_type written{};
        uint64_t version = 0u;         // new with every read
        UiSolved solved;               // points into layout
        uint64_t solvedVersion = 0u;
        UiScreen solvedScreen;
        uint32_t solvedFonts = 0u;
    };

    [[nodiscard]] std::filesystem::path PathOf(const std::string& layoutPath) const;
    void Refresh(const std::string& layoutPath, File& file);

    std::filesystem::path m_root;
    float m_referenceWidth = 1920.f;
    float m_referenceHeight = 1080.f;
    text::FontLibrary m_fonts;
    std::unordered_map<std::string, std::unique_ptr<File>> m_files;
    std::chrono::steady_clock::time_point m_nextCheck{};
    uint64_t m_versions = 0u;
    std::vector<uint64_t> m_shown;   // what the current revision stands for
    UiFrame m_frame;
};

} // namespace engine::addons::ui
