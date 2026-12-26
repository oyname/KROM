// =============================================================================
// KROM Engine - addons/editor2d/Editor2DSpriteEditor.cpp
// Sprite editor (a .sprite sheet: picture, frame grid, pivot, filter, clips) and the
// 2D settings window (sorting layers of the project).
// =============================================================================
#include "addons/editor2d/Editor2DInternal.hpp"

#include "addons/editor/EditorFileNaming.hpp"
#include "addons/editor/EditorLocalization.hpp"
#include "assets/AssetPipeline.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/World.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace engine::renderer::addons::editor::editor2d {

namespace {

std::string Relative(const EditorFrameContext& ctx, const std::filesystem::path& file)
{
    return ctx.assetPipeline ? PathToGenericUtf8(file.lexically_normal().lexically_relative(ctx.assetPipeline->GetAssetRoot()))
                             : std::string{};
}

bool SaveDocument(EditorFrameContext& ctx)
{
    SheetDocument& doc = Get().document;
    if (doc.path.empty())
        return false;
    if (!WriteAssetText(ctx, doc.path, sprite2d::WriteSpriteSheet(doc.sheet)))
    {
        ctx.lastFileMessage = Translate("status.save_failed");
        return false;
    }
    doc.saved = doc.sheet;
    ReloadAsset(doc.path);
    ReloadAsset(doc.sheet.image);
    ctx.lastFileMessage = TranslateWithValue("sprite2d.saved", PathToUtf8(PathFromUtf8(doc.path).filename()));
    return true;
}

} // namespace

bool OpenSpriteSheet(EditorFrameContext& ctx, const std::string& relativePath)
{
    if (!ctx.assetPipeline || !sprite2d::IsSpriteSheetPath(relativePath))
        return false;
    SyncProject(ctx);
    State& s = Get();
    const std::string path = PathToGenericUtf8(PathFromUtf8(relativePath).lexically_normal());
    if (s.document.path != path && s.document.Dirty())
        (void)SaveDocument(ctx);   // the open sheet is kept, never thrown away
    s.spriteEditorOpen = true;
    s.focusSpriteEditor = true;
    if (s.document.path == path)
        return true;
    SheetDocument doc;
    doc.path = path;
    const auto text = ReadAssetText(ctx, path);
    if (!text)
        doc.error = Translate("sprite2d.status_missing");
    else if (auto sheet = sprite2d::ReadSpriteSheet(*text, &doc.error))
    {
        doc.sheet = *sheet;
        doc.error.clear();
    }
    doc.saved = doc.sheet;
    s.document = std::move(doc);
    s.focusSpriteEditor = true;
    return true;
}

std::string CreateSpriteSheet(EditorFrameContext& ctx, const std::filesystem::path& directory,
                              const std::string& pictureRelative)
{
    if (!ctx.assetPipeline)
        return {};
    SyncProject(ctx);
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    const std::string stem = pictureRelative.empty() ? std::string("NewSprite")
                                                     : PathToUtf8(PathFromUtf8(pictureRelative).stem());
    const std::filesystem::path file = MakeUniqueFilesystemPath(directory, stem, ".sprite");
    const std::string relative = Relative(ctx, file);
    sprite2d::SpriteSheet sheet;
    sheet.image = pictureRelative;
    // A strip of square frames (the usual animation sheet): one frame per square.
    if (const auto picture = PictureOf(pictureRelative); picture && picture->width && picture->height)
    {
        const uint32_t w = picture->width, h = picture->height;
        if (w > h && w % h == 0u)
            sheet.frameWidth = sheet.frameHeight = h;
        else if (h > w && h % w == 0u)
            sheet.frameWidth = sheet.frameHeight = w;
    }
    if (relative.empty() || !WriteAssetText(ctx, relative, sprite2d::WriteSpriteSheet(sheet)))
    {
        ctx.lastFileMessage = Translate("status.save_failed");
        return {};
    }
    (void)OpenSpriteSheet(ctx, relative);
    (void)RevealEditorAsset(ctx, relative);
    return relative;
}

#ifdef KROM_EDITOR_HAS_IMGUI

using namespace detail;

namespace {

// Picture size: the real size from the sprite view, else the thumbnail's.
bool PictureSize(EditorFrameContext& ctx, const std::string& image, uint32_t& w, uint32_t& h, void*& texture)
{
    const auto* thumb = GetAssetTextureThumbnail(ctx, image);
    texture = thumb ? thumb->imguiId : nullptr;
    if (const auto picture = PictureOf(image); picture && picture->width && picture->height)
    {
        w = picture->width;
        h = picture->height;
    }
    else if (thumb)
    {
        w = thumb->width;
        h = thumb->height;
    }
    return texture && w && h;
}

std::string Label(const char* key, const char* id) { return TranslateLabel(key, id); }

} // namespace

bool DrawSheetFrame(EditorFrameContext& ctx, const sprite2d::SpriteSheet& sheet, uint32_t frame, const math::Vec2& min,
                    const math::Vec2& size, bool keepAspect)
{
    uint32_t w = 0u, h = 0u;
    void* texture = nullptr;
    if (!PictureSize(ctx, sheet.image, w, h, texture))
        return false;
    sprite2d::SpriteFrameRect rect;
    if (!sprite2d::SpriteFrame(sheet, w, h, frame, rect) || rect.width == 0u || rect.height == 0u)
        return false;
    ImVec2 a(min.x, min.y), b(min.x + size.x, min.y + size.y);
    if (keepAspect)
    {
        const float scale = std::min(size.x / static_cast<float>(rect.width), size.y / static_cast<float>(rect.height));
        const float dw = static_cast<float>(rect.width) * scale, dh = static_cast<float>(rect.height) * scale;
        a = ImVec2(std::floor(min.x + 0.5f * (size.x - dw)), std::floor(min.y + 0.5f * (size.y - dh)));
        b = ImVec2(a.x + dw, a.y + dh);
    }
    ImGui::GetWindowDrawList()->AddImage(reinterpret_cast<ImTextureID>(texture), a, b, ImVec2(rect.u0, rect.v0),
                                         ImVec2(rect.u1, rect.v1));
    return true;
}

namespace {

// Pivot presets: centre, bottom centre (characters), top left (tiles, giDX2D).
struct PivotPreset { const char* key; math::Vec2 pivot; };
constexpr PivotPreset kPivots[] = {
    {"sprite2d.pivot_center", {0.5f, 0.5f}},
    {"sprite2d.pivot_bottom", {0.5f, 1.f}},
    {"sprite2d.pivot_top_left", {0.f, 0.f}},
};

void DrawSheetSettings(EditorFrameContext& ctx, SheetDocument& doc)
{
    sprite2d::SpriteSheet& sheet = doc.sheet;
    value_ui::GridScope grid;

    // Picture.
    {
        std::string dropped;
        EditorAssetFieldOptions options;
        options.payload = kTexturePayload;
        options.hint = Translate("sprite2d.picture_hint");
        const std::string shown = sheet.image.empty() ? std::string(Translate("common.none"))
                                                      : PathToUtf8(PathFromUtf8(sheet.image).filename());
        const EditorAssetFieldResult field =
            EditorAssetField(ctx, Label("sprite2d.picture", "sheet_picture").c_str(), shown, sheet.image, options);
        if (!field.dropped.empty() && IsPicturePath(PathFromUtf8(field.dropped)))
        {
            sheet.image = PathToGenericUtf8(PathFromUtf8(field.dropped).lexically_normal());
            // First picture of a new sheet: a strip of squares becomes one frame per square.
            if (const auto picture = PictureOf(sheet.image);
                picture && sheet.frameWidth == 0u && sheet.frameHeight == 0u && picture->width && picture->height)
            {
                const uint32_t pw = picture->width, ph = picture->height;
                if (pw > ph && pw % ph == 0u)
                    sheet.frameWidth = sheet.frameHeight = ph;
                else if (ph > pw && ph % pw == 0u)
                    sheet.frameWidth = sheet.frameHeight = pw;
            }
        }
    }

    uint32_t w = 0u, h = 0u;
    void* texture = nullptr;
    (void)PictureSize(ctx, sheet.image, w, h, texture);
    if (w && h)
        value_ui::TextDisabled("%s: %u x %u px, %u %s", Translate("sprite2d.picture_size"), w, h,
                               sprite2d::SpriteFrameCount(sheet, w, h), Translate("sprite2d.frames"));

    // Frame grid.
    int frame[2] = {static_cast<int>(sheet.frameWidth), static_cast<int>(sheet.frameHeight)};
    if (value_ui::DragInt(Label("sprite2d.frame_width", "sheet_fw").c_str(), &frame[0], 0.25f, 0, 8192, frame[0] ? "%d px" : "-"))
        sheet.frameWidth = static_cast<uint32_t>(std::max(frame[0], 0));
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate("sprite2d.frame_size_tip"));
    if (value_ui::DragInt(Label("sprite2d.frame_height", "sheet_fh").c_str(), &frame[1], 0.25f, 0, 8192, frame[1] ? "%d px" : "-"))
        sheet.frameHeight = static_cast<uint32_t>(std::max(frame[1], 0));
    int count = static_cast<int>(sheet.frameCount);
    if (value_ui::DragInt(Label("sprite2d.frame_count", "sheet_count").c_str(), &count, 0.1f, 0, 65536,
                          count ? "%d" : Translate("sprite2d.all")))
        sheet.frameCount = static_cast<uint32_t>(std::max(count, 0));
    int columns = static_cast<int>(sheet.columns);
    if (value_ui::DragInt(Label("sprite2d.columns", "sheet_columns").c_str(), &columns, 0.1f, 0, 4096,
                          columns ? "%d" : Translate("sprite2d.auto")))
        sheet.columns = static_cast<uint32_t>(std::max(columns, 0));

    // Size in the world and pivot.
    value_ui::DragFloat(Label("sprite2d.ppu", "sheet_ppu").c_str(), &sheet.pixelsPerUnit, 0.5f, 1.f, 10000.f, "%.1f");
    sheet.pixelsPerUnit = std::clamp(sheet.pixelsPerUnit, 1.f, 10000.f);
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate("sprite2d.sheet_ppu_tip"));
    {
        std::vector<const char*> items;
        int current = static_cast<int>(std::size(kPivots));
        for (size_t i = 0; i < std::size(kPivots); ++i)
        {
            items.push_back(Translate(kPivots[i].key));
            if (sheet.pivot.x == kPivots[i].pivot.x && sheet.pivot.y == kPivots[i].pivot.y)
                current = static_cast<int>(i);
        }
        items.push_back(Translate("sprite2d.resolution_custom"));
        int chosen = current;
        if (value_ui::Combo(Label("sprite2d.pivot", "sheet_pivot_preset").c_str(), &chosen, items.data(),
                            static_cast<int>(items.size())) && chosen < static_cast<int>(std::size(kPivots)))
            sheet.pivot = kPivots[chosen].pivot;
        value_ui::DragFloat2(Label("sprite2d.pivot_value", "sheet_pivot").c_str(), &sheet.pivot.x, 0.005f, 0.f, 1.f, "%.3f");
    }

    {
        const char* items[] = {Translate("sprite2d.filter_point"), Translate("sprite2d.filter_linear")};
        const char* tips[] = {Translate("sprite2d.filter_point_tip"), Translate("sprite2d.filter_linear_tip")};
        int filter = static_cast<int>(sheet.filter);
        if (value_ui::Segmented(Label("sprite2d.filter", "sheet_filter").c_str(), &filter, items, 2, tips))
            sheet.filter = static_cast<sprite2d::SpriteFilter>(std::clamp(filter, 0, 1));
    }

    value_ui::Checkbox(Label("sprite2d.color_key", "sheet_key").c_str(), &sheet.useColorKey);
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate("sprite2d.color_key_tip"));
    if (sheet.useColorKey)
    {
        float key[3] = {sheet.colorKey[0] / 255.f, sheet.colorKey[1] / 255.f, sheet.colorKey[2] / 255.f};
        if (value_ui::ColorEdit3(Label("sprite2d.key_color", "sheet_key_color").c_str(), key))
            for (int i = 0; i < 3; ++i)
                sheet.colorKey[i] = static_cast<uint8_t>(std::lround(std::clamp(key[i], 0.f, 1.f) * 255.f));
    }

    // 9-slice borders (sprites with draw mode "Sliced": panels, buttons, frames).
    {
        int border[4] = {static_cast<int>(sheet.sliceLeft), static_cast<int>(sheet.sliceTop),
                         static_cast<int>(sheet.sliceRight), static_cast<int>(sheet.sliceBottom)};
        const char* keys[4] = {"sprite2d.slice_left", "sprite2d.slice_top", "sprite2d.slice_right", "sprite2d.slice_bottom"};
        const char* ids[4] = {"sheet_slice_l", "sheet_slice_t", "sheet_slice_r", "sheet_slice_b"};
        uint32_t* targets[4] = {&sheet.sliceLeft, &sheet.sliceTop, &sheet.sliceRight, &sheet.sliceBottom};
        for (int i = 0; i < 4; ++i)
        {
            if (value_ui::DragInt(Label(keys[i], ids[i]).c_str(), &border[i], 0.25f, 0, 4096, border[i] ? "%d px" : "-"))
                *targets[i] = static_cast<uint32_t>(std::max(border[i], 0));
            if (ImGui::IsItemHovered())
                value_ui::HintTooltip(Translate("sprite2d.slice_tip"));
        }
    }

    // 2D light: a normal map with the same grid as the picture.
    {
        EditorAssetFieldOptions options;
        options.payload = kTexturePayload;
        options.hint = Translate("sprite2d.normal_map_hint");
        bool clear = false;
        if (!sheet.normalMap.empty())
            options.menu = [&] { clear = ImGui::MenuItem(Label("common.remove", "sheet_normal_clear").c_str()); };
        const std::string shown = sheet.normalMap.empty() ? std::string(Translate("common.none"))
                                                          : PathToUtf8(PathFromUtf8(sheet.normalMap).filename());
        const EditorAssetFieldResult field =
            EditorAssetField(ctx, Label("sprite2d.normal_map", "sheet_normal").c_str(), shown, sheet.normalMap, options);
        if (!field.dropped.empty() && IsPicturePath(PathFromUtf8(field.dropped)))
            sheet.normalMap = PathToGenericUtf8(PathFromUtf8(field.dropped).lexically_normal());
        if (clear)
            sheet.normalMap.clear();
    }
}

constexpr const char* kClipStepPayload = "KROM_SPRITE_CLIP_STEP";

sprite2d::SpriteClip* SelectedClip(SheetDocument& doc)
{
    auto& clips = doc.sheet.clips;
    if (doc.selectedClip < 0 || doc.selectedClip >= static_cast<int>(clips.size()))
    {
        doc.selectedClip = -1;
        return nullptr;
    }
    return &clips[static_cast<size_t>(doc.selectedClip)];
}

uint32_t SheetFrames(EditorFrameContext& ctx, const sprite2d::SpriteSheet& sheet)
{
    uint32_t w = 0u, h = 0u;
    void* texture = nullptr;
    return PictureSize(ctx, sheet.image, w, h, texture) ? sprite2d::SpriteFrameCount(sheet, w, h) : 0u;
}

bool ClipNameFree(const sprite2d::SpriteSheet& sheet, const std::string& name, int except)
{
    for (size_t i = 0; i < sheet.clips.size(); ++i)
        if (static_cast<int>(i) != except && sheet.clips[i].name == name)
            return false;
    return true;
}

// Animators of the scene that play this sheet follow a renamed clip (one undo step).
void RenameClipInScene(EditorFrameContext& ctx, const std::string& sheetPath, const std::string& from,
                       const std::string& to)
{
    std::vector<EditorComponentTarget> targets;
    std::as_const(ctx.world).View<sprite2d::SpriteAnimatorComponent, sprite2d::SpriteComponent>(
        [&](EntityID id, const sprite2d::SpriteAnimatorComponent& animator, const sprite2d::SpriteComponent& sprite) {
            if (animator.clip == from &&
                PathToGenericUtf8(PathFromUtf8(sprite.image).lexically_normal()) == sheetPath)
                targets.push_back({id, ComponentTypeID<sprite2d::SpriteAnimatorComponent>::Get()});
        });
    if (targets.empty())
        return;
    EditComponents(ctx, "history.rename_sprite_clip", targets, [&] {
        for (const EditorComponentTarget& target : targets)
            if (auto* animator = ctx.world.Get<sprite2d::SpriteAnimatorComponent>(target.entity))
                animator->clip = to;
    });
}

// Clips of the sheet: list, add/remove, name, speed and loop of the selected one.
void DrawClipList(EditorFrameContext& ctx, SheetDocument& doc)
{
    sprite2d::SpriteSheet& sheet = doc.sheet;
    const uint32_t frames = SheetFrames(ctx, sheet);
    ImGui::Spacing();
    ImGui::SeparatorText(Translate("sprite2d.clips"));

    const float rowHeight = ImGui::GetFrameHeight();
    const float listHeight = rowHeight * static_cast<float>(std::clamp<size_t>(sheet.clips.size() + 1u, 3u, 8u)) + 6.f;
    ImGui::BeginChild("##clip_list", ImVec2(0.f, listHeight), ImGuiChildFlags_Borders);
    if (ImGui::Selectable(Translate("sprite2d.clip_whole_sheet"), doc.selectedClip < 0))
    {
        doc.selectedClip = -1;
        doc.selectedStep = -1;
        doc.time = 0.f;
    }
    for (size_t i = 0; i < sheet.clips.size(); ++i)
    {
        const sprite2d::SpriteClip& clip = sheet.clips[i];
        ImGui::PushID(static_cast<int>(i));
        const bool selected = doc.selectedClip == static_cast<int>(i);
        if (ImGui::Selectable(clip.name.c_str(), selected, ImGuiSelectableFlags_AllowOverlap) && !selected)
        {
            doc.selectedClip = static_cast<int>(i);
            doc.selectedStep = -1;
            doc.time = 0.f;
            doc.playing = true;
        }
        ImGui::SameLine();
        const uint32_t length = sprite2d::SpriteClipLength(clip, frames);
        char info[64];
        std::snprintf(info, sizeof(info), "%u %s  %.1f fps%s", length, Translate("sprite2d.frames"), clip.fps,
                      clip.loop ? "" : "  1x");
        const float infoWidth = ImGui::CalcTextSize(info).x;
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - infoWidth));
        ImGui::TextDisabled("%s", info);
        ImGui::PopID();
    }
    ImGui::EndChild();

    if (EditorSectionButton((std::string(ICON_LC_PLUS "  ") + Translate("sprite2d.add_clip") + "###clip_add").c_str()))
    {
        sprite2d::SpriteClip clip;
        clip.name = sheet.clips.empty() ? "idle" : "clip";
        for (int n = 1; !ClipNameFree(sheet, clip.name, -1); ++n)
            clip.name = (sheet.clips.empty() ? std::string("idle") : std::string("clip")) + " " + std::to_string(n);
        sheet.clips.push_back(std::move(clip));
        doc.selectedClip = static_cast<int>(sheet.clips.size()) - 1;
        doc.selectedStep = -1;
        doc.time = 0.f;
        doc.playing = true;
    }

    sprite2d::SpriteClip* clip = SelectedClip(doc);
    if (!clip)
        return;
    value_ui::GridScope grid;
    {
        static std::string nameError;
        char buffer[128];
        std::snprintf(buffer, sizeof(buffer), "%s", clip->name.c_str());
        value_ui::RowLabel(Translate("sprite2d.clip_name"));
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##clip_name", buffer, sizeof(buffer));
        if (ImGui::IsItemDeactivatedAfterEdit())
        {
            const std::string name = buffer;
            nameError.clear();
            if (name.empty())
                nameError = Translate("sprite2d.clip_name_empty");
            else if (!ClipNameFree(sheet, name, doc.selectedClip))
                nameError = Translate("sprite2d.clip_name_taken");
            else if (name != clip->name)
            {
                const std::string old = clip->name;
                clip->name = name;
                RenameClipInScene(ctx, doc.path, old, name);
            }
        }
        if (!nameError.empty())
            ImGui::TextColored(theme::kWarning, "%s", nameError.c_str());
    }
    value_ui::DragFloat(Label("sprite2d.clip_fps", "clip_fps").c_str(), &clip->fps, 0.1f, 0.5f, 60.f, "%.1f fps",
                        ImGuiSliderFlags_AlwaysClamp);
    clip->fps = std::clamp(clip->fps, 0.5f, 60.f);
    value_ui::Checkbox(Label("sprite2d.clip_loop", "clip_loop").c_str(), &clip->loop);
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate("sprite2d.clip_loop_tip"));
    if (doc.selectedStep >= 0 && doc.selectedStep < static_cast<int>(sprite2d::SpriteClipLength(*clip, frames)))
    {
        const uint32_t step = static_cast<uint32_t>(doc.selectedStep);
        char buffer[96];
        std::snprintf(buffer, sizeof(buffer), "%s", sprite2d::SpriteClipStepEvent(*clip, step).c_str());
        value_ui::RowLabel(Translate("sprite2d.clip_event"));
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##clip_event", Translate("sprite2d.clip_event_hint"), buffer, sizeof(buffer));
        if (ImGui::IsItemDeactivatedAfterEdit())
            sprite2d::SetSpriteClipStepEvent(*clip, step, buffer);
        if (ImGui::IsItemHovered())
            value_ui::HintTooltip(Translate("sprite2d.clip_event_tip"));
    }
    value_ui::RowLabel("");
    if (EditorSectionButton((std::string(ICON_LC_TRASH_2 "  ") + Translate("sprite2d.remove_clip") + "###clip_remove").c_str()))
    {
        sheet.clips.erase(sheet.clips.begin() + doc.selectedClip);
        doc.selectedClip = -1;
        doc.selectedStep = -1;
    }
}

// The steps of the selected clip as thumbnails: click selects, drag reorders,
// right click removes or duplicates; + adds the frame selected in the picture.
// Frames typed as "5, 6, 7" (anything else separates); out of range ones are dropped.
std::vector<uint32_t> ParseFrames(const std::string& text, uint32_t frames)
{
    std::vector<uint32_t> out;
    long value = -1;
    for (size_t i = 0; i <= text.size(); ++i)
    {
        const char c = i < text.size() ? text[i] : ' ';
        if (c >= '0' && c <= '9')
        {
            value = (value < 0 ? 0 : value) * 10 + (c - '0');
            if (value > 1000000)
                value = 1000000;
            continue;
        }
        if (value >= 0 && static_cast<uint32_t>(value) < frames)
            out.push_back(static_cast<uint32_t>(value));
        value = -1;
    }
    return out;
}

std::string FramesText(const std::vector<uint32_t>& frames)
{
    std::string text;
    for (const uint32_t f : frames)
        text += (text.empty() ? "" : ", ") + std::to_string(f);
    return text;
}

// A neighbour pattern as a small cross: the middle and an arm per neighbour of the same terrain.
void DrawTerrainPattern(ImDrawList* draw, const ImVec2& min, float size, uint32_t mask, ImU32 color)
{
    const float c = size * 0.5f, arm = size * 0.16f;
    const ImVec2 mid(min.x + c, min.y + c);
    draw->AddRectFilled(ImVec2(mid.x - arm, mid.y - arm), ImVec2(mid.x + arm, mid.y + arm), color);
    if (mask & sprite2d::kTerrainNorth) draw->AddRectFilled(ImVec2(mid.x - arm, min.y + 2.f), ImVec2(mid.x + arm, mid.y - arm), color);
    if (mask & sprite2d::kTerrainSouth) draw->AddRectFilled(ImVec2(mid.x - arm, mid.y + arm), ImVec2(mid.x + arm, min.y + size - 2.f), color);
    if (mask & sprite2d::kTerrainWest) draw->AddRectFilled(ImVec2(min.x + 2.f, mid.y - arm), ImVec2(mid.x - arm, mid.y + arm), color);
    if (mask & sprite2d::kTerrainEast) draw->AddRectFilled(ImVec2(mid.x + arm, mid.y - arm), ImVec2(min.x + size - 2.f, mid.y + arm), color);
}

// Tile set: what the selected frame does in a tilemap, and the auto-tile terrains.
void DrawTileSection(EditorFrameContext& ctx, SheetDocument& doc)
{
    sprite2d::SpriteSheet& sheet = doc.sheet;
    const uint32_t frames = SheetFrames(ctx, sheet);
    if (frames == 0u)
        return;
    ImGui::SeparatorText(Translate("sprite2d.tile_section"));
    const uint32_t frame = static_cast<uint32_t>(std::clamp(doc.selectedFrame, 0, static_cast<int>(frames) - 1));
    {
        value_ui::GridScope grid;
        value_ui::RowLabel(Translate("tilemap.tile"));
        ImGui::Text("%u", frame);
        const sprite2d::SpriteTileInfo* info = sprite2d::FindTileInfo(sheet, frame);
        bool solid = !info || info->solid;
        if (value_ui::Checkbox(Label("sprite2d.tile_solid", "sheet_tile_solid").c_str(), &solid))
        {
            sprite2d::EditTileInfo(sheet, frame).solid = solid;
            sprite2d::PruneTileInfos(sheet);
        }
        if (ImGui::IsItemHovered())
            value_ui::HintTooltip(Translate("sprite2d.tile_solid_tip"));

        // Animation: the frames it cycles through, typed as a list.
        info = sprite2d::FindTileInfo(sheet, frame);
        if (doc.animationTextFrame != static_cast<int>(frame))
        {
            doc.animationTextFrame = static_cast<int>(frame);
            doc.animationText = info ? FramesText(info->animation) : std::string();
        }
        char buffer[256];
        std::snprintf(buffer, sizeof(buffer), "%s", doc.animationText.c_str());
        value_ui::RowLabel(Translate("sprite2d.tile_animation"));
        ImGui::SetNextItemWidth(-1.f);
        if (ImGui::InputTextWithHint("##sheet_tile_anim", Translate("sprite2d.tile_animation_hint"), buffer, sizeof(buffer)))
        {
            doc.animationText = buffer;
            sprite2d::EditTileInfo(sheet, frame).animation = ParseFrames(doc.animationText, frames);
            sprite2d::PruneTileInfos(sheet);
        }
        if (ImGui::IsItemHovered())
            value_ui::HintTooltip(Translate("sprite2d.tile_animation_tip"));
        if (info && !info->animation.empty())
        {
            float fps = info->fps;
            if (value_ui::DragFloat(Label("sprite2d.tile_fps", "sheet_tile_fps").c_str(), &fps, 0.1f, 0.5f, 60.f, "%.1f fps"))
                sprite2d::EditTileInfo(sheet, frame).fps = std::clamp(fps, 0.5f, 60.f);
        }
    }

    // Auto-tiles.
    ImGui::SeparatorText(Translate("sprite2d.terrains"));
    auto& terrains = sheet.terrains;
    doc.selectedTerrain = std::clamp(doc.selectedTerrain, 0, std::max(static_cast<int>(terrains.size()) - 1, 0));
    if (terrains.empty())
    {
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextDisabled("%s", Translate("sprite2d.terrains_hint"));
        ImGui::PopTextWrapPos();
    }
    else
    {
        value_ui::GridScope grid;
        std::vector<const char*> names;
        for (const sprite2d::SpriteTerrain& t : terrains)
            names.push_back(t.name.c_str());
        value_ui::Combo(Label("sprite2d.terrain", "sheet_terrain").c_str(), &doc.selectedTerrain, names.data(),
                        static_cast<int>(names.size()));
        sprite2d::SpriteTerrain& terrain = terrains[static_cast<size_t>(doc.selectedTerrain)];
        char name[64];
        std::snprintf(name, sizeof(name), "%s", terrain.name.c_str());
        value_ui::RowLabel(Translate("sprite2d.terrain_name"));
        ImGui::SetNextItemWidth(-1.f);
        if (ImGui::InputText("##sheet_terrain_name", name, sizeof(name), ImGuiInputTextFlags_EnterReturnsTrue) ||
            ImGui::IsItemDeactivatedAfterEdit())
        {
            const std::string wanted = name;
            if (!wanted.empty() && !sprite2d::FindTerrain(sheet, wanted))
                terrain.name = wanted;
        }
    }
    if (!terrains.empty())
    {
        // 16 slots, one per neighbour pattern: click puts the selected frame in, right click empties.
        sprite2d::SpriteTerrain& terrain = terrains[static_cast<size_t>(doc.selectedTerrain)];
        constexpr float kSlot = 46.f;
        const float spacing = ImGui::GetStyle().ItemSpacing.x * 0.5f;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        for (uint32_t m = 0; m < 16u; ++m)
        {
            if (m % 4u != 0u)
                ImGui::SameLine(0.f, spacing);
            ImGui::PushID(static_cast<int>(m));
            const ImVec2 min = ImGui::GetCursorScreenPos();
            const ImVec2 max(min.x + kSlot, min.y + kSlot);
            if (ImGui::InvisibleButton("##slot", ImVec2(kSlot, kSlot)))
                terrain.tiles[m] = static_cast<int32_t>(frame);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
                terrain.tiles[m] = -1;
            const bool hovered = ImGui::IsItemHovered();
            draw->AddRectFilled(min, max, ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 3.f);
            if (terrain.tiles[m] >= 0)
                (void)DrawSheetFrame(ctx, sheet, static_cast<uint32_t>(terrain.tiles[m]), {min.x + 2.f, min.y + 2.f},
                                     {kSlot - 4.f, kSlot - 4.f});
            DrawTerrainPattern(draw, ImVec2(max.x - 16.f, min.y + 2.f), 14.f, m,
                               terrain.tiles[m] >= 0 ? IM_COL32(255, 200, 40, 230) : IM_COL32(170, 170, 180, 200));
            if (hovered)
                value_ui::HintTooltip(Translate("sprite2d.terrain_slot_tip"));
            ImGui::PopID();
        }
        char fill[96];
        std::snprintf(fill, sizeof(fill), "%s###terrain_fill16", TranslateWithValue("sprite2d.terrain_fill", std::to_string(frame)).c_str());
        ImGui::BeginDisabled(frame + 16u > frames);
        if (EditorSectionButton(fill, -1.f))
            for (uint32_t m = 0; m < 16u; ++m)
                terrain.tiles[m] = static_cast<int32_t>(frame + m);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            value_ui::HintTooltip(Translate("sprite2d.terrain_fill_tip"));
    }
    const std::string add = std::string(ICON_LC_PLUS "  ") + Translate("sprite2d.add_terrain") + "###terrain_add";
    if (EditorSectionButton(add.c_str(), -1.f))
    {
        std::string name = Translate("sprite2d.terrain_default");
        for (int n = 2; sprite2d::FindTerrain(sheet, name); ++n)
            name = std::string(Translate("sprite2d.terrain_default")) + " " + std::to_string(n);
        sprite2d::SpriteTerrain terrain;
        terrain.name = name;
        terrains.push_back(terrain);
        doc.selectedTerrain = static_cast<int>(terrains.size()) - 1;
    }
    if (!terrains.empty())
    {
        const std::string remove = std::string(ICON_LC_TRASH_2 "  ") + Translate("sprite2d.remove_terrain") + "###terrain_remove";
        if (EditorSectionButton(remove.c_str(), -1.f))
        {
            terrains.erase(terrains.begin() + doc.selectedTerrain);
            doc.selectedTerrain = std::max(doc.selectedTerrain - 1, 0);
        }
    }
}

void DrawClipTimeline(EditorFrameContext& ctx, SheetDocument& doc, sprite2d::SpriteClip& clip, uint32_t frames,
                      int playingStep)
{
    const uint32_t length = sprite2d::SpriteClipLength(clip, frames);
    const float cell = 52.f;
    const float height = cell + ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ScrollbarSize + 14.f;
    ImGui::TextDisabled("%s", clip.frames.empty() ? Translate("sprite2d.clip_all_frames_hint")
                                                  : Translate("sprite2d.clip_timeline_hint"));
    ImGui::BeginChild("##clip_timeline", ImVec2(0.f, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    int moveFrom = -1, moveTo = -1, remove = -1, duplicate = -1;
    for (uint32_t i = 0; i < length; ++i)
    {
        ImGui::PushID(static_cast<int>(i));
        if (i)
            ImGui::SameLine(0.f, 4.f);
        ImGui::BeginGroup();
        const ImVec2 min = ImGui::GetCursorScreenPos();
        const uint32_t frame = sprite2d::SpriteClipFrame(clip, i, frames);
        ImGui::InvisibleButton("##step", ImVec2(cell, cell));
        const bool hovered = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
        {
            doc.selectedStep = static_cast<int>(i);
            doc.selectedFrame = static_cast<int>(frame);
            doc.playing = false;
        }
        if (ImGui::BeginDragDropSource())
        {
            const int index = static_cast<int>(i);
            ImGui::SetDragDropPayload(kClipStepPayload, &index, sizeof(index));
            ImGui::Text("%s %u", Translate("sprite2d.frame"), frame);
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kClipStepPayload))
            {
                moveFrom = *static_cast<const int*>(payload->Data);
                moveTo = static_cast<int>(i);
            }
            ImGui::EndDragDropTarget();
        }
        if (ImGui::BeginPopupContextItem("##step_ctx"))
        {
            if (ImGui::MenuItem(Label("sprite2d.step_duplicate", "step_dup").c_str()))
                duplicate = static_cast<int>(i);
            if (ImGui::MenuItem(Label("common.remove", "step_remove").c_str(), nullptr, false, length > 1u))
                remove = static_cast<int>(i);
            ImGui::EndPopup();
        }
        const ImVec2 max(min.x + cell, min.y + cell);
        const bool selected = doc.selectedStep == static_cast<int>(i);
        const bool playingNow = playingStep == static_cast<int>(i);
        draw->AddRectFilled(min, max, ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 3.f);
        (void)DrawSheetFrame(ctx, doc.sheet, frame, {min.x + 3.f, min.y + 3.f}, {cell - 6.f, cell - 6.f});
        if (selected || playingNow)
            draw->AddRect(min, max, selected ? IM_COL32(255, 140, 26, 255) : IM_COL32(80, 220, 255, 220), 3.f, 0,
                          selected ? 2.f : 1.5f);
        const std::string event = sprite2d::SpriteClipStepEvent(clip, i);
        if (!event.empty())
        {
            // An event: a small diamond in the top right corner.
            const ImVec2 c(max.x - 7.f, min.y + 7.f);
            draw->AddQuadFilled(ImVec2(c.x, c.y - 4.f), ImVec2(c.x + 4.f, c.y), ImVec2(c.x, c.y + 4.f),
                                ImVec2(c.x - 4.f, c.y), IM_COL32(255, 205, 60, 255));
        }
        if (hovered && !ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            if (event.empty())
                ImGui::SetTooltip("%s %u", Translate("sprite2d.frame"), frame);
            else
                ImGui::SetTooltip("%s %u\n%s: %s", Translate("sprite2d.frame"), frame, Translate("sprite2d.clip_event"),
                                  event.c_str());
        }
        char number[24];
        std::snprintf(number, sizeof(number), "%u", i + 1u);
        ImGui::SetCursorScreenPos(ImVec2(min.x + 0.5f * (cell - ImGui::CalcTextSize(number).x), max.y + 2.f));
        ImGui::TextDisabled("%s", number);
        ImGui::EndGroup();
        ImGui::PopID();
    }
    ImGui::SameLine(0.f, 8.f);
    ImGui::BeginGroup();
    char add[64];
    std::snprintf(add, sizeof(add), ICON_LC_PLUS " %d###step_add", doc.selectedFrame);
    if (ImGui::Button(add, ImVec2(cell, cell)) && frames > 0u)
    {
        const uint32_t at = doc.selectedStep >= 0 ? static_cast<uint32_t>(doc.selectedStep) + 1u : length;
        (void)sprite2d::InsertSpriteClipStep(clip, frames, at, static_cast<uint32_t>(std::max(doc.selectedFrame, 0)));
        doc.selectedStep = static_cast<int>(at);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", Translate("sprite2d.step_add_tip"));
    ImGui::EndGroup();
    ImGui::EndChild();

    if (moveFrom >= 0 && moveTo >= 0 &&
        sprite2d::MoveSpriteClipStep(clip, frames, static_cast<uint32_t>(moveFrom), static_cast<uint32_t>(moveTo)))
        doc.selectedStep = moveTo;
    if (duplicate >= 0)
    {
        (void)sprite2d::InsertSpriteClipStep(clip, frames, static_cast<uint32_t>(duplicate) + 1u,
                                             sprite2d::SpriteClipFrame(clip, static_cast<uint32_t>(duplicate), frames));
        doc.selectedStep = duplicate + 1;
    }
    if (remove >= 0 && sprite2d::RemoveSpriteClipStep(clip, frames, static_cast<uint32_t>(remove)))
        doc.selectedStep = std::min(doc.selectedStep, static_cast<int>(clip.frames.size()) - 1);
    if (!clip.frames.empty())
    {
        if (ImGui::SmallButton(Label("sprite2d.clip_use_all", "clip_all").c_str()))
        {
            clip.frames.clear();
            doc.selectedStep = -1;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate("sprite2d.clip_use_all_tip"));
    }
}

void DrawSheetPreview(EditorFrameContext& ctx, SheetDocument& doc)
{
    const sprite2d::SpriteSheet& sheet = doc.sheet;
    uint32_t w = 0u, h = 0u;
    void* texture = nullptr;
    if (!PictureSize(ctx, sheet.image, w, h, texture))
    {
        ImGui::TextDisabled("%s", Translate(sheet.image.empty() ? "sprite2d.no_picture" : "sprite2d.loading"));
        return;
    }
    const uint32_t frames = sprite2d::SpriteFrameCount(sheet, w, h);
    doc.selectedFrame = std::clamp(doc.selectedFrame, 0, static_cast<int>(frames) - 1);

    // Animation strip: the selected clip (or all frames) as it plays, else the selected frame.
    sprite2d::SpriteClip* clip = SelectedClip(doc);
    const uint32_t length = clip ? sprite2d::SpriteClipLength(*clip, frames) : frames;
    float& fps = clip ? clip->fps : doc.fps;
    int playingStep = -1;
    const float stripHeight = std::min(160.f, ImGui::GetContentRegionAvail().y * 0.35f);
    {
        const ImVec2 min = ImGui::GetCursorScreenPos();
        const float size = stripHeight;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(min, ImVec2(min.x + size, min.y + size), ImGui::GetColorU32(ImGuiCol_FrameBg), 4.f);
        if (doc.playing && length > 1u)
        {
            doc.time += ctx.deltaSeconds;
            const float total = static_cast<float>(length) / std::max(fps, 0.1f);
            // A clip without loop holds its last frame a moment, then starts again.
            const float round = (clip && !clip->loop) ? total + 0.6f : total;
            doc.time = std::fmod(doc.time, round);
        }
        uint32_t shown = static_cast<uint32_t>(doc.selectedFrame);
        if (doc.playing && length > 1u)
        {
            playingStep = static_cast<int>(std::min(length - 1u, static_cast<uint32_t>(doc.time * std::max(fps, 0.1f))));
            shown = clip ? sprite2d::SpriteClipFrame(*clip, static_cast<uint32_t>(playingStep), frames)
                         : static_cast<uint32_t>(playingStep);
        }
        else if (clip && doc.selectedStep >= 0 && static_cast<uint32_t>(doc.selectedStep) < length)
            shown = sprite2d::SpriteClipFrame(*clip, static_cast<uint32_t>(doc.selectedStep), frames);
        (void)DrawSheetFrame(ctx, sheet, shown, {min.x + 4.f, min.y + 4.f}, {size - 8.f, size - 8.f});
        ImGui::Dummy(ImVec2(size, size));
        ImGui::SameLine();
        ImGui::BeginGroup();
        if (clip)
            ImGui::TextUnformatted(clip->name.c_str());
        ImGui::Text("%s %u / %u", Translate("sprite2d.frame"), shown, frames - 1u);
        if (ImGui::Button(doc.playing ? ICON_LC_PAUSE : ICON_LC_PLAY))
        {
            doc.playing = !doc.playing;
            if (doc.playing)
                doc.selectedStep = -1;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", Translate(doc.playing ? "sprite2d.pause_tip" : "sprite2d.play_tip"));
        ImGui::SetNextItemWidth(120.f);
        ImGui::DragFloat("##sheet_fps", &fps, 0.1f, 0.5f, 60.f, "%.1f fps");
        fps = std::clamp(fps, 0.5f, 60.f);
        ImGui::SetNextItemWidth(120.f);
        ImGui::SliderFloat("##sheet_zoom", &doc.zoom, 0.f, 16.f, doc.zoom <= 0.f ? Translate("sprite2d.zoom_fit") : "%.1fx");
        ImGui::EndGroup();
    }
    if (clip)
        DrawClipTimeline(ctx, doc, *clip, frames, playingStep);

    // The whole picture with the frame grid; click selects a frame, double click adds it to the clip.
    ImGui::BeginChild("##sheet_picture", ImVec2(0.f, 0.f), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float fit = std::max(0.01f, std::min(avail.x / static_cast<float>(w), avail.y / static_cast<float>(h)));
    const float scale = doc.zoom > 0.f ? doc.zoom : std::min(fit, 8.f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 end(origin.x + static_cast<float>(w) * scale, origin.y + static_cast<float>(h) * scale);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    // Checkerboard behind transparent pixels.
    {
        const float cell = 8.f;
        for (float y = origin.y; y < end.y; y += cell)
            for (float x = origin.x; x < end.x; x += cell)
            {
                const bool odd = (static_cast<int>((x - origin.x) / cell) + static_cast<int>((y - origin.y) / cell)) & 1;
                draw->AddRectFilled(ImVec2(x, y), ImVec2(std::min(x + cell, end.x), std::min(y + cell, end.y)),
                                    odd ? IM_COL32(70, 70, 76, 255) : IM_COL32(52, 52, 58, 255));
            }
    }
    draw->AddImage(reinterpret_cast<ImTextureID>(texture), origin, end);
    ImGui::InvisibleButton("##sheet_hit", ImVec2(std::max(end.x - origin.x, 1.f), std::max(end.y - origin.y, 1.f)));
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const ImVec2 mouse = ImGui::GetMousePos();
    for (uint32_t i = 0; i < frames; ++i)
    {
        sprite2d::SpriteFrameRect rect;
        if (!sprite2d::SpriteFrame(sheet, w, h, i, rect))
            continue;
        const ImVec2 a(origin.x + static_cast<float>(rect.x) * scale, origin.y + static_cast<float>(rect.y) * scale);
        const ImVec2 b(a.x + static_cast<float>(rect.width) * scale, a.y + static_cast<float>(rect.height) * scale);
        const bool selected = static_cast<int>(i) == doc.selectedFrame;
        const bool hovered = mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y;
        if (clicked && hovered)
        {
            doc.selectedFrame = static_cast<int>(i);
            doc.playing = false;
            if (clip && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                const uint32_t at = doc.selectedStep >= 0 ? static_cast<uint32_t>(doc.selectedStep) + 1u
                                                          : sprite2d::SpriteClipLength(*clip, frames);
                (void)sprite2d::InsertSpriteClipStep(*clip, frames, at, i);
                doc.selectedStep = static_cast<int>(at);
            }
        }
        draw->AddRect(a, b, selected ? IM_COL32(255, 140, 26, 255) : hovered ? IM_COL32(230, 230, 230, 200)
                                                                             : IM_COL32(200, 200, 210, 90),
                      0.f, 0, selected ? 2.f : 1.f);
        if (frames > 1u && (b.x - a.x) > 18.f && (b.y - a.y) > 14.f)
        {
            char number[16];
            std::snprintf(number, sizeof(number), "%u", i);
            draw->AddText(ImVec2(a.x + 3.f, a.y + 2.f), IM_COL32(255, 255, 255, 170), number);
        }
        // Tile set marks: passable (blue corner) and animated (yellow triangle) tiles.
        if (const sprite2d::SpriteTileInfo* info = sprite2d::FindTileInfo(sheet, i))
        {
            if (!info->solid)
                draw->AddRectFilled(ImVec2(b.x - 8.f, a.y + 2.f), ImVec2(b.x - 2.f, a.y + 8.f), IM_COL32(80, 170, 255, 230), 1.f);
            if (!info->animation.empty())
                draw->AddTriangleFilled(ImVec2(a.x + 2.f, b.y - 9.f), ImVec2(a.x + 2.f, b.y - 2.f), ImVec2(a.x + 8.f, b.y - 5.5f),
                                        IM_COL32(255, 220, 80, 230));
        }
        if (selected && (sheet.sliceLeft || sheet.sliceTop || sheet.sliceRight || sheet.sliceBottom))
        {
            // 9-slice borders of the frame.
            const float sx = scale, sy = scale;
            const ImU32 c = IM_COL32(120, 255, 120, 220);
            const float l = a.x + sx * static_cast<float>(sheet.sliceLeft), r = b.x - sx * static_cast<float>(sheet.sliceRight);
            const float t = a.y + sy * static_cast<float>(sheet.sliceTop), btm = b.y - sy * static_cast<float>(sheet.sliceBottom);
            if (sheet.sliceLeft) draw->AddLine(ImVec2(l, a.y), ImVec2(l, b.y), c);
            if (sheet.sliceRight) draw->AddLine(ImVec2(r, a.y), ImVec2(r, b.y), c);
            if (sheet.sliceTop) draw->AddLine(ImVec2(a.x, t), ImVec2(b.x, t), c);
            if (sheet.sliceBottom) draw->AddLine(ImVec2(a.x, btm), ImVec2(b.x, btm), c);
        }
        if (selected)
        {
            // Pivot of the frame: the point at the sprite's position.
            const ImVec2 p(a.x + (b.x - a.x) * sheet.pivot.x, a.y + (b.y - a.y) * sheet.pivot.y);
            draw->AddLine(ImVec2(p.x - 6.f, p.y), ImVec2(p.x + 6.f, p.y), IM_COL32(80, 220, 255, 255), 1.5f);
            draw->AddLine(ImVec2(p.x, p.y - 6.f), ImVec2(p.x, p.y + 6.f), IM_COL32(80, 220, 255, 255), 1.5f);
            draw->AddCircle(p, 3.f, IM_COL32(80, 220, 255, 255));
        }
    }
    ImGui::EndChild();
}

} // namespace

void DrawSpriteEditorWindow(EditorFrameContext& ctx)
{
    State& s = Get();
    SheetDocument& doc = s.document;
    if (!s.spriteEditorOpen)
    {
        if (doc.Dirty())
            (void)SaveDocument(ctx);   // closing keeps the changes
        return;
    }
    if (const auto* viewport = ImGui::FindWindowSettingsByID(ImHashStr("Viewport##editor"));
        viewport && viewport->DockId && ImGui::DockBuilderGetNode(viewport->DockId))
        ImGui::SetNextWindowDockID(viewport->DockId, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(960.f, 600.f), ImGuiCond_FirstUseEver);
    const ImGuiWindowFlags flags = PrepareEditorWindowPlacement(s.spriteEditorPlacement);
    if (s.focusSpriteEditor)
    {
        ImGui::SetNextWindowFocus();
        s.focusSpriteEditor = false;
    }
    const std::string title = std::string(ICON_LC_IMAGE "  ") + Translate("sprite2d.editor_title") +
                              (doc.Dirty() ? " *" : "") + "###editor_sprite2d";
    const bool visible = ImGui::Begin(title.c_str(), &s.spriteEditorOpen, flags);
    if (visible)
    {
        DrawEditorWindowSizeButton(s.spriteEditorPlacement);
        if (doc.path.empty())
        {
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextUnformatted(Translate("sprite2d.editor_empty_hint"));
            ImGui::PopTextWrapPos();
            if (ctx.assetPipeline && EditorSectionButton(Label("sprite2d.new_sheet", "sheet_new").c_str()))
                (void)CreateSpriteSheet(ctx, ctx.assetPipeline->GetAssetRoot() / "sprites", {});
        }
        else
        {
            // Status line and the one main action.
            if (!doc.error.empty())
                ImGui::TextColored(theme::kWarning, "%s", doc.error.c_str());
            else if (doc.Dirty())
                ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.status_unsaved"));
            else
                ImGui::TextColored(theme::kSuccess, "%s", Translate("sprite2d.status_saved"));
            ImGui::SameLine();
            ImGui::TextDisabled("%s", doc.path.c_str());
            ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - 150.f));
            ImGui::BeginDisabled(!doc.Dirty());
            const std::string save = std::string(ICON_LC_SAVE "  ") + Translate("sprite2d.save");
            if (EditorActionButton(save.c_str(), ImVec2(140.f, 0.f), EditorButtonTone::Primary))
                (void)SaveDocument(ctx);
            ImGui::EndDisabled();
            if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S) &&
                ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && doc.Dirty())
                (void)SaveDocument(ctx);

            if (doc.sheet.image.empty())
            {
                ImGui::PushTextWrapPos(0.f);
                ImGui::TextDisabled("%s", Translate("sprite2d.editor_help"));
                ImGui::PopTextWrapPos();
            }
            const float left = std::clamp(ImGui::GetContentRegionAvail().x * 0.36f, 280.f, 420.f);
            ImGui::BeginChild("##sheet_settings", ImVec2(left, 0.f), ImGuiChildFlags_None);
            DrawSheetSettings(ctx, doc);
            DrawClipList(ctx, doc);
            DrawTileSection(ctx, doc);
            ImGui::EndChild();
            ImGui::SameLine();
            ImGui::BeginChild("##sheet_preview", ImVec2(0.f, 0.f), ImGuiChildFlags_None);
            DrawSheetPreview(ctx, doc);
            ImGui::EndChild();
        }
    }
    ImGui::End();
}

namespace {

// Renames the layer in every sprite of the scene, as one undo step.
void RenameLayerInScene(EditorFrameContext& ctx, const std::string& from, const std::string& to)
{
    std::vector<EditorComponentTarget> targets;
    std::as_const(ctx.world).View<sprite2d::SpriteComponent>([&](EntityID id, const sprite2d::SpriteComponent& sprite) {
        if (sprite.sortingLayer == from)
            targets.push_back({id, ComponentTypeID<sprite2d::SpriteComponent>::Get()});
    });
    if (targets.empty())
        return;
    EditComponents(ctx, "history.rename_sorting_layer", targets, [&] {
        for (const EditorComponentTarget& target : targets)
            if (auto* sprite = ctx.world.Get<sprite2d::SpriteComponent>(target.entity))
                sprite->sortingLayer = to;
    });
}

void DrawLayerList(EditorFrameContext& ctx)
{
    State& s = Get();
    auto& layers = s.layers.layers;
    static std::vector<std::string> editNames;   // text while a name is typed
    editNames.resize(layers.size());

    bool changed = false;
    int moveUp = -1, moveDown = -1, remove = -1;
    if (ImGui::BeginTable("##sorting_layers", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                                       ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn(Translate("sprite2d.layer_name"), ImGuiTableColumnFlags_WidthStretch, 1.f);
        ImGui::TableSetupColumn(Translate("sprite2d.y_sort"), ImGuiTableColumnFlags_WidthFixed, 64.f);
        ImGui::TableSetupColumn(Translate("sprite2d.lit"), ImGuiTableColumnFlags_WidthFixed, 56.f);
        ImGui::TableSetupColumn("##order", ImGuiTableColumnFlags_WidthFixed, 56.f);
        ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_WidthFixed, 28.f);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < layers.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            char buffer[128];
            const std::string& shown = editNames[i].empty() ? layers[i].name : editNames[i];
            std::snprintf(buffer, sizeof(buffer), "%s", shown.c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputText("##name", buffer, sizeof(buffer)))
                editNames[i] = buffer;
            if (ImGui::IsItemDeactivatedAfterEdit())
            {
                std::string name = editNames[i];
                editNames[i].clear();
                const bool taken = std::any_of(layers.begin(), layers.end(),
                                               [&](const sprite2d::SpriteLayer& l) { return l.name == name; });
                if (!name.empty() && !taken)
                {
                    RenameLayerInScene(ctx, layers[i].name, name);
                    layers[i].name = name;
                    changed = true;
                }
            }
            else if (!ImGui::IsItemActive())
                editNames[i].clear();
            ImGui::TableNextColumn();
            changed |= ImGui::Checkbox("##ysort", &layers[i].ySort);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Translate("sprite2d.y_sort_tip"));
            ImGui::TableNextColumn();
            changed |= ImGui::Checkbox("##lit", &layers[i].lit);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", Translate("sprite2d.lit_tip"));
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(i == 0u);
            if (ImGui::SmallButton(ICON_LC_CHEVRON_UP))
                moveUp = static_cast<int>(i);
            ImGui::EndDisabled();
            ImGui::SameLine(0.f, 2.f);
            ImGui::BeginDisabled(i + 1u >= layers.size());
            if (ImGui::SmallButton(ICON_LC_CHEVRON_DOWN))
                moveDown = static_cast<int>(i);
            ImGui::EndDisabled();
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(layers.size() <= 1u);
            if (ImGui::SmallButton(ICON_LC_TRASH_2))
                remove = static_cast<int>(i);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", Translate("sprite2d.remove_layer_tip"));
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (moveUp > 0)
    {
        std::swap(layers[static_cast<size_t>(moveUp)], layers[static_cast<size_t>(moveUp) - 1u]);
        changed = true;
    }
    if (moveDown >= 0 && static_cast<size_t>(moveDown) + 1u < layers.size())
    {
        std::swap(layers[static_cast<size_t>(moveDown)], layers[static_cast<size_t>(moveDown) + 1u]);
        changed = true;
    }
    if (remove >= 0 && layers.size() > 1u)
    {
        layers.erase(layers.begin() + remove);
        changed = true;
    }
    const std::string add = std::string(ICON_LC_PLUS "  ") + Translate("sprite2d.add_layer");
    if (EditorSectionButton(add.c_str(), -1.f))
    {
        std::string name = "Layer";
        for (int n = 1; std::any_of(layers.begin(), layers.end(), [&](const sprite2d::SpriteLayer& l) { return l.name == name; }); ++n)
            name = "Layer " + std::to_string(n);
        layers.push_back(sprite2d::SpriteLayer{name});
        changed = true;
    }
    if (changed && !SaveLayers(ctx))
        ctx.lastFileMessage = Translate("status.save_failed");
}

// Names of the collision layers: only named ones are listed, "+" names the next free one.
void DrawCollisionLayerList(EditorFrameContext& ctx)
{
    auto& names = Get().layers.collisionNames;
    static std::array<std::string, sprite2d::kCollider2DLayerCount> editNames;
    bool changed = false;
    int remove = -1;
    if (ImGui::BeginTable("##collision_layers", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                                        ImGuiTableFlags_SizingStretchProp))
    {
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 28.f);
        ImGui::TableSetupColumn(Translate("sprite2d.layer_name"), ImGuiTableColumnFlags_WidthStretch, 1.f);
        ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_WidthFixed, 28.f);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < names.size(); ++i)
        {
            if (names[i].empty())
                continue;
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%zu", i);
            ImGui::TableNextColumn();
            char buffer[128];
            const std::string& shown = editNames[i].empty() ? names[i] : editNames[i];
            std::snprintf(buffer, sizeof(buffer), "%s", shown.c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputText("##name", buffer, sizeof(buffer)))
                editNames[i] = buffer;
            if (ImGui::IsItemDeactivatedAfterEdit())
            {
                if (!editNames[i].empty())
                {
                    names[i] = editNames[i];
                    changed = true;
                }
                editNames[i].clear();
            }
            else if (!ImGui::IsItemActive())
                editNames[i].clear();
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(i == 0u);
            if (ImGui::SmallButton(ICON_LC_TRASH_2))
                remove = static_cast<int>(i);
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (remove > 0)
    {
        names[static_cast<size_t>(remove)].clear();
        changed = true;
    }
    const auto freeSlot = std::find_if(names.begin(), names.end(), [](const std::string& n) { return n.empty(); });
    ImGui::BeginDisabled(freeSlot == names.end());
    const std::string add = std::string(ICON_LC_PLUS "  ") + Translate("sprite2d.add_collision_layer");
    if (EditorSectionButton(add.c_str(), -1.f) && freeSlot != names.end())
    {
        *freeSlot = "Layer " + std::to_string(freeSlot - names.begin());
        changed = true;
    }
    ImGui::EndDisabled();
    if (changed && !SaveLayers(ctx))
        ctx.lastFileMessage = Translate("status.save_failed");
}

} // namespace

void DrawSettingsWindow(EditorFrameContext& ctx)
{
    State& s = Get();
    if (!s.settingsOpen)
        return;
    ImGui::SetNextWindowSize(ImVec2(460.f, 420.f), ImGuiCond_FirstUseEver);
    const ImGuiWindowFlags flags = PrepareEditorWindowPlacement(s.settingsPlacement);
    const std::string title = std::string(ICON_LC_LAYERS "  ") + Translate("sprite2d.settings_title") + "###editor_2d_settings";
    if (ImGui::Begin(title.c_str(), &s.settingsOpen, flags))
    {
        DrawEditorWindowSizeButton(s.settingsPlacement);
        if (!s.layersError.empty())
            ImGui::TextColored(theme::kWarning, "%s", s.layersError.c_str());
        ImGui::TextUnformatted(Translate("sprite2d.sorting_layers"));
        ImGui::PushTextWrapPos(0.f);
        ImGui::TextDisabled("%s", Translate("sprite2d.sorting_layers_help"));
        ImGui::PopTextWrapPos();
        if (!ctx.assetPipeline)
            ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.no_project"));
        else
        {
            DrawLayerList(ctx);
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextUnformatted(Translate("sprite2d.collision_layers"));
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextDisabled("%s", Translate("sprite2d.collision_layers_help"));
            ImGui::PopTextWrapPos();
            DrawCollisionLayerList(ctx);
        }
    }
    ImGui::End();
}

#else

bool DrawSheetFrame(EditorFrameContext&, const sprite2d::SpriteSheet&, uint32_t, const math::Vec2&, const math::Vec2&, bool)
{
    return false;
}
void DrawSpriteEditorWindow(EditorFrameContext&) {}
void DrawSettingsWindow(EditorFrameContext&) {}

#endif

} // namespace engine::renderer::addons::editor::editor2d
