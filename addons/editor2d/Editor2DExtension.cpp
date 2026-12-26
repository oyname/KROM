// =============================================================================
// KROM Engine - addons/editor2d/Editor2DExtension.cpp
// The editor extension: registration, drawing in the views, picking, helper
// lines in the viewport, "Create" entries and the .sprite asset type.
// =============================================================================
#include "addons/editor2d/Editor2D.hpp"
#include "addons/editor2d/Editor2DInternal.hpp"

#include "addons/camera/CameraComponents.hpp"
#include "addons/debug_draw/DebugDraw.hpp"
#include "addons/editor/EditorAssetBrowser.hpp"
#include "addons/editor/EditorCommands.hpp"
#include "addons/editor/EditorComponents.hpp"
#include "addons/editor/EditorLocalization.hpp"
#include "addons/sprite2d/SpriteSerialization.hpp"
#include "assets/AssetPipeline.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/AtomicTextFile.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/Components.hpp"
#include "ecs/HierarchyState.hpp"
#include "ecs/World.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/RenderFrameTypes.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI
#include "addons/editor/EditorIcons.hpp"
#include "imgui.h"
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <memory>

namespace engine::renderer::addons::editor::editor2d {

State& Get()
{
    static State state;
    return state;
}

std::optional<std::string> ReadAssetText(const EditorFrameContext& ctx, const std::string& relativePath)
{
    if (!ctx.assetPipeline || relativePath.empty())
        return std::nullopt;
    std::FILE* file = OpenFileUtf8(ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(relativePath), "rb");
    if (!file)
        return std::nullopt;
    std::string text;
    char buffer[4096];
    for (size_t read; (read = std::fread(buffer, 1u, sizeof(buffer), file)) > 0u;)
        text.append(buffer, read);
    std::fclose(file);
    return text;
}

bool WriteAssetText(EditorFrameContext& ctx, const std::string& relativePath, const std::string& text)
{
    if (!ctx.assetPipeline || relativePath.empty())
        return false;
    const bool written = WriteTextFileAtomically(ctx.assetPipeline->GetAssetRoot() / PathFromUtf8(relativePath), text);
    if (!written)
        Debug::LogError("Editor2DExtension.cpp: %s cannot be written", relativePath.c_str());
    return written;
}

namespace {

void BindLoaders(sprite2d::SpriteView& view)
{
    view.SetLoaders(
        [](const std::string& path, sprite2d::SpriteImage& image) {
            const State& s = Get();
            return s.pipeline && s.registry && sprite2d::LoadSpriteImage(*s.pipeline, *s.registry, path, image);
        },
        [](const std::string& path) -> std::optional<std::string> {
            const State& s = Get();
            if (!s.pipeline)
                return std::nullopt;
            std::FILE* file = OpenFileUtf8(s.pipeline->GetAssetRoot() / PathFromUtf8(path), "rb");
            if (!file)
                return std::nullopt;
            std::string text;
            char buffer[4096];
            for (size_t read; (read = std::fread(buffer, 1u, sizeof(buffer), file)) > 0u;)
                text.append(buffer, read);
            std::fclose(file);
            return text;
        });
}

} // namespace

void SyncProject(EditorFrameContext& ctx)
{
    State& s = Get();
    s.pipeline = ctx.assetPipeline;
    s.registry = &ctx.registry;
    const std::filesystem::path root = ctx.assetPipeline ? ctx.assetPipeline->GetAssetRoot() : std::filesystem::path{};
    if (root == s.assetRoot)
        return;
    s.assetRoot = root;
    for (sprite2d::SpriteView* view : {&s.sceneView, &s.gameView})
    {
        view->Reset();
        BindLoaders(*view);
    }
    s.layers = sprite2d::SpriteLayers{};
    s.layersError.clear();
    if (const auto text = ReadAssetText(ctx, sprite2d::kSpriteLayersFile))
    {
        if (auto layers = sprite2d::ReadSpriteLayers(*text, &s.layersError))
            s.layers = std::move(*layers);
    }
    s.sceneView.SetLayers(s.layers);
    s.gameView.SetLayers(s.layers);
    s.document = SheetDocument{};
}

std::optional<sprite2d::SpritePicture> PictureOf(const std::string& path)
{
    return path.empty() ? std::nullopt : Get().sceneView.Picture(path);
}

void ReloadAsset(const std::string& path)
{
    State& s = Get();
    s.sceneView.Reload(path);
    s.gameView.Reload(path);
}

bool SaveLayers(EditorFrameContext& ctx)
{
    State& s = Get();
    s.sceneView.SetLayers(s.layers);
    s.gameView.SetLayers(s.layers);
    return WriteAssetText(ctx, sprite2d::kSpriteLayersFile, sprite2d::WriteSpriteLayers(s.layers));
}

bool IsPicturePath(const std::filesystem::path& path)
{
    std::string extension = PathToUtf8(path.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension == ".png" || extension == ".bmp" || extension == ".jpg" || extension == ".jpeg" ||
           extension == ".tga";
}

std::optional<sprite2d::SpriteSheet> SheetOf(const EditorFrameContext& ctx, const std::string& image)
{
    if (image.empty())
        return std::nullopt;
    if (!sprite2d::IsSpriteSheetPath(image))
    {
        sprite2d::SpriteSheet sheet;
        sheet.image = image;
        return sheet;
    }
    State& s = Get();
    if (s.document.path == image)
        return s.document.sheet;   // the sprite editor shows changes before saving
    const auto text = ReadAssetText(ctx, image);
    return text ? sprite2d::ReadSpriteSheet(*text) : std::nullopt;
}

void Add2DCamera(EditorFrameContext& ctx, EntityID entity)
{
    if (!ctx.world.IsAlive(entity) || std::as_const(ctx.world).Get<sprite2d::Camera2DComponent>(entity))
        return;
    EditComponents<sprite2d::Camera2DComponent, CameraComponent, TransformComponent>(
        ctx, "history.add_component", entity, [&] {
            bool anyMain = false;
            std::as_const(ctx.world).View<CameraComponent>([&](EntityID, const CameraComponent& camera) {
                anyMain = anyMain || camera.isMainCamera;
            });
            if (!std::as_const(ctx.world).Get<CameraComponent>(entity))
            {
                CameraComponent camera;
                camera.nearPlane = 0.05f;
                camera.farPlane = 1000.f;
                camera.isMainCamera = !anyMain;
                ctx.world.Add<CameraComponent>(entity, camera);
            }
            const sprite2d::Camera2DComponent settings;
            // The editor shows the virtual size; Play fits it to the Game panel each frame.
            (void)sprite2d::SetCamera2D(ctx.world, entity, settings, settings.virtualWidth, settings.virtualHeight);
        });
}

namespace {

// Sort key of a sprite as BuildSpriteDrawList orders them (higher = in front).
struct FrontKey
{
    uint32_t layer = 0u;
    float yKey = 0.f;
    int32_t order = 0;
    uint32_t entity = 0u;
    bool operator<(const FrontKey& o) const noexcept
    {
        if (layer != o.layer) return layer < o.layer;
        if (yKey != o.yKey) return yKey < o.yKey;
        if (order != o.order) return order < o.order;
        return entity < o.entity;
    }
};

bool BuildQuad(const ecs::World& world, EntityID id, const sprite2d::SpriteComponent& sprite,
               const WorldTransformComponent& transform, sprite2d::SpriteQuad& quad)
{
    if (!sprite.visible || !IsEntityActiveInHierarchy(world, id) || !IsEntityVisibleInHierarchy(world, id))
        return false;
    const auto picture = PictureOf(sprite.image);
    return picture && sprite2d::BuildSpriteQuad(sprite, *picture, transform.matrix, 0.f, quad);
}

bool RayHitsQuad(const math::Vec3& origin, const math::Vec3& direction, const sprite2d::SpriteQuad& quad, float& t)
{
    const math::Vec3 e1 = quad.corners[1] - quad.corners[0];   // top edge
    const math::Vec3 e2 = quad.corners[2] - quad.corners[0];   // left edge
    const math::Vec3 normal = math::Vec3::Cross(e1, e2);
    const float denom = math::Vec3::Dot(direction, normal);
    if (std::abs(denom) < 1e-12f)
        return false;
    t = math::Vec3::Dot(quad.corners[0] - origin, normal) / denom;
    if (t <= 0.f)
        return false;
    const math::Vec3 p = origin + direction * t - quad.corners[0];
    const float u = math::Vec3::Dot(p, e1) / std::max(math::Vec3::Dot(e1, e1), 1e-12f);
    const float v = math::Vec3::Dot(p, e2) / std::max(math::Vec3::Dot(e2, e2), 1e-12f);
    return u >= 0.f && u <= 1.f && v >= 0.f && v <= 1.f;
}

void DrawQuadOutline(engine::addons::debug_draw::DebugDrawRenderer& dd, const math::Vec3 c[4], const math::Vec4& color)
{
    dd.Line(c[0], c[1], color);
    dd.Line(c[1], c[3], color);
    dd.Line(c[3], c[2], color);
    dd.Line(c[2], c[0], color);
}

bool IsSelected(const EditorFrameContext& ctx, EntityID id)
{
    const auto& multi = ctx.state.multiSelection;
    return id == ctx.state.selectedEntity || std::find(multi.begin(), multi.end(), id) != multi.end();
}

std::string RelativeAsset(const EditorFrameContext& ctx, const std::filesystem::path& file)
{
    return ctx.assetPipeline ? ctx.assetPipeline->ToAssetRelative(file) : std::string{};
}

EntityID PlaceSprite(EditorFrameContext& ctx, const std::string& image, const math::Vec3* position, EntityID parent)
{
    const std::string name = image.empty() ? std::string("Sprite") : PathToUtf8(PathFromUtf8(image).stem());
    return CreateEditorEntity(ctx, "history.create_sprite", name.c_str(), parent, [&](EntityID entity) {
        sprite2d::SpriteComponent sprite;
        sprite.image = image;
        ctx.world.Add<sprite2d::SpriteComponent>(entity, sprite);
    }, position);
}

class Editor2DExtension final : public IEditorExtension
{
public:
    const char* Name() const override { return "2d"; }

    void RegisterComponents(ecs::ComponentMetaRegistry& registry) override
    {
        sprite2d::RegisterSprite2DComponents(registry);
    }
    void RegisterSerialization(serialization::SceneSerializer& serializer) override
    {
        sprite2d::RegisterSprite2DSerializationHandlers(serializer);
    }
    void RegisterDeserialization(serialization::SceneDeserializer& deserializer) override
    {
        sprite2d::RegisterSprite2DDeserializationHandlers(deserializer);
    }

    void DuplicateComponents(EditorFrameContext& ctx, EntityID source, EntityID copy) override
    {
        if (const auto* sprite = std::as_const(ctx.world).Get<sprite2d::SpriteComponent>(source))
        {
            const sprite2d::SpriteComponent value = *sprite;
            ctx.world.Add<sprite2d::SpriteComponent>(copy, value);
        }
        if (const auto* camera2d = std::as_const(ctx.world).Get<sprite2d::Camera2DComponent>(source))
        {
            const sprite2d::Camera2DComponent value = *camera2d;
            ctx.world.Add<sprite2d::Camera2DComponent>(copy, value);
        }
        if (const auto* animator = std::as_const(ctx.world).Get<sprite2d::SpriteAnimatorComponent>(source))
        {
            sprite2d::SpriteAnimatorComponent value;
            value.clip = animator->clip;
            value.playOnStart = animator->playOnStart;
            value.speed = animator->speed;
            ctx.world.Add<sprite2d::SpriteAnimatorComponent>(copy, value);
        }
        if (const auto* collider = std::as_const(ctx.world).Get<sprite2d::Collider2DComponent>(source))
        {
            const sprite2d::Collider2DComponent value = *collider;
            ctx.world.Add<sprite2d::Collider2DComponent>(copy, value);
        }
        if (const auto* body = std::as_const(ctx.world).Get<sprite2d::Rigidbody2DComponent>(source))
        {
            const sprite2d::Rigidbody2DComponent value = *body;
            ctx.world.Add<sprite2d::Rigidbody2DComponent>(copy, value);
        }
        if (const auto* map = std::as_const(ctx.world).Get<sprite2d::TilemapComponent>(source))
        {
            const sprite2d::TilemapComponent value = *map;
            ctx.world.Add<sprite2d::TilemapComponent>(copy, value);
        }
        if (const auto* light = std::as_const(ctx.world).Get<sprite2d::Light2DComponent>(source))
        {
            const sprite2d::Light2DComponent value = *light;
            ctx.world.Add<sprite2d::Light2DComponent>(copy, value);
        }
        if (const auto* caster = std::as_const(ctx.world).Get<sprite2d::ShadowCaster2DComponent>(source))
        {
            const sprite2d::ShadowCaster2DComponent value = *caster;
            ctx.world.Add<sprite2d::ShadowCaster2DComponent>(copy, value);
        }
    }

    void AppendAddComponentEntries(std::vector<EditorAddComponentEntry>& entries) override
    {
        entries.push_back({"component.sprite", "Sprite", "sprite2d.add_sprite_tip",
                           [](EditorFrameContext& ctx, EntityID e) {
                               return std::as_const(ctx.world).Get<sprite2d::SpriteComponent>(e) != nullptr;
                           },
                           [](EditorFrameContext& ctx, EntityID e) {
                               EditComponents<sprite2d::SpriteComponent>(ctx, "history.add_component", e, [&] {
                                   ctx.world.Add<sprite2d::SpriteComponent>(e);
                               });
                           }});
        entries.push_back({"component.camera_2d", "Camera 2D", "sprite2d.add_camera_tip",
                           [](EditorFrameContext& ctx, EntityID e) {
                               return std::as_const(ctx.world).Get<sprite2d::Camera2DComponent>(e) != nullptr;
                           },
                           [](EditorFrameContext& ctx, EntityID e) { Add2DCamera(ctx, e); }});
        entries.push_back({"component.collider_2d", "Collider 2D", "collider2d.add_tip",
                           [](EditorFrameContext& ctx, EntityID e) {
                               return std::as_const(ctx.world).Get<sprite2d::Collider2DComponent>(e) != nullptr;
                           },
                           [](EditorFrameContext& ctx, EntityID e) {
                               EditComponents<sprite2d::Collider2DComponent>(ctx, "history.add_component", e, [&] {
                                   // A box at once: around the solid pixels of the sprite, else a unit square.
                                   sprite2d::Collider2DComponent collider;
                                   sprite2d::Collider2DShape box;
                                   if (const auto* sprite = std::as_const(ctx.world).Get<sprite2d::SpriteComponent>(e))
                                       if (const auto picture = PictureOf(sprite->image))
                                           if (const auto rect = sprite2d::RectFromSprite2D(*picture, sprite->frame))
                                               box = *rect;
                                   collider.shapes.push_back(box);
                                   ctx.world.Add<sprite2d::Collider2DComponent>(e, collider);
                               });
                           }});
        entries.push_back({"component.rigidbody_2d", "Rigidbody 2D", "rigidbody2d.add_tip",
                           [](EditorFrameContext& ctx, EntityID e) {
                               return std::as_const(ctx.world).Get<sprite2d::Rigidbody2DComponent>(e) != nullptr;
                           },
                           [](EditorFrameContext& ctx, EntityID e) {
                               // A body needs a form: a box around the sprite when there is no collider.
                               EditComponents<sprite2d::Rigidbody2DComponent, sprite2d::Collider2DComponent>(
                                   ctx, "history.add_component", e, [&] {
                                       if (!std::as_const(ctx.world).Get<sprite2d::Collider2DComponent>(e))
                                       {
                                           sprite2d::Collider2DComponent collider;
                                           sprite2d::Collider2DShape box;
                                           if (const auto* sprite = std::as_const(ctx.world).Get<sprite2d::SpriteComponent>(e))
                                               if (const auto picture = PictureOf(sprite->image))
                                                   if (const auto rect = sprite2d::RectFromSprite2D(*picture, sprite->frame))
                                                       box = *rect;
                                           collider.shapes.push_back(box);
                                           ctx.world.Add<sprite2d::Collider2DComponent>(e, collider);
                                       }
                                       ctx.world.Add<sprite2d::Rigidbody2DComponent>(e);
                                   });
                           }});
        entries.push_back({"component.tilemap", "Tilemap", "tilemap.add_tip",
                           [](EditorFrameContext& ctx, EntityID e) {
                               return std::as_const(ctx.world).Get<sprite2d::TilemapComponent>(e) != nullptr;
                           },
                           [](EditorFrameContext& ctx, EntityID e) {
                               EditComponents<sprite2d::TilemapComponent>(ctx, "history.add_component", e, [&] {
                                   sprite2d::TilemapComponent map;
                                   map.tiles.assign(static_cast<size_t>(map.columns) * map.rows, sprite2d::kTileEmpty);
                                   ctx.world.Add<sprite2d::TilemapComponent>(e, std::move(map));
                               });
                           }});
        entries.push_back({"component.light_2d", "Light 2D", "light2d.add_tip",
                           [](EditorFrameContext& ctx, EntityID e) {
                               return std::as_const(ctx.world).Get<sprite2d::Light2DComponent>(e) != nullptr;
                           },
                           [](EditorFrameContext& ctx, EntityID e) {
                               EditComponents<sprite2d::Light2DComponent>(ctx, "history.add_component", e, [&] {
                                   ctx.world.Add<sprite2d::Light2DComponent>(e);
                               });
                           }});
        entries.push_back({"component.shadow_caster_2d", "Shadow Caster 2D", "shadow2d.add_tip",
                           [](EditorFrameContext& ctx, EntityID e) {
                               return std::as_const(ctx.world).Get<sprite2d::ShadowCaster2DComponent>(e) != nullptr;
                           },
                           [](EditorFrameContext& ctx, EntityID e) {
                               EditComponents<sprite2d::ShadowCaster2DComponent>(ctx, "history.add_component", e, [&] {
                                   ctx.world.Add<sprite2d::ShadowCaster2DComponent>(e);
                               });
                           }});
        entries.push_back({"component.sprite_animator", "Sprite Animator", "sprite2d.add_animator_tip",
                           [](EditorFrameContext& ctx, EntityID e) {
                               return std::as_const(ctx.world).Get<sprite2d::SpriteAnimatorComponent>(e) != nullptr;
                           },
                           [](EditorFrameContext& ctx, EntityID e) {
                               EditComponents<sprite2d::SpriteAnimatorComponent, sprite2d::SpriteComponent>(
                                   ctx, "history.add_component", e, [&] {
                                       // An animator needs a sprite to play on.
                                       if (!std::as_const(ctx.world).Get<sprite2d::SpriteComponent>(e))
                                           ctx.world.Add<sprite2d::SpriteComponent>(e);
                                       sprite2d::SpriteAnimatorComponent animator;
                                       if (const auto* sprite = std::as_const(ctx.world).Get<sprite2d::SpriteComponent>(e))
                                           if (const auto sheet = SheetOf(ctx, sprite->image); sheet && !sheet->clips.empty())
                                               animator.clip = sheet->clips.front().name;
                                       ctx.world.Add<sprite2d::SpriteAnimatorComponent>(e, animator);
                                   });
                           }});
        // Type names for MCP component_add.
        static constexpr std::pair<const char*, const char*> kTypes[] = {
            {"component.sprite", "SpriteComponent"},           {"component.camera_2d", "Camera2DComponent"},
            {"component.collider_2d", "Collider2DComponent"},  {"component.rigidbody_2d", "Rigidbody2DComponent"},
            {"component.tilemap", "TilemapComponent"},         {"component.light_2d", "Light2DComponent"},
            {"component.sprite_animator", "SpriteAnimatorComponent"},
            {"component.shadow_caster_2d", "ShadowCaster2DComponent"},
        };
        for (EditorAddComponentEntry& entry : entries)
            for (const auto& [key, type] : kTypes)
                if (entry.labelKey == key && entry.typeName.empty())
                    entry.typeName = type;
    }

    void AppendWindowEntries(std::vector<EditorWindowEntry>& entries) override
    {
        State& s = Get();
#ifdef KROM_EDITOR_HAS_IMGUI
        entries.push_back({"sprite2d.editor_title", "Sprite Editor", ICON_LC_IMAGE, &s.spriteEditorOpen});
        entries.push_back({"sprite2d.settings_title", "2D Settings", ICON_LC_LAYERS, &s.settingsOpen});
#else
        (void)s;
#endif
    }

    void DrawInspectorSections(EditorFrameContext& ctx, EntityID entity) override
    {
        DrawSpriteSection(ctx, entity);
        DrawTilemapSection(ctx, entity);
        DrawSpriteAnimatorSection(ctx, entity);
        DrawCollider2DSection(ctx, entity);
        DrawRigidbody2DSection(ctx, entity);
        DrawLight2DSection(ctx, entity);
        DrawShadowCaster2DSection(ctx, entity);
        DrawCamera2DSection(ctx, entity);
    }

    void DrawWindows(EditorFrameContext& ctx) override
    {
        SyncProject(ctx);
        // One virtual pixel of the 2D main camera: the 2D view snaps moves to it.
        const auto* camera2d = sprite2d::FindMainCamera2D(ctx.world);
        const float ppu = camera2d && camera2d->pixelsPerUnit > 0.f ? camera2d->pixelsPerUnit : 100.f;
        ctx.state.viewport2DPixelStep = 1.f / ppu;
        if (!IsPlaySessionActive(ctx.state))
        {
            // The next Play starts without the contacts of the last one.
            Get().collisions.Clear();
            Get().animationEvents.clear();
        }
        DrawSpriteEditorWindow(ctx);
        DrawSettingsWindow(ctx);
    }

    void DrawViewport(EditorFrameContext& ctx) override
    {
        if (!ctx.debugDraw)
            return;
        SyncProject(ctx);
        auto& dd = *ctx.debugDraw;
        // Selected sprites: their outline.
        std::as_const(ctx.world).View<sprite2d::SpriteComponent, WorldTransformComponent>(
            [&](EntityID id, const sprite2d::SpriteComponent& sprite, const WorldTransformComponent& transform) {
                sprite2d::SpriteQuad quad;
                if (IsSelected(ctx, id) && BuildQuad(ctx.world, id, sprite, transform, quad))
                    DrawQuadOutline(dd, quad.corners, {1.f, 0.55f, 0.1f, 1.f});
            });
        // Colliders of the selected objects (triggers in blue).
        const sprite2d::SpritePictureLookup lookup = [](const std::string& path) { return PictureOf(path); };
        std::as_const(ctx.world).View<sprite2d::Collider2DComponent>(
            [&](EntityID id, const sprite2d::Collider2DComponent& collider) {
                sprite2d::Body2D body;
                if (!IsSelected(ctx, id) || !sprite2d::BuildBody2D(ctx.world, id, lookup, body))
                    return;
                // Strong colours: the lines are drawn into the HDR scene and lose saturation there.
                const math::Vec4 color = collider.trigger ? math::Vec4{0.05f, 0.45f, 1.f, 1.f}
                                                          : math::Vec4{0.05f, 1.f, 0.1f, 1.f};
                for (const sprite2d::WorldShape2D& shape : body.shapes)
                {
                    if (shape.kind == sprite2d::WorldShape2D::Kind::Circle)
                    {
                        constexpr int kSegments = 40;
                        for (int i = 0; i < kSegments; ++i)
                        {
                            const float a0 = 6.2831853f * static_cast<float>(i) / kSegments;
                            const float a1 = 6.2831853f * static_cast<float>(i + 1) / kSegments;
                            dd.Line({shape.center.x + std::cos(a0) * shape.radius, shape.center.y + std::sin(a0) * shape.radius, 0.f},
                                    {shape.center.x + std::cos(a1) * shape.radius, shape.center.y + std::sin(a1) * shape.radius, 0.f},
                                    color);
                        }
                        continue;
                    }
                    // Pixel shapes: their frame, dimmer (the pixels themselves count).
                    const math::Vec4 c = shape.kind == sprite2d::WorldShape2D::Kind::Pixel
                                             ? math::Vec4{color.x, color.y, color.z, 0.45f}
                                             : color;
                    for (size_t i = 0; i < shape.points.size(); ++i)
                    {
                        const math::Vec2 a = shape.points[i], b = shape.points[(i + 1) % shape.points.size()];
                        dd.Line({a.x, a.y, 0.f}, {b.x, b.y, 0.f}, c);
                    }
                }
            });
        DrawPolygonEdit(ctx);
        DrawTilemapGizmos(ctx);
        DrawLight2DGizmos(ctx);
        // 2D cameras: the virtual screen on the sprite plane.
        std::as_const(ctx.world).View<sprite2d::Camera2DComponent, WorldTransformComponent>(
            [&](EntityID id, const sprite2d::Camera2DComponent& camera, const WorldTransformComponent& transform) {
                const float ppu = camera.pixelsPerUnit > 0.f ? camera.pixelsPerUnit : 100.f;
                const float hw = 0.5f * static_cast<float>(camera.virtualWidth) / ppu;
                const float hh = 0.5f * static_cast<float>(camera.virtualHeight) / ppu;
                const math::Vec3 c{transform.position.x, transform.position.y, 0.f};
                const math::Vec3 corners[4] = {{c.x - hw, c.y + hh, 0.f}, {c.x + hw, c.y + hh, 0.f},
                                               {c.x - hw, c.y - hh, 0.f}, {c.x + hw, c.y - hh, 0.f}};
                const bool selected = IsSelected(ctx, id);
                DrawQuadOutline(dd, corners, selected ? math::Vec4{0.9f, 0.9f, 0.9f, 1.f} : math::Vec4{0.45f, 0.45f, 0.5f, 0.8f});
            });
    }

    void AppendCreateEntries(std::vector<EditorCreateEntry>& entries) override
    {
        EditorCreateEntry sprite;
        sprite.labelKey = "sprite2d.create_sprite";
        sprite.fallbackLabel = "Sprite";
        sprite.group = "2d";
        sprite.create = [](EditorFrameContext& ctx, EntityID parent) { return PlaceSprite(ctx, {}, nullptr, parent); };
        entries.push_back(std::move(sprite));

        EditorCreateEntry tilemap;
        tilemap.labelKey = "tilemap.create";
        tilemap.fallbackLabel = "Tilemap";
        tilemap.group = "2d";
        tilemap.create = [](EditorFrameContext& ctx, EntityID parent) {
            return CreateEditorEntity(ctx, "history.create_entity", "Tilemap", parent, [&](EntityID entity) {
                sprite2d::TilemapComponent map;
                map.tiles.assign(static_cast<size_t>(map.columns) * map.rows, sprite2d::kTileEmpty);
                ctx.world.Add<sprite2d::TilemapComponent>(entity, std::move(map));
            });
        };
        entries.push_back(std::move(tilemap));

        for (const bool global : {false, true})
        {
            EditorCreateEntry light;
            light.labelKey = global ? "light2d.create_global" : "light2d.create_point";
            light.fallbackLabel = global ? "Global Light 2D" : "Light 2D";
            light.group = "2d";
            light.create = [global](EditorFrameContext& ctx, EntityID parent) {
                return CreateEditorEntity(ctx, "history.create_light", global ? "Global Light 2D" : "Light 2D", parent,
                                          [&](EntityID entity) {
                                              sprite2d::Light2DComponent component;
                                              if (global)
                                              {
                                                  component.type = sprite2d::Light2DType::Global;
                                                  component.intensity = 0.3f;
                                              }
                                              ctx.world.Add<sprite2d::Light2DComponent>(entity, component);
                                          });
            };
            entries.push_back(std::move(light));
        }

        EditorCreateEntry camera2d;
        camera2d.labelKey = "sprite2d.create_camera";
        camera2d.fallbackLabel = "2D Camera";
        camera2d.group = "camera";
        camera2d.create = [](EditorFrameContext& ctx, EntityID parent) {
            const sprite2d::Camera2DComponent settings;
            const math::Vec3 home = sprite2d::Camera2DHome(settings);
            return CreateEditorEntity(ctx, "history.create_camera", "Camera2D", parent, [&](EntityID entity) {
                bool anyMain = false;
                std::as_const(ctx.world).View<CameraComponent>([&](EntityID, const CameraComponent& camera) {
                    anyMain = anyMain || camera.isMainCamera;
                });
                CameraComponent camera;
                camera.nearPlane = 0.05f;
                camera.farPlane = 1000.f;
                camera.isMainCamera = !anyMain;
                ctx.world.Add<CameraComponent>(entity, camera);
                (void)sprite2d::SetCamera2D(ctx.world, entity, settings, settings.virtualWidth, settings.virtualHeight);
                if (auto* transform = ctx.world.Get<TransformComponent>(entity))
                {
                    transform->localPosition = home;
                    transform->dirty = true;
                }
            });
        };
        entries.push_back(std::move(camera2d));
    }

    void AppendAssetTypes(std::vector<EditorAssetType>& types) override
    {
        EditorAssetType sheet;
        sheet.extension = ".sprite";
        sheet.payload = kSpritePayload;
        sheet.tooltipKey = "sprite2d.asset_tip";
        sheet.fallbackText = "SPR";
        sheet.open = [](EditorFrameContext& ctx, const std::string& path) { (void)OpenSpriteSheet(ctx, path); };
        sheet.thumbnail = [](EditorFrameContext& ctx, const std::string& path, const math::Vec2& min, float size) {
            const auto value = SheetOf(ctx, path);
            return value && DrawSheetFrame(ctx, *value, 0u, min, {size, size});
        };
        types.push_back(std::move(sheet));
    }

    void DrawAssetCreateMenuItems(EditorFrameContext& ctx, const std::filesystem::path& directory) override
    {
#ifdef KROM_EDITOR_HAS_IMGUI
        if (ImGui::MenuItem(TranslateLabel("sprite2d.new_sheet", "Sprite Sheet").c_str()))
            (void)CreateSpriteSheet(ctx, directory, {});
#else
        (void)ctx; (void)directory;
#endif
    }

    void DrawAssetContextMenuItems(EditorFrameContext& ctx, const std::filesystem::path& file) override
    {
#ifdef KROM_EDITOR_HAS_IMGUI
        const bool picture = IsPicturePath(file);
        const bool sheet = sprite2d::IsSpriteSheetPath(PathToUtf8(file));
        if (!picture && !sheet)
            return;
        const std::string relative = RelativeAsset(ctx, file);
        if (picture && ImGui::MenuItem(TranslateLabel("sprite2d.sheet_from_picture", "Create Sprite Sheet").c_str()))
            (void)CreateSpriteSheet(ctx, file.parent_path(), relative);
        if (ImGui::MenuItem(TranslateLabel("sprite2d.place_sprite", "Place as Sprite").c_str()) && !relative.empty())
            (void)PlaceSprite(ctx, relative, nullptr, NULL_ENTITY);
#else
        (void)ctx; (void)file;
#endif
    }

    EntityID PlaceAsset(EditorFrameContext& ctx, const std::filesystem::path& file, const math::Vec3* position) override
    {
        if (!IsPicturePath(file) && !sprite2d::IsSpriteSheetPath(PathToUtf8(file)))
            return NULL_ENTITY;
        const std::string relative = RelativeAsset(ctx, file);
        return relative.empty() ? NULL_ENTITY : PlaceSprite(ctx, relative, position, NULL_ENTITY);
    }

    void AppendViewportDropPayloads(std::vector<std::string>& payloads) override
    {
        payloads.emplace_back(kSpritePayload);
        payloads.emplace_back(kTexturePayload);
    }

    bool PickRay(EditorFrameContext& ctx, const math::Vec3& origin, const math::Vec3& direction, float maxDistance,
                 EntityID& outEntity, float& outDistance) override
    {
        SyncProject(ctx);
        const State& s = Get();
        bool found = false;
        FrontKey bestKey;
        float best = maxDistance;
        std::as_const(ctx.world).View<sprite2d::SpriteComponent, WorldTransformComponent>(
            [&](EntityID id, const sprite2d::SpriteComponent& sprite, const WorldTransformComponent& transform) {
                if (std::as_const(ctx.world).Get<EditorRuntimeGizmoTag>(id))
                    return;
                sprite2d::SpriteQuad quad;
                float t = 0.f;
                if (!BuildQuad(ctx.world, id, sprite, transform, quad) || !RayHitsQuad(origin, direction, quad, t))
                    return;
                FrontKey key;
                key.layer = s.layers.IndexOf(sprite.sortingLayer);
                key.yKey = key.layer < s.layers.layers.size() && s.layers.layers[key.layer].ySort ? -transform.position.y : 0.f;
                key.order = sprite.order;
                key.entity = id.value;
                // Equal depth (2D): the sprite drawn last is the one seen.
                const bool tie = found && std::abs(t - best) <= 1e-4f * std::max(1.f, best);
                if (t < best - 1e-4f * std::max(1.f, best) || (tie && bestKey < key) || (!found && t <= maxDistance))
                {
                    best = t;
                    bestKey = key;
                    outEntity = id;
                    found = true;
                }
            });
        // Tilemaps: their whole grid (behind the sprites of their layer like they are drawn).
        std::as_const(ctx.world).View<sprite2d::TilemapComponent, WorldTransformComponent>(
            [&](EntityID id, const sprite2d::TilemapComponent& map, const WorldTransformComponent& transform) {
                if (!map.visible || !IsEntityActiveInHierarchy(ctx.world, id) || !IsEntityVisibleInHierarchy(ctx.world, id))
                    return;
                const auto tileset = PictureOf(map.tileset);
                const math::Vec2 tile = tileset ? sprite2d::TileSize2D(*tileset) : math::Vec2{};
                if (tile.x <= 0.f || tile.y <= 0.f)
                    return;
                const sprite2d::SpritePlacement2D placement = sprite2d::SpritePlacement(transform.matrix);
                sprite2d::SpriteQuad quad;
                const float w = tile.x * static_cast<float>(map.columns), h = tile.y * static_cast<float>(map.rows);
                const math::Vec2 local[4] = {{0.f, 0.f}, {w, 0.f}, {0.f, -h}, {w, -h}};
                for (int i = 0; i < 4; ++i)
                {
                    const math::Vec2 p = placement.Apply(local[i]);
                    quad.corners[i] = {p.x, p.y, 0.f};
                }
                float t = 0.f;
                if (!RayHitsQuad(origin, direction, quad, t))
                    return;
                FrontKey key;
                key.layer = s.layers.IndexOf(map.sortingLayer);
                key.order = map.order;
                key.entity = id.value;
                const bool tie = found && std::abs(t - best) <= 1e-4f * std::max(1.f, best);
                if (t < best - 1e-4f * std::max(1.f, best) || (tie && bestKey < key) || (!found && t <= maxDistance))
                {
                    best = t;
                    bestKey = key;
                    outEntity = id;
                    found = true;
                }
            });
        if (found)
            outDistance = best;
        return found;
    }

    void PrepareGameView(ecs::World& world, uint32_t width, uint32_t height) override
    {
        // The Game panel shows the 2D camera at its size, in and outside Play. Only
        // derived values change (projection, ortho size, aspect; z in front of the
        // sprites), never what the user set in Camera 2D.
        sprite2d::UpdateCameras2D(world, width, height);
    }

    void AppendViewportIcons(EditorFrameContext& ctx, std::vector<EditorViewportIcon>& icons) override
    {
        // 2D lights have no picture: the same clickable symbol as the 3D lights.
        std::as_const(ctx.world).View<sprite2d::Light2DComponent>(
            [&](EntityID id, const sprite2d::Light2DComponent& light) {
                EditorViewportIcon icon;
                icon.id = id;
                icon.glyph = light.type == sprite2d::Light2DType::Global ? ICON_LC_SUN : ICON_LC_LIGHTBULB;
                const float m = std::max({light.color.x, light.color.y, light.color.z, 1e-4f});
                icon.tint = IM_COL32(static_cast<int>(255.f * light.color.x / m), static_cast<int>(255.f * light.color.y / m),
                                     static_cast<int>(255.f * light.color.z / m), 255);
                icon.dim = !light.enabled || light.intensity <= 0.f;
                icons.push_back(icon);
            });
    }

    bool UpdateViewportInput(EditorFrameContext& ctx) override
    {
        return UpdatePolygonEdit(ctx) || UpdateTilePaint(ctx);
    }

    bool IsPlanar2D(const EditorFrameContext& ctx, EntityID entity) const override
    {
        const ecs::World& world = ctx.world;
        return world.IsAlive(entity) &&
               (world.Get<sprite2d::SpriteComponent>(entity) || world.Get<sprite2d::Camera2DComponent>(entity) ||
                world.Get<sprite2d::TilemapComponent>(entity) || world.Get<sprite2d::Light2DComponent>(entity));
    }

    bool HidesCameraSection(const EditorFrameContext& ctx, EntityID entity) const override
    {
        return std::as_const(ctx.world).Get<sprite2d::Camera2DComponent>(entity) != nullptr;
    }

    void SubmitView(const EditorViewSubmit& submit) override
    {
        if (!submit.ctx || !submit.world || !submit.view || !submit.device || !submit.callbacks)
            return;
        SyncProject(*submit.ctx);
        State& s = Get();
        float snapUnit = 0.f;
        if (const auto* camera2d = sprite2d::FindMainCamera2D(*submit.world);
            camera2d && camera2d->pixelSnap && camera2d->pixelsPerUnit > 0.f)
            snapUnit = 1.f / camera2d->pixelsPerUnit;
        sprite2d::SpriteView& view = submit.kind == EditorViewKind::Game ? s.gameView : s.sceneView;
        (void)view.Submit(*submit.world, *submit.view, submit.device, *submit.callbacks, snapUnit);
    }

    void OnDeviceShutdown() noexcept override
    {
        State& s = Get();
        s.sceneView.OnDeviceShutdown();
        s.gameView.OnDeviceShutdown();
    }

    void UpdatePlay(ecs::World& world, float deltaSeconds) override
    {
        State& s = Get();
        const sprite2d::SpritePictureLookup lookup = [&s](const std::string& path) { return s.gameView.Picture(path); };
        sprite2d::UpdateSpriteAnimators(world, deltaSeconds, lookup, &s.animationEvents);
        s.collisions.Update(world, lookup);
    }

    script::ISprite2DService* Sprites2DScriptService(ecs::World& world, uint32_t width, uint32_t height,
                                                     script::IPhysicsService* physics) override
    {
        State& s = Get();
        s.scripts.SetPhysics(physics);
        s.scripts.SetWorld(&world);
        s.scripts.SetViewport(width, height);
        s.scripts.SetAnimationEvents(&s.animationEvents);
        s.scripts.SetCollision(&s.collisions, [&s](const std::string& path) { return s.gameView.Picture(path); },
                               &s.layers);
        return &s.scripts;
    }

    const physics::IPhysicsShapeSource* PhysicsShapeSource() override
    {
        State& s = Get();
        s.physicsShapes.SetPictureLookup([&s](const std::string& path) { return s.gameView.Picture(path); });
        return &s.physicsShapes;
    }
};

} // namespace

} // namespace engine::renderer::addons::editor::editor2d

namespace engine::renderer::addons::editor {

void RegisterEditor2D()
{
    // A second call is ignored by RegisterEditorExtension (same name).
    RegisterEditorExtension(std::make_unique<editor2d::Editor2DExtension>());
}

} // namespace engine::renderer::addons::editor
