// =============================================================================
// KROM Engine - addons/editor2d/Editor2DInspector.cpp
// Inspector sections "Sprite" and "Camera 2D" (doc/EDITOR_UI_RULES.md).
// =============================================================================
#include "addons/editor2d/Editor2DInternal.hpp"
#include "addons/editor2d/Editor2DUndo.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

#include "addons/editor/EditorComponentClipboard.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorValueClipboard.hpp"
#include "core/PathUtf8.hpp"

#include <algorithm>
#include <cstdio>
#include <functional>

namespace engine::renderer::addons::editor {
// A pasted animator starts like a new one (the runtime state is not copied).
template<>
inline void FixupPastedComponent<sprite2d::SpriteAnimatorComponent>(sprite2d::SpriteAnimatorComponent& a,
                                                                  const sprite2d::SpriteAnimatorComponent*)
{
    const sprite2d::SpriteAnimatorComponent fresh;
    a.playing = fresh.playing;
    a.step = fresh.step;
    a.time = fresh.time;
    a.started = fresh.started;
    a.finished = fresh.finished;
    a.stepEntered = fresh.stepEntered;
}
} // namespace engine::renderer::addons::editor

namespace engine::renderer::addons::editor::editor2d {

using namespace detail;

namespace {

constexpr ImU32 kSpriteColor = IM_COL32(120, 210, 170, 255);

// CameraComponent has no operator==: the fields the Camera 2D section edits.
struct CameraBackgroundEqual
{
    bool operator()(const CameraComponent& a, const CameraComponent& b) const noexcept
    {
        return a.backgroundMode == b.backgroundMode && a.clearColor == b.clearColor;
    }
};

std::string Label(const char* key, const char* id)
{
    return TranslateLabel(key, id);
}

std::string ShownPath(const std::string& path)
{
    return path.empty() ? std::string(Translate("common.none")) : PathToUtf8(PathFromUtf8(path).filename());
}

std::string NormalPath(const std::string& path)
{
    return PathToGenericUtf8(PathFromUtf8(path).lexically_normal());
}

// Accepts a picture from the asset browser on the last item (the asset field takes .sprite).
std::string AcceptPictureDrop()
{
    std::string dropped;
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kTexturePayload))
            dropped.assign(static_cast<const char*>(payload->Data), static_cast<size_t>(payload->DataSize));
        ImGui::EndDragDropTarget();
    }
    while (!dropped.empty() && dropped.back() == '\0')
        dropped.pop_back();
    return dropped;
}

void DrawFramePreview(EditorFrameContext& ctx, const sprite2d::SpriteSheet& sheet, uint32_t frame)
{
    const float size = std::min(ImGui::GetContentRegionAvail().x, 96.f);
    if (size < 8.f)
        return;
    const ImVec2 min = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, ImVec2(min.x + size, min.y + size), ImGui::GetColorU32(ImGuiCol_FrameBg), 3.f);
    if (!DrawSheetFrame(ctx, sheet, frame, {min.x + 2.f, min.y + 2.f}, {size - 4.f, size - 4.f}))
        draw->AddText(ImVec2(min.x + 6.f, min.y + 6.f), ImGui::GetColorU32(ImGuiCol_TextDisabled), "...");
    ImGui::Dummy(ImVec2(size, size));
}

} // namespace

void DrawSpriteSection(EditorFrameContext& ctx, EntityID entity)
{
    if (!std::as_const(ctx.world).Get<sprite2d::SpriteComponent>(entity))
        return;
    SyncProject(ctx);
    const bool open = EditorComponentHeader(Label("component.sprite", "sprite_hdr").c_str(), ICON_LC_IMAGE, kSpriteColor);
    if (BeginEditorComponentMenu("##sprite_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<sprite2d::SpriteComponent>(ctx, entity, "component.sprite");
        ImGui::Separator();
        if (ImGui::MenuItem(Label("sprite2d.remove_sprite", "sprite_remove").c_str()))
        {
            EditComponents<sprite2d::SpriteComponent>(ctx, "history.remove_component", entity,
                                                      [&] { ctx.world.Remove<sprite2d::SpriteComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;

    UndoScope<sprite2d::SpriteComponent> undo(ctx, entity, "sprite", "history.edit_sprite");
    auto* sprite = ctx.world.Get<sprite2d::SpriteComponent>(entity);
    State& s = Get();

    // 1. What is going on: a missing or unreadable picture.
    const auto sheet = SheetOf(ctx, sprite->image);
    const auto picture = PictureOf(sprite->image);
    if (sprite->image.empty())
        ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.status_no_image"));
    else if (!sheet || !picture)
        ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.status_missing"));

    // 2. The picture: a .sprite sheet or a plain picture, both dropped from the asset browser.
    {
        bool clear = false;
        bool edit = false;
        std::string pictureDrop;
        EditorAssetFieldOptions options;
        options.payload = kSpritePayload;
        options.hint = Translate("sprite2d.image_hint");
        if (sprite2d::IsSpriteSheetPath(sprite->image))
        {
            options.actionIcon = ICON_LC_EXTERNAL_LINK;
            options.actionTip = Translate("sprite2d.open_in_editor");
        }
        options.menu = [&] {
            if (!sprite->image.empty())
                clear = ImGui::MenuItem(Label("common.remove", "sprite_image_clear").c_str());
            if (!sprite->image.empty() && !sprite2d::IsSpriteSheetPath(sprite->image))
                edit = ImGui::MenuItem(Label("sprite2d.sheet_from_picture", "sprite_make_sheet").c_str());
        };
        options.afterField = [&] { pictureDrop = AcceptPictureDrop(); };
        const EditorAssetFieldResult field = EditorAssetField(
            ctx, Label("sprite2d.image", "sprite_image").c_str(), ShownPath(sprite->image), sprite->image, options);
        if (!field.dropped.empty())
            sprite->image = NormalPath(field.dropped);
        if (!pictureDrop.empty() && IsPicturePath(PathFromUtf8(pictureDrop)))
            sprite->image = NormalPath(pictureDrop);
        if (clear)
            sprite->image.clear();
        if (field.action)
            (void)OpenSpriteSheet(ctx, sprite->image);
        if (edit && ctx.assetPipeline)
        {
            const std::string created = CreateSpriteSheet(
                ctx, (ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(sprite->image)).parent_path(), sprite->image);
            if (!created.empty())
                sprite->image = created;
        }
        if (!field.dropped.empty() || !pictureDrop.empty() || clear || edit)
            undo.CommitOnExit();
    }

    // Frame of the sheet, with the picture it shows.
    const uint32_t frames = picture ? sprite2d::SpriteFrameCount(picture->sheet, picture->width, picture->height) : 1u;
    if (frames > 1u)
    {
        int frame = static_cast<int>(std::min(sprite->frame, frames - 1u));
        char format[32];
        std::snprintf(format, sizeof(format), "%%d / %u", frames - 1u);
        if (value_ui::SliderInt(Label("sprite2d.frame", "sprite_frame").c_str(), &frame, 0, static_cast<int>(frames - 1u), format))
            sprite->frame = static_cast<uint32_t>(std::max(frame, 0));
    }
    if (sheet && picture)
    {
        value_ui::RowLabel(Translate("sprite2d.preview"));
        DrawFramePreview(ctx, picture->sheet, sprite->frame);
    }

    // 3. Settings, most used first.
    {
        // 9-slice: corners keep their size, the middle stretches (panels, buttons).
        const char* items[] = {Translate("sprite2d.draw_simple"), Translate("sprite2d.draw_sliced")};
        const char* tips[] = {Translate("sprite2d.draw_simple_tip"), Translate("sprite2d.draw_sliced_tip")};
        int mode = static_cast<int>(sprite->drawMode);
        if (value_ui::Segmented(Label("sprite2d.draw_mode", "sprite_draw_mode").c_str(), &mode, items, 2, tips))
        {
            sprite->drawMode = static_cast<sprite2d::SpriteDrawMode>(std::clamp(mode, 0, 1));
            // Starts at the size of the frame.
            sprite2d::SpriteFrameRect rect;
            if (sprite->drawMode == sprite2d::SpriteDrawMode::Sliced && picture &&
                sprite2d::SpriteFrame(picture->sheet, picture->width, picture->height, sprite->frame, rect))
            {
                const float ppu = picture->sheet.pixelsPerUnit > 0.f ? picture->sheet.pixelsPerUnit : 100.f;
                sprite->size = {static_cast<float>(rect.width) / ppu, static_cast<float>(rect.height) / ppu};
            }
            undo.CommitOnExit();
        }
        if (sprite->drawMode == sprite2d::SpriteDrawMode::Sliced)
        {
            const float ppu = picture && picture->sheet.pixelsPerUnit > 0.f ? picture->sheet.pixelsPerUnit : 100.f;
            float size[2] = {sprite->size.x * ppu, sprite->size.y * ppu};
            if (value_ui::DragFloat2(Label("sprite2d.slice_size", "sprite_slice_size").c_str(), size, 1.f, 0.f, 100000.f, "%.0f px"))
                sprite->size = {std::max(size[0], 0.f) / ppu, std::max(size[1], 0.f) / ppu};
            if (ImGui::IsItemHovered())
                value_ui::HintTooltip(Translate("sprite2d.slice_size_tip"));
            if (picture && !picture->sheet.sliceLeft && !picture->sheet.sliceTop && !picture->sheet.sliceRight &&
                !picture->sheet.sliceBottom)
                ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.status_no_slice"));
        }
    }
    value_ui::ColorEdit4(Label("sprite2d.color", "sprite_color").c_str(), &sprite->color.x);
    value_ui::Checkbox(Label("sprite2d.flip_x", "sprite_flip_x").c_str(), &sprite->flipX);
    value_ui::Checkbox(Label("sprite2d.flip_y", "sprite_flip_y").c_str(), &sprite->flipY);
    {
        const char* items[] = {Translate("sprite2d.blend_alpha"), Translate("sprite2d.blend_additive"),
                               Translate("sprite2d.blend_multiply")};
        const char* tips[] = {Translate("sprite2d.blend_alpha_tip"), Translate("sprite2d.blend_additive_tip"),
                              Translate("sprite2d.blend_multiply_tip")};
        int blend = static_cast<int>(sprite->blend);
        if (value_ui::Segmented(Label("sprite2d.blend", "sprite_blend").c_str(), &blend, items, 3, tips))
        {
            sprite->blend = static_cast<sprite2d::SpriteBlend>(std::clamp(blend, 0, 2));
            undo.CommitOnExit();
        }
    }
    {
        // Sorting layer: names of the project; an unknown name is shown as it is.
        std::vector<std::string> names;
        for (const sprite2d::SpriteLayer& layer : s.layers.layers)
            names.push_back(layer.name);
        int current = -1;
        for (size_t i = 0; i < names.size(); ++i)
            if (names[i] == sprite->sortingLayer)
                current = static_cast<int>(i);
        if (current < 0)
        {
            names.push_back(sprite->sortingLayer + " (?)");
            current = static_cast<int>(names.size() - 1u);
        }
        const std::string editLayers = std::string(ICON_LC_LAYERS "  ") + Translate("sprite2d.edit_layers");
        std::vector<const char*> items;
        for (const std::string& name : names)
            items.push_back(name.c_str());
        items.push_back(editLayers.c_str());
        int chosen = current;
        if (value_ui::Combo(Label("sprite2d.layer", "sprite_layer").c_str(), &chosen, items.data(),
                            static_cast<int>(items.size())) && chosen != current)
        {
            if (chosen == static_cast<int>(items.size()) - 1)
                s.settingsOpen = true;
            else if (static_cast<size_t>(chosen) < s.layers.layers.size())
            {
                sprite->sortingLayer = s.layers.layers[static_cast<size_t>(chosen)].name;
                undo.CommitOnExit();
            }
        }
    }
    {
        int order = sprite->order;
        if (value_ui::DragInt(Label("sprite2d.order", "sprite_order").c_str(), &order, 0.2f))
            sprite->order = order;
        if (ImGui::IsItemHovered())
            value_ui::HintTooltip(Translate("sprite2d.order_tip"));
    }
    value_ui::Checkbox(Label("sprite2d.visible", "sprite_visible").c_str(), &sprite->visible);
}

void DrawSpriteAnimatorSection(EditorFrameContext& ctx, EntityID entity)
{
    if (!std::as_const(ctx.world).Get<sprite2d::SpriteAnimatorComponent>(entity))
        return;
    SyncProject(ctx);
    const bool open = EditorComponentHeader(Label("component.sprite_animator", "sprite_anim_hdr").c_str(),
                                            ICON_LC_PLAY, kSpriteColor);
    if (BeginEditorComponentMenu("##sprite_anim_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<sprite2d::SpriteAnimatorComponent>(ctx, entity, "component.sprite_animator");
        ImGui::Separator();
        if (ImGui::MenuItem(Label("sprite2d.remove_animator", "sprite_anim_remove").c_str()))
        {
            EditComponents<sprite2d::SpriteAnimatorComponent>(
                ctx, "history.remove_component", entity,
                [&] { ctx.world.Remove<sprite2d::SpriteAnimatorComponent>(entity); });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;

    UndoScope<sprite2d::SpriteAnimatorComponent> undo(ctx, entity, "sprite_animator", "history.edit_sprite_animator");
    auto* animator = ctx.world.Get<sprite2d::SpriteAnimatorComponent>(entity);
    const auto* sprite = std::as_const(ctx.world).Get<sprite2d::SpriteComponent>(entity);
    const auto sheet = sprite ? SheetOf(ctx, sprite->image) : std::nullopt;
    const bool editable = sprite && sprite2d::IsSpriteSheetPath(sprite->image);

    // 1. What is going on: no sprite, no clips, an unknown clip.
    if (!sprite)
        ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.anim_status_no_sprite"));
    else if (!editable)
        ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.anim_status_no_sheet"));
    else if (sheet && sheet->clips.empty())
        ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.anim_status_no_clips"));
    else if (sheet && !animator->clip.empty() && !sprite2d::FindSpriteClip(*sheet, animator->clip))
        ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.anim_status_unknown_clip"));

    // 2. The clip: names of the sheet; an unknown name is shown as it is.
    {
        std::vector<std::string> names{Translate("common.none")};
        if (sheet)
            for (const sprite2d::SpriteClip& clip : sheet->clips)
                names.push_back(clip.name);
        int current = 0;
        for (size_t i = 1; i < names.size(); ++i)
            if (names[i] == animator->clip)
                current = static_cast<int>(i);
        if (current == 0 && !animator->clip.empty())
        {
            names.push_back(animator->clip + " (?)");
            current = static_cast<int>(names.size() - 1u);
        }
        std::vector<const char*> items;
        for (const std::string& name : names)
            items.push_back(name.c_str());
        int chosen = current;
        if (value_ui::Combo(Label("sprite2d.clip", "sprite_anim_clip").c_str(), &chosen, items.data(),
                            static_cast<int>(items.size())) && chosen != current)
        {
            if (chosen == 0)
                animator->clip.clear();
            else if (sheet && static_cast<size_t>(chosen) <= sheet->clips.size())
                animator->clip = sheet->clips[static_cast<size_t>(chosen) - 1u].name;
            undo.CommitOnExit();
        }
    }
    if (editable)
    {
        value_ui::RowLabel("");
        if (EditorSectionButton((std::string(ICON_LC_PLAY "  ") + Translate("sprite2d.edit_clips")).c_str()))
        {
            (void)OpenSpriteSheet(ctx, sprite->image);
            Get().document.selectedClip = -1;
            if (sheet)
                for (size_t i = 0; i < sheet->clips.size(); ++i)
                    if (sheet->clips[i].name == animator->clip)
                        Get().document.selectedClip = static_cast<int>(i);
        }
    }

    // 3. Settings.
    value_ui::Checkbox(Label("sprite2d.play_on_start", "sprite_anim_autoplay").c_str(), &animator->playOnStart);
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate("sprite2d.play_on_start_tip"));
    value_ui::DragFloat(Label("sprite2d.anim_speed", "sprite_anim_speed").c_str(), &animator->speed, 0.01f, 0.f, 10.f,
                        "%.2fx", ImGuiSliderFlags_AlwaysClamp);
}

void DrawCamera2DSection(EditorFrameContext& ctx, EntityID entity)
{
    if (!std::as_const(ctx.world).Get<sprite2d::Camera2DComponent>(entity))
        return;
    const bool open = EditorComponentHeader(Label("component.camera_2d", "camera2d_hdr").c_str(), ICON_LC_SQUARE_DASHED,
                                            IM_COL32(105, 170, 245, 255));
    if (BeginEditorComponentMenu("##camera2d_hdr_ctx"))
    {
        DrawComponentClipboardMenuItems<sprite2d::Camera2DComponent>(ctx, entity, "component.camera_2d");
        ImGui::Separator();
        if (ImGui::MenuItem(Label("sprite2d.remove_camera", "camera2d_remove").c_str()))
        {
            EditComponents<sprite2d::Camera2DComponent, CameraComponent>(ctx, "history.remove_component", entity, [&] {
                (void)sprite2d::SetCamera3D(ctx.world, entity, 60.f);
                ctx.world.Remove<sprite2d::Camera2DComponent>(entity);
            });
            ImGui::EndPopup();
            return;
        }
        ImGui::EndPopup();
    }
    if (!open)
        return;

    UndoScope<sprite2d::Camera2DComponent> undo(ctx, entity, "camera_2d", "history.edit_camera_2d");
    auto* camera2d = ctx.world.Get<sprite2d::Camera2DComponent>(entity);
    const auto* camera = std::as_const(ctx.world).Get<CameraComponent>(entity);

    // 1. Status.
    if (!camera)
        ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.status_no_camera"));
    else if (!camera->isMainCamera)
        ImGui::TextColored(theme::kWarning, "%s", Translate("sprite2d.status_not_main"));
    else
        ImGui::TextColored(theme::kSuccess, "%s", Translate("sprite2d.status_main_camera"));

    // 2. Action: back to the start view (virtual 0,0 top left).
    if (camera && EditorSectionButton(Label("sprite2d.camera_home", "camera2d_home").c_str(), -1.f))
    {
        const sprite2d::Camera2DComponent settings = *camera2d;
        EditComponents<TransformComponent>(ctx, "history.edit_camera_2d", entity, [&] {
            if (auto* transform = ctx.world.Get<TransformComponent>(entity))
            {
                const math::Vec3 home = sprite2d::Camera2DHome(settings, transform->localPosition.z > 0.f ? transform->localPosition.z : 10.f);
                transform->localPosition = home;
                transform->localRotation = math::Quat::Identity();
                transform->dirty = true;
            }
        });
    }

    // 3. Settings.
    {
        struct Preset { const char* name; uint32_t w, h; };
        static constexpr Preset kPresets[] = {
            {"320 x 240", 320u, 240u},   {"640 x 480", 640u, 480u},     {"800 x 600", 800u, 600u},
            {"1280 x 720", 1280u, 720u}, {"1920 x 1080", 1920u, 1080u}, {"480 x 270", 480u, 270u},
        };
        std::vector<std::string> names;
        int current = -1;
        for (size_t i = 0; i < std::size(kPresets); ++i)
        {
            names.emplace_back(kPresets[i].name);
            if (kPresets[i].w == camera2d->virtualWidth && kPresets[i].h == camera2d->virtualHeight)
                current = static_cast<int>(i);
        }
        names.emplace_back(Translate("sprite2d.resolution_custom"));
        if (current < 0)
            current = static_cast<int>(names.size() - 1u);
        std::vector<const char*> items;
        for (const std::string& name : names)
            items.push_back(name.c_str());
        int chosen = current;
        if (value_ui::Combo(Label("sprite2d.resolution", "camera2d_preset").c_str(), &chosen, items.data(),
                            static_cast<int>(items.size())) &&
            chosen != current && static_cast<size_t>(chosen) < std::size(kPresets))
        {
            camera2d->virtualWidth = kPresets[chosen].w;
            camera2d->virtualHeight = kPresets[chosen].h;
            undo.CommitOnExit();
        }
    }
    {
        int size[2] = {static_cast<int>(camera2d->virtualWidth), static_cast<int>(camera2d->virtualHeight)};
        if (value_ui::DragInt(Label("sprite2d.width", "camera2d_w").c_str(), &size[0], 1.f, 16, 16384))
            camera2d->virtualWidth = static_cast<uint32_t>(std::clamp(size[0], 16, 16384));
        if (value_ui::DragInt(Label("sprite2d.height", "camera2d_h").c_str(), &size[1], 1.f, 16, 16384))
            camera2d->virtualHeight = static_cast<uint32_t>(std::clamp(size[1], 16, 16384));
    }
    {
        const char* items[] = {Translate("sprite2d.stretch_pixel"), Translate("sprite2d.stretch_fit"),
                               Translate("sprite2d.stretch_expand")};
        const char* tips[] = {Translate("sprite2d.stretch_pixel_tip"), Translate("sprite2d.stretch_fit_tip"),
                              Translate("sprite2d.stretch_expand_tip")};
        int stretch = static_cast<int>(camera2d->stretch);
        if (value_ui::Segmented(Label("sprite2d.stretch", "camera2d_stretch").c_str(), &stretch, items, 3, tips))
        {
            camera2d->stretch = static_cast<sprite2d::Stretch2D>(std::clamp(stretch, 0, 2));
            undo.CommitOnExit();
        }
    }
    value_ui::DragFloat(Label("sprite2d.ppu", "camera2d_ppu").c_str(), &camera2d->pixelsPerUnit, 0.5f, 1.f, 10000.f, "%.1f");
    camera2d->pixelsPerUnit = std::clamp(camera2d->pixelsPerUnit, 1.f, 10000.f);
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate("sprite2d.ppu_tip"));
    value_ui::Checkbox(Label("sprite2d.pixel_snap", "camera2d_snap").c_str(), &camera2d->pixelSnap);
    if (ImGui::IsItemHovered())
        value_ui::HintTooltip(Translate("sprite2d.pixel_snap_tip"));

    // The camera fields that still matter in 2D (the Camera section is hidden).
    if (camera)
    {
        ImGui::Separator();
        bool active = camera->isMainCamera;
        if (value_ui::Checkbox(Label("camera.active", "camera2d_active").c_str(), &active))
        {
            std::vector<EditorComponentTarget> targets{{entity, ComponentTypeID<CameraComponent>::Get()}};
            std::as_const(ctx.world).View<CameraComponent>([&](EntityID other, const CameraComponent& candidate) {
                if (active && other != entity && candidate.isMainCamera)
                    targets.push_back({other, ComponentTypeID<CameraComponent>::Get()});
            });
            EditComponents(ctx, "history.active_camera", targets, [&] {
                if (active)
                    SetExclusiveMainCamera(ctx, entity);
                else if (auto* edit = ctx.world.Get<CameraComponent>(entity))
                    edit->isMainCamera = false;
            });
        }
        UndoScope<CameraComponent, CameraBackgroundEqual> cameraUndo(ctx, entity, "camera_2d_background", "history.background_color");
        auto* edit = ctx.world.Get<CameraComponent>(entity);
        int mode = static_cast<int>(edit->backgroundMode);
        const char* modes[] = {Translate("camera.solid"), "Skybox"};
        if (value_ui::Segmented(Label("settings.background", "camera2d_bg_mode").c_str(), &mode, modes, 2))
        {
            edit->backgroundMode = static_cast<BackgroundMode>(std::clamp(mode, 0, 1));
            cameraUndo.CommitOnExit();
        }
        if (edit->backgroundMode == BackgroundMode::ClearColor)
            value_ui::ColorEdit4(Label("field.color", "camera2d_bg_color").c_str(), edit->clearColor.data());
    }
}

} // namespace engine::renderer::addons::editor::editor2d

#else

namespace engine::renderer::addons::editor::editor2d {
void DrawSpriteSection(EditorFrameContext&, EntityID) {}
void DrawSpriteAnimatorSection(EditorFrameContext&, EntityID) {}
void DrawCamera2DSection(EditorFrameContext&, EntityID) {}
} // namespace engine::renderer::addons::editor::editor2d

#endif
