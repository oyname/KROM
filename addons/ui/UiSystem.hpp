#pragma once
// =============================================================================
// KROM Engine - addons/ui/UiSystem.hpp
// The UI layouts of a running scene: loads the files of the UiLayoutComponents,
// follows changes on disk and gives the solved layouts in drawing order. Every object
// has its own copy of the values, so scripts change only what it shows; the file
// stays as it is. CPU only; UiRenderer draws the result, UiMenuControl handles input.
// =============================================================================
#include "addons/text/FontLibrary.hpp"
#include "addons/ui/UiImageLibrary.hpp"
#include "addons/ui/UiLayout.hpp"
#include "core/Types.hpp"
#include "ecs/World.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace engine::addons::ui {

struct UiFrame
{
    std::vector<const UiSolved*> layouts;   // drawing order; valid until the next Update
    uint32_t width = 0u;                    // pixels
    uint32_t height = 0u;
    uint64_t revision = 0u;                 // changes whenever the picture may have changed
    bool present = false;                   // the scene has layouts, shown or not
    // A finished picture behind the layouts (UI window of the editor), cut to fill the
    // frame. In an sRGB format, like the target.
    TextureHandle backdrop = TextureHandle::Invalid();
    float backdropAspect = 1.f;             // width / height
};

// Caret and selection of the chosen text field, in characters. The selection runs
// from anchor to caret.
struct UiFieldCursor
{
    size_t caret = 0u;
    size_t anchor = 0u;
    bool operator==(const UiFieldCursor&) const = default;
};

// The menu on top: it gets mouse, keys and gamepad.
struct UiMenu
{
    EntityID entity = NULL_ENTITY;
    const UiLayout* layout = nullptr;
    const UiSolved* solved = nullptr;       // null = no menu is open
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
    [[nodiscard]] const UiFrame& Frame() const noexcept { return m_frame; }
    [[nodiscard]] text::FontLibrary& Fonts() noexcept { return m_fonts; }
    [[nodiscard]] UiImageLibrary& Images() noexcept { return m_images; }
    // Changes whenever fonts or pictures did: solved layouts are then out of date.
    [[nodiscard]] uint64_t AssetGeneration() const noexcept
    {
        return (static_cast<uint64_t>(m_fonts.Generation()) << 32u) | m_images.Generation();
    }
    [[nodiscard]] UiScreen Screen(uint32_t width, uint32_t height) const noexcept
    {
        return {width, height, m_referenceWidth, m_referenceHeight};
    }

    // Reads a layout file. layoutPath is relative to the asset root.
    bool LoadLayout(const std::string& layoutPath, UiLayout& out, std::string& error) const;

    // --- Values of a running game -------------------------------------------------
    // An element of the layout at the entity, by name or path ("Health/Bar"). nullptr
    // with one warning per name if there is none. Values may be changed, names and
    // children not; call Changed afterwards.
    [[nodiscard]] UiElement* Element(ecs::World& world, EntityID entity, std::string_view nameOrPath);
    void Changed(EntityID entity);
    void WarnOnce(std::string message);
    // Back to the values of the files (Stop, other scene).
    void ResetValues();

    // --- Menu -----------------------------------------------------------------------
    // Valid until the next Update.
    [[nodiscard]] const UiMenu& Menu() const noexcept { return m_menu; }
    // The button or text field that is drawn as chosen; an empty path for none. A
    // chosen text field shows the cursor.
    void SetChosenButton(EntityID entity, std::string path, bool pressed, UiFieldCursor cursor = {});
    // An element of the open menu, for the input to change; call Changed for the menu's
    // entity afterwards. nullptr without a menu or element.
    [[nodiscard]] UiElement* MenuElement(const std::string& path);

private:
    struct File
    {
        UiLayout layout;
        bool     usable = false;
        bool     read = false;
        std::filesystem::file_time_type written{};
        uint64_t version = 0u;         // new with every read
    };
    struct Instance
    {
        std::string path;
        uint64_t fileVersion = 0u;     // of the file the values come from
        UiLayout layout;
        uint64_t version = 0u;         // new with every change of values or button states
        bool     solve = true;
        UiSolved solved;               // points into layout
        UiScreen solvedScreen;
        uint64_t solvedAssets = 0u;
    };

    [[nodiscard]] std::filesystem::path PathOf(const std::string& layoutPath) const;
    void Refresh(const std::string& layoutPath, File& file);
    File& FileOf(const std::string& layoutPath, bool check);
    // nullptr if the file was never usable.
    Instance* InstanceOf(EntityID entity, const std::string& layoutPath, bool check);
    void ApplyButtonStates(EntityID entity, Instance& instance, std::chrono::steady_clock::time_point time);
    // Caret, selection and scrolling of the chosen text field; true if they changed.
    bool PlaceFieldCursor(UiBox& box, bool chosen, std::chrono::steady_clock::time_point time);

    std::filesystem::path m_root;
    float m_referenceWidth = 1920.f;
    float m_referenceHeight = 1080.f;
    text::FontLibrary m_fonts;
    UiImageLibrary m_images;
    std::unordered_map<std::string, std::unique_ptr<File>> m_files;
    std::unordered_map<uint32_t, std::unique_ptr<Instance>> m_instances;   // by entity
    std::chrono::steady_clock::time_point m_nextCheck{};
    uint64_t m_versions = 0u;
    std::vector<uint64_t> m_shown;   // what the current revision stands for
    UiFrame m_frame;
    UiMenu m_menu;
    EntityID m_chosenEntity = NULL_ENTITY;
    std::string m_chosenPath;
    bool m_chosenPressed = false;
    UiFieldCursor m_fieldCursor;
    float m_fieldShift = 0.f;                                 // scrolling of the chosen field, units
    std::chrono::steady_clock::time_point m_cursorMoved{};   // the caret blinks from here
    std::unordered_set<std::string> m_warned;
};

} // namespace engine::addons::ui
