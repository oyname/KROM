#include "ecs/HierarchyState.hpp"
#include <utility>
// =============================================================================
// KROM Engine - addons/editor/EditorUIViewport.cpp
// Viewport-Werkzeuge: Gizmos (Verschieben/Drehen/Skalieren, Dpad),
// Snap-Raster, Licht-Gizmos, OBB-Handles und Collider-Drahtgitter.
// =============================================================================
#include "addons/editor/EditorPreferences.hpp"
#include "addons/editor/EditorAnimationWindow.hpp"
#include "addons/editor/EditorParticleWindow.hpp"
#include "addons/editor/EditorUIInternal.hpp"
#include "addons/editor/EditorExtension.hpp"
#include "core/PathUtf8.hpp"
#include "addons/animation/AnimationComponents.hpp"
#include "addons/particles/ParticleComponents.hpp"
#include "addons/probes/ProbeComponents.hpp"
#include "addons/postprocess/PostProcessVolumeComponent.hpp"

#ifdef KROM_EDITOR_HAS_IMGUI

namespace engine::renderer::addons::editor {

using namespace detail;

namespace {

// =============================================================================
// OBB – Oriented Bounding Box
// =============================================================================

static void BuildBasis(const math::Vec3& n, math::Vec3& outRight, math::Vec3& outUp);

static math::Mat4 BuildEditorViewMatrix(const EditorCameraState& cam)
{
    const math::Quat rot     = math::Quat::FromEulerDeg(cam.pitchDeg, cam.yawDeg, 0.f);
    const math::Vec3 forward = rot.Rotate({0.f, 0.f, -1.f});
    const math::Vec3 up      = rot.Rotate({0.f, 1.f,  0.f});
    return math::Mat4::LookAtRH(cam.position, cam.position + forward, up);
}

static float EditorProjectionAspect(const EditorFrameContext& ctx) noexcept
{
    if (ctx.renderViewWidth > 1.f && ctx.renderViewHeight > 1.f)
        return ctx.renderViewWidth / ctx.renderViewHeight;

    const ImGuiIO& io = ImGui::GetIO();
    return io.DisplaySize.y > 0.f ? io.DisplaySize.x / io.DisplaySize.y : 1.f;
}

static math::Mat4 BuildEditorViewProjection(const EditorFrameContext& ctx)
{
    const EditorCameraState& cam = ctx.state.editorCamera;
    return math::Mat4::PerspectiveFovRH(
        cam.fovDeg * math::DEG_TO_RAD,
        EditorProjectionAspect(ctx),
        cam.nearPlane,
        cam.farPlane) * BuildEditorViewMatrix(cam);
}

// Projiziert einen Weltpunkt auf Bildschirm-Pixel. Gibt false zurück wenn hinter der Kamera.
static bool WorldToScreenPx(const math::Vec3& worldPos,
                             const math::Mat4& vp,
                             const SceneScreenRect& view,
                             ImVec2& outScreen)
{
    const math::Vec4 clip = vp * math::Vec4{worldPos, 1.f};
    if (clip.w < 0.01f)
        return false;
    outScreen = {
        view.min.x + (clip.x / clip.w * 0.5f + 0.5f)       * view.size.x,
        view.min.y + (1.f - (clip.y / clip.w * 0.5f + 0.5f)) * view.size.y
    };
    return true;
}

// 8 World-Space-Ecken der OBB (Reihenfolge passend zu DebugDrawRenderer::Box).
static std::array<math::Vec3, 8> ComputeOBBCorners(const math::Mat4& entityWorld,
                                                    const OBBComponent& obb)
{
    const math::Mat4 obbMat = entityWorld *
        math::Mat4::TRS(obb.centerOffset, obb.orientation, {1.f, 1.f, 1.f});
    const float hx = obb.halfExtents.x, hy = obb.halfExtents.y, hz = obb.halfExtents.z;
    const math::Vec3 lc[8] = {
        {-hx,-hy,-hz}, { hx,-hy,-hz}, { hx, hy,-hz}, {-hx, hy,-hz},
        {-hx,-hy, hz}, { hx,-hy, hz}, { hx, hy, hz}, {-hx, hy, hz}
    };
    std::array<math::Vec3, 8> r;
    for (int i = 0; i < 8; ++i)
        r[i] = obbMat.TransformPoint(lc[i]);
    return r;
}

struct OBBFace
{
    math::Vec3 worldCenter;
    math::Vec3 worldNormal;
    int        axis;  // 0=X, 1=Y, 2=Z
    float      sign;  // +1 oder -1
};

static std::array<OBBFace, 6> ComputeBoxFaces(const math::Mat4& entityWorld, const math::Vec3& centerOffset,
                                               const math::Quat& orientation, const math::Vec3& halfExtents)
{
    const math::Mat4 obbMat = entityWorld *
        math::Mat4::TRS(centerOffset, orientation, {1.f, 1.f, 1.f});
    const math::Vec3 worldCenter = obbMat.TransformPoint({0.f, 0.f, 0.f});
    const float h[3] = { halfExtents.x, halfExtents.y, halfExtents.z };

    std::array<OBBFace, 6> faces;
    for (int ax = 0; ax < 3; ++ax)
    {
        math::Vec3 localAxis{};
        (&localAxis.x)[ax] = 1.f;
        for (int s = 0; s < 2; ++s)
        {
            const float sg = (s == 0) ? 1.f : -1.f;
            // Face-Center: Offset in World-Space unter Berücksichtigung der Entity-Scale.
            // TransformDirection(axis * halfExtent) skaliert korrekt mit; normalize erst
            // danach für die Normale verwenden.
            const math::Vec3 faceOffset = obbMat.TransformDirection(localAxis * (sg * h[ax]));
            const math::Vec3 worldNormal = obbMat.TransformDirection(localAxis * sg).Normalized();
            faces[ax * 2 + s] = { worldCenter + faceOffset, worldNormal, ax, sg };
        }
    }
    return faces;
}

// Box whose faces get drag handles: the box shape of the collider that is open
// in the inspector, else the trigger box (OBBComponent), else the box of a
// post-process volume (turns with the entity, scale ignored).
enum class EditableBoxSource { Collider, Obb, PostProcessVolume, ReflectionProbe };

struct EditableBox
{
    math::Mat4  entityWorld = math::Mat4::Identity();
    math::Quat  orientation = math::Quat::Identity();
    math::Vec3* halfExtents = nullptr;   // edited by the handles
    math::Vec3* centerOffset = nullptr;
    float       minHalfExtent = 0.001f;
    EditableBoxSource source = EditableBoxSource::Obb;
};

// Box shape of the collider that the handles edit, or nullptr.
static ColliderShape* ActiveColliderBox(EditorFrameContext& ctx, EntityID entity)
{
    auto* collider = ctx.world.Get<ColliderComponent>(entity);
    if (!collider || !collider->showInEditor)
        return nullptr;
    const int index = ctx.state.colliderEditShape;
    if (index < 0 || index >= static_cast<int>(collider->shapes.size()))
        return nullptr;
    ColliderShape& shape = collider->shapes[static_cast<size_t>(index)];
    return shape.type == ColliderShapeType::Box ? &shape : nullptr;
}

static bool FindEditableBox(EditorFrameContext& ctx, EntityID entity, EditableBox& out)
{
    const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(entity);
    if (!wtc)
        return false;
    if (ColliderShape* shape = ActiveColliderBox(ctx, entity))
    {
        out = { wtc->matrix, shape->orientation, &shape->halfExtents, &shape->centerOffset, 0.001f,
                EditableBoxSource::Collider };
        return true;
    }
    if (auto* obb = ctx.world.Get<OBBComponent>(entity); obb && obb->showInEditor)
    {
        out = { wtc->matrix, obb->orientation, &obb->halfExtents, &obb->centerOffset, 0.001f,
                EditableBoxSource::Obb };
        return true;
    }
    if (auto* volume = ctx.world.Get<PostProcessVolumeComponent>(entity); volume && !volume->global)
    {
        out = { math::Mat4::TRS(wtc->position, wtc->rotation.Normalized(), {1.f, 1.f, 1.f}),
                math::Quat::Identity(), &volume->extents, &volume->boxOffset, 0.05f,
                EditableBoxSource::PostProcessVolume };
        return true;
    }
    // Reflection probe: same box model as the volume (turns with the entity, no scale).
    if (auto* probe = ctx.world.Get<ReflectionProbeComponent>(entity))
    {
        out = { math::Mat4::TRS(wtc->position, wtc->rotation.Normalized(), {1.f, 1.f, 1.f}),
                math::Quat::Identity(), &probe->extents, &probe->boxOffset, 0.05f,
                EditableBoxSource::ReflectionProbe };
        return true;
    }
    return false;
}

static std::array<OBBFace, 6> ComputeBoxFaces(const EditableBox& box)
{
    return ComputeBoxFaces(box.entityWorld, *box.centerOffset, box.orientation, *box.halfExtents);
}

// Ray vs World-Space AABB (BoundsComponent). Gibt Eintrittsdistanz t zurück.
// Nur t > 0 ist ein Vorwärts-Treffer; -1 = kein Treffer.
static float RayVsWorldAABB(const math::Vec3& rayOrigin,
                             const math::Vec3& rayDir,
                             const BoundsComponent& bounds)
{
    const float cx = bounds.centerWorld.x, cy = bounds.centerWorld.y, cz = bounds.centerWorld.z;
    const float ex = bounds.extentsWorld.x, ey = bounds.extentsWorld.y, ez = bounds.extentsWorld.z;
    const float o[3] = { rayOrigin.x, rayOrigin.y, rayOrigin.z };
    const float d[3] = { rayDir.x,    rayDir.y,    rayDir.z    };
    const float c[3] = { cx, cy, cz };
    const float e[3] = { ex, ey, ez };

    float tMin = -1e30f, tMax = 1e30f;
    for (int i = 0; i < 3; ++i)
    {
        if (std::abs(d[i]) < 1e-8f)
        {
            if (o[i] < c[i] - e[i] || o[i] > c[i] + e[i]) return -1.f;
        }
        else
        {
            float t1 = (c[i] - e[i] - o[i]) / d[i];
            float t2 = (c[i] + e[i] - o[i]) / d[i];
            if (t1 > t2) std::swap(t1, t2);
            tMin = std::max(tMin, t1);
            tMax = std::min(tMax, t2);
            if (tMin > tMax) return -1.f;
        }
    }
    return (tMin > 0.f) ? tMin : -1.f;
}

// ── Physik-Collider: Drahtgitter ─────────────────────────────────────────────
// Zeigt alle Formen des Koerpers, zu dem die Selektion gehoert (Rigidbody-
// Entity bzw. Selektion selbst + Kinder). Die eigenen Formen der Selektion
// folgen showInEditor, die uebrigen werden immer (gedimmt) gezeichnet.

static void DrawWireSphere(engine::addons::debug_draw::DebugDrawRenderer& dd, const math::Vec3& center,
                           const math::Quat& rotation, float radius, const math::Vec4& color)
{
    dd.Circle(center, rotation.Rotate({1.f, 0.f, 0.f}), radius, 32, color);
    dd.Circle(center, rotation.Rotate({0.f, 1.f, 0.f}), radius, 32, color);
    dd.Circle(center, rotation.Rotate({0.f, 0.f, 1.f}), radius, 32, color);
}

static void DrawWireCapsule(engine::addons::debug_draw::DebugDrawRenderer& dd, const math::Vec3& center,
                            const math::Vec3& axis, const math::Vec3& u, const math::Vec3& v,
                            float radius, float halfCylinder, const math::Vec4& color)
{
    const math::Vec3 top    = center + axis * halfCylinder;
    const math::Vec3 bottom = center - axis * halfCylinder;
    dd.Circle(top, axis, radius, 32, color);
    dd.Circle(bottom, axis, radius, 32, color);

    constexpr int kArcSegments = 12;
    for (const math::Vec3& side : { u, v })
    {
        dd.Line(top + side * radius,    bottom + side * radius,    color);
        dd.Line(top - side * radius,    bottom - side * radius,    color);
        // Halbkreise ueber die Kappen (von -side ueber +/-axis nach +side)
        for (int i = 0; i < kArcSegments; ++i)
        {
            const float t0 = math::PI * static_cast<float>(i)     / kArcSegments;
            const float t1 = math::PI * static_cast<float>(i + 1) / kArcSegments;
            const math::Vec3 d0 = side * -std::cos(t0), d1 = side * -std::cos(t1);
            dd.Line(top + (d0 + axis * std::sin(t0)) * radius,
                    top + (d1 + axis * std::sin(t1)) * radius, color);
            dd.Line(bottom + (d0 - axis * std::sin(t0)) * radius,
                    bottom + (d1 - axis * std::sin(t1)) * radius, color);
        }
    }
}

static void DrawEntityColliders(EditorFrameContext& ctx, EntityID entity, bool isSelected,
                                const math::Vec4& color)
{
    const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(entity);
    if (!wtc)
        return;
    engine::addons::debug_draw::DebugDrawRenderer& dd = *ctx.debugDraw;
    const math::Vec3 s{ std::fabs(wtc->scale.x), std::fabs(wtc->scale.y), std::fabs(wtc->scale.z) };

    // Solide OBB (aeltere Daten/Code) folgt ihrem "Sichtbar"-Haken. Die Box
    // mit Griffen zeichnet DrawOBBDebugLines.
    if (const auto* obb = std::as_const(ctx.world).Get<OBBComponent>(entity);
        obb && !obb->isTrigger && !isSelected && obb->showInEditor)
        dd.Box(ComputeOBBCorners(wtc->matrix, *obb), color);

    const auto* collider = std::as_const(ctx.world).Get<ColliderComponent>(entity);
    if (collider && collider->showInEditor)
    {
        const ColliderShape* handleBox = isSelected ? ActiveColliderBox(ctx, entity) : nullptr;
        for (const ColliderShape& shape : collider->shapes)
        {
            const math::Quat rotation = (wtc->rotation * shape.orientation).Normalized();
            switch (shape.type)
            {
                case ColliderShapeType::Box:
                {
                    if (&shape == handleBox)
                        break;
                    OBBComponent box{};
                    box.centerOffset = shape.centerOffset;
                    box.orientation  = shape.orientation;
                    box.halfExtents  = shape.halfExtents;
                    dd.Box(ComputeOBBCorners(wtc->matrix, box), color);
                    break;
                }
                case ColliderShapeType::Sphere:
                    DrawWireSphere(dd, wtc->matrix.TransformPoint(shape.centerOffset), rotation,
                                   shape.radius * std::max({ s.x, s.y, s.z }), color);
                    break;
                case ColliderShapeType::Capsule:
                {
                    math::Vec3 axisLocal{0.f, 1.f, 0.f}, uLocal{1.f, 0.f, 0.f}, vLocal{0.f, 0.f, 1.f};
                    float axisScale = s.y, radialScale = std::max(s.x, s.z);
                    if (shape.axis == ColliderAxis::X)
                    {
                        axisLocal = {1.f, 0.f, 0.f}; uLocal = {0.f, 1.f, 0.f};
                        axisScale = s.x; radialScale = std::max(s.y, s.z);
                    }
                    else if (shape.axis == ColliderAxis::Z)
                    {
                        axisLocal = {0.f, 0.f, 1.f}; vLocal = {0.f, 1.f, 0.f};
                        axisScale = s.z; radialScale = std::max(s.x, s.y);
                    }
                    const float radius = shape.radius * radialScale;
                    const float halfCylinder = std::max(0.f, shape.height * axisScale * 0.5f - radius);
                    DrawWireCapsule(dd, wtc->matrix.TransformPoint(shape.centerOffset),
                                    rotation.Rotate(axisLocal), rotation.Rotate(uLocal),
                                    rotation.Rotate(vLocal), radius, halfCylinder, color);
                    break;
                }
            }
        }
    }

    // Spielfigur: immer aufrecht (ignoriert Rotation/Skalierung), Ursprung an den Fuessen.
    if (const auto* cc = std::as_const(ctx.world).Get<CharacterControllerComponent>(entity);
        cc && cc->showInEditor)
    {
        const float radius = std::max(0.05f, cc->radius);
        const float halfCylinder = std::max(0.f, cc->height * 0.5f - radius);
        const math::Vec4 characterColor{ 0.3f, 0.8f, 1.f, color.w };
        DrawWireCapsule(dd, wtc->position + math::Vec3{ 0.f, halfCylinder + radius, 0.f },
                        { 0.f, 1.f, 0.f }, { 1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f },
                        radius, halfCylinder, characterColor);
    }
}

static void DrawColliderSubtree(EditorFrameContext& ctx, EntityID entity, EntityID selected,
                                uint32_t depth = 0u)
{
    if (depth > 1024u || !ctx.world.IsAlive(entity))
        return;
    const bool isSelected = entity == selected;
    const math::Vec4 color = isSelected ? math::Vec4{0.f, 1.f, 0.2f, 1.f}
                                        : math::Vec4{0.2f, 0.8f, 0.4f, 0.7f};
    DrawEntityColliders(ctx, entity, isSelected, color);
    if (const auto* children = std::as_const(ctx.world).Get<ChildrenComponent>(entity))
    {
        for (const EntityID child : children->children)
        {
            // Kind mit eigenem Rigidbody waere ein eigener Koerper (wird ignoriert).
            if (!ctx.world.Has<RigidBodyComponent>(child))
                DrawColliderSubtree(ctx, child, selected, depth + 1u);
        }
    }
}

static void BuildBasis(const math::Vec3& n, math::Vec3& outRight, math::Vec3& outUp)
{
    const math::Vec3 ref = (std::abs(n.x) <= std::abs(n.y) && std::abs(n.x) <= std::abs(n.z))
        ? math::Vec3{1.f, 0.f, 0.f}
        : (std::abs(n.y) <= std::abs(n.z) ? math::Vec3{0.f, 1.f, 0.f} : math::Vec3{0.f, 0.f, 1.f});
    outRight = math::Vec3::Cross(n, ref).Normalized();
    outUp    = math::Vec3::Cross(n, outRight);
}


// =============================================================================
// Transform-Gizmo – 3D-Pfeile zum Verschieben der selektierten Entity
// =============================================================================

// 2D-Abstand von Punkt P zum Liniensegment AB (Pixel)
static float DistPointToSegment2D(ImVec2 p, ImVec2 a, ImVec2 b)
{
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float lenSq = dx * dx + dy * dy;
    if (lenSq < 1e-6f)
        return std::sqrt((p.x-a.x)*(p.x-a.x) + (p.y-a.y)*(p.y-a.y));
    const float t  = std::clamp(((p.x-a.x)*dx + (p.y-a.y)*dy) / lenSq, 0.f, 1.f);
    const float cx = a.x + t*dx, cy = a.y + t*dy;
    return std::sqrt((p.x-cx)*(p.x-cx) + (p.y-cy)*(p.y-cy));
}

static uint32_t TransformGizmoLayer(const EditorFrameContext& ctx)
{
    return ctx.drawingAnimationPreviewGizmos
        ? renderer::LAYER_EDITOR_ANIMATION_GIZMO
        : renderer::LAYER_EDITOR_GIZMO;
}

// 2D view (looking along -z at the sprites) and flat 2D objects: moving and
// scaling along z and turning out of the plane have no meaning. Only z turns.
static bool GizmoAxisHiddenIn2D(const EditorFrameContext& ctx, int axis, bool rotate, bool planarObjects = true)
{
    if (ctx.drawingAnimationPreviewGizmos)
        return false;
    // Also in the 3D view for flat 2D objects (sprites): they never leave their plane.
    if (!ctx.state.viewport2D && !(planarObjects && IsPlanar2DEntity(ctx, ctx.state.selectedEntity)))
        return false;
    return rotate ? axis != 2 : axis == 2;
}

static bool GizmoInputInView(const EditorFrameContext& ctx)
{
    // drawingAnimationPreviewGizmos: drawing into a preview (animation or particle window).
    return ctx.drawingAnimationPreviewGizmos || (!AnimationPreviewOwnsGizmos() && !ParticlePreviewOwnsGizmos());
}

// A stale ID can be recycled after undo/redo or a scene load. Check both
// the gizmo type and the view that owns the mesh before updating it.
template <typename TGizmoComponent>
static bool IsLiveGizmoEntity(const EditorFrameContext& ctx, EntityID entity)
{
    if (!entity.IsValid() || !ctx.world.IsAlive(entity) ||
        !ctx.world.Has<EditorRuntimeGizmoTag>(entity) || !ctx.world.Has<TGizmoComponent>(entity))
        return false;
    const auto* mesh = std::as_const(ctx.world).Get<MeshComponent>(entity);
    return mesh && mesh->layerMask == TransformGizmoLayer(ctx);
}

// Destroys the gizmo entities of a runtime that are still alive before the set
// is recreated, so a partially destroyed gizmo does not leak entities.
template <typename TGizmoComponent, size_t N>
static void DestroyGizmoEntities(EditorFrameContext& ctx, EntityID (&entities)[N], EntityID& center)
{
    for (EntityID& entity : entities)
    {
        if (IsLiveGizmoEntity<TGizmoComponent>(ctx, entity))
            ctx.world.DestroyEntity(entity);
        entity = NULL_ENTITY;
    }
    if (IsLiveGizmoEntity<TGizmoComponent>(ctx, center))
        ctx.world.DestroyEntity(center);
    center = NULL_ENTITY;
}

// ── Phase 1: DebugDraw ────────────────────────────────────────────────────────
struct DpadGizmoRuntime
{
    MeshHandle arrowMesh;
    MeshHandle sphereMesh;
    EntityID arrows[3] = {NULL_ENTITY, NULL_ENTITY, NULL_ENTITY};
    EntityID center = NULL_ENTITY;
    bool attemptedLoad = false;
};

static DpadGizmoRuntime& GetDpadGizmoRuntime(const EditorFrameContext& ctx)
{
    static DpadGizmoRuntime scene, preview;
    return ctx.drawingAnimationPreviewGizmos ? preview : scene;
}

static std::filesystem::path EditorDpadAssetPath(const EditorFrameContext& ctx, const char* filename)
{
    if (!ctx.engineEditorDir.empty())
        return PathFromUtf8(ctx.engineEditorDir) / PathFromUtf8(filename);
    return std::filesystem::path("editor") / PathFromUtf8(filename);
}

static MeshHandle LoadEditorDpadMesh(EditorFrameContext& ctx, const std::filesystem::path& path)
{
    if (!ctx.assetPipeline)
        return MeshHandle::Invalid();

    const std::string meshKey = PathToGenericUtf8(path) + "#mesh/0";
    if (const MeshHandle existing = ctx.registry.FindMeshByPath(meshKey); existing.IsValid())
        return existing;
    assets::ImportedAssetBundle bundle = ctx.assetPipeline->ImportBundle(PathToUtf8(path));
    if (!bundle.Ok() || bundle.meshes.empty())
    {
        Debug::LogWarning("Transform-DPad: Mesh konnte nicht geladen werden: %s", PathToUtf8(path).c_str());
        return MeshHandle::Invalid();
    }

    for (assets::SubMeshData& sub : bundle.meshes[0].submeshes)
        assets::EnsureTangents(sub);

    auto meshAsset = std::make_unique<assets::MeshAsset>(std::move(bundle.meshes[0]));
    meshAsset->path = meshKey;
    meshAsset->state = assets::AssetState::Loaded;
    meshAsset->gpuStatus.dirty = true;
    meshAsset->gpuStatus.uploaded = false;
    meshAsset->materialHandles.clear();
    return ctx.registry.GetOrAddMesh(meshKey, std::move(meshAsset));
}

static EntityID CreateDpadGizmoEntity(EditorFrameContext& ctx,
                                      const char* name,
                                      MeshHandle mesh,
                                      int axis)
{
    const EntityID entity = ctx.world.CreateEntity();
    ctx.world.Add<ActiveComponent>(entity, ActiveComponent{false});
    ctx.world.Add<NameComponent>(entity, name);
    ctx.world.Add<TransformComponent>(entity);
    ctx.world.Add<WorldTransformComponent>(entity);
    ctx.world.Add<EditorRuntimeGizmoTag>(entity);
    ctx.world.Add<EditorDpadGizmoComponent>(entity, EditorDpadGizmoComponent{axis});

    MeshComponent meshComp{};
    meshComp.mesh = mesh;
    meshComp.castShadows = false;
    meshComp.receiveShadows = false;
    meshComp.layerMask = TransformGizmoLayer(ctx);
    if (const assets::MeshAsset* meshAsset = ctx.registry.meshes.Get(mesh))
        meshComp.meshAssetPath = meshAsset->path;
    ctx.world.Add<MeshComponent>(entity, meshComp);
    ctx.world.Add<MaterialComponent>(entity);
    return entity;
}

static void SetDpadGizmoActive(EditorFrameContext& ctx, bool active)
{
    DpadGizmoRuntime& runtime = GetDpadGizmoRuntime(ctx);
    auto setOne = [&](EntityID entity)
    {
        if (!IsLiveGizmoEntity<EditorDpadGizmoComponent>(ctx, entity))
            return;
        if (auto* activeComp = ctx.world.Get<ActiveComponent>(entity))
            activeComp->active = active;
    };
    for (EntityID arrow : runtime.arrows)
        setOne(arrow);
    setOne(runtime.center);
}

static bool EnsureDpadGizmo(EditorFrameContext& ctx)
{
    DpadGizmoRuntime& runtime = GetDpadGizmoRuntime(ctx);
    const bool alive =
        IsLiveGizmoEntity<EditorDpadGizmoComponent>(ctx, runtime.arrows[0]) &&
        IsLiveGizmoEntity<EditorDpadGizmoComponent>(ctx, runtime.arrows[1]) &&
        IsLiveGizmoEntity<EditorDpadGizmoComponent>(ctx, runtime.arrows[2]) &&
        IsLiveGizmoEntity<EditorDpadGizmoComponent>(ctx, runtime.center);
    if (alive)
        return true;

    if (!ctx.assetPipeline)
        return false;
    if (runtime.attemptedLoad && (!runtime.arrowMesh.IsValid() || !runtime.sphereMesh.IsValid()))
        return false;

    runtime.attemptedLoad = true;
    if (!runtime.arrowMesh.IsValid())
        runtime.arrowMesh = LoadEditorDpadMesh(ctx, EditorDpadAssetPath(ctx, "arrow.glb"));
    if (!runtime.sphereMesh.IsValid())
        runtime.sphereMesh = LoadEditorDpadMesh(ctx, EditorDpadAssetPath(ctx, "dpad_sphere.glb"));
    if (!runtime.arrowMesh.IsValid() || !runtime.sphereMesh.IsValid())
        return false;

    DestroyGizmoEntities<EditorDpadGizmoComponent>(ctx, runtime.arrows, runtime.center);
    runtime.arrows[0] = CreateDpadGizmoEntity(ctx, "__editor_dpad_x", runtime.arrowMesh, 0);
    runtime.arrows[1] = CreateDpadGizmoEntity(ctx, "__editor_dpad_y", runtime.arrowMesh, 1);
    runtime.arrows[2] = CreateDpadGizmoEntity(ctx, "__editor_dpad_z", runtime.arrowMesh, 2);
    runtime.center = CreateDpadGizmoEntity(ctx, "__editor_dpad_center", runtime.sphereMesh, -1);
    ctx.assetPipeline->UploadPendingGpuAssets();
    return true;
}

static bool UpdateDpadGizmo(EditorFrameContext& ctx,
                            const math::Vec3& center,
                            const math::Quat& basisRotation,
                            float size)
{
    if (!EnsureDpadGizmo(ctx))
        return false;

    SetDpadGizmoActive(ctx, true);
    DpadGizmoRuntime& runtime = GetDpadGizmoRuntime(ctx);
    const bool handlesInput = GizmoInputInView(ctx);

    const std::string normalMat[3] = {
        PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_rot.mat")),
        PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_gruen.mat")),
        PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_blau.mat"))
    };
    const std::string yellowMat = PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_gelb.mat"));
    const std::string centerMat = PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_weiss.mat"));

    const math::Vec3 axes[3] = {
        basisRotation.Rotate({1.f, 0.f, 0.f}),
        basisRotation.Rotate({0.f, 1.f, 0.f}),
        basisRotation.Rotate({0.f, 0.f, 1.f})
    };
    const math::Quat rotations[3] = {
        basisRotation * math::Quat::FromAxisAngleDeg({0.f, 1.f, 0.f}, 90.f),
        basisRotation * math::Quat::FromAxisAngleDeg({1.f, 0.f, 0.f}, -90.f),
        basisRotation
    };
    const float scale = std::max(0.001f, size / 8.0f);
    const float offsets[3] = {2.50218f, 2.11085f, 2.21877f};
    bool materialChanged = false;

    auto applyTransform = [&](EntityID entity,
                              const math::Vec3& position,
                              const math::Quat& rotation,
                              const math::Vec3& localScale)
    {
        if (auto* transform = ctx.world.Get<TransformComponent>(entity))
        {
            transform->localPosition = position;
            transform->localRotation = rotation;
            transform->localScale = localScale;
            transform->dirty = false;
            ++transform->localVersion;
            ++transform->worldVersion;
            transform->parentWorldVersion = 0u;
        }
        if (auto* worldTransform = ctx.world.Get<WorldTransformComponent>(entity))
        {
            worldTransform->position = position;
            worldTransform->rotation = rotation;
            worldTransform->scale = localScale;
            worldTransform->matrix = math::Mat4::TRS(position, rotation, localScale);
            worldTransform->inverse = worldTransform->matrix.InverseAffine();
        }
    };

    for (int i = 0; i < 3; ++i)
    {
        const EntityID entity = runtime.arrows[i];
        if (!IsLiveGizmoEntity<EditorDpadGizmoComponent>(ctx, entity))
            continue;
        if (GizmoAxisHiddenIn2D(ctx, i, false, false))
        {
            if (auto* active = ctx.world.Get<ActiveComponent>(entity))
                active->active = false;
            continue;
        }
        applyTransform(entity,
                       center + axes[i] * (offsets[i] * scale),
                       rotations[i],
                       {scale, scale, scale});
        const bool highlighted = handlesInput && (ctx.state.gizmoHoveredAxis == i || ctx.state.gizmoDragAxis == i);
        const std::string& materialPath = highlighted ? yellowMat : normalMat[i];
        if (auto* material = ctx.world.Get<MaterialComponent>(entity))
        {
            if (material->materialAssetPath != materialPath)
            {
                material->slotOverrides.clear();
                material->baseColorTexturePath.clear();
                material->materialAssetPath = materialPath;
                material->material = MaterialHandle::Invalid();
                materialChanged = true;
            }
        }
    }

    if (IsLiveGizmoEntity<EditorDpadGizmoComponent>(ctx, runtime.center))
    {
        applyTransform(runtime.center, center, basisRotation, {scale, scale, scale});
        const bool centerHov = handlesInput && (ctx.state.gizmoHoveredAxis == 3 || ctx.state.gizmoDragAxis == 3);
        const std::string& cMat = centerHov ? yellowMat : centerMat;
        if (auto* material = ctx.world.Get<MaterialComponent>(runtime.center))
        {
            if (material->materialAssetPath != cMat)
            {
                material->slotOverrides.clear();
                material->baseColorTexturePath.clear();
                material->materialAssetPath = cMat;
                material->material = MaterialHandle::Invalid();
                materialChanged = true;
            }
        }
    }

    if (materialChanged)
    {
        // Only the gizmo's own parts: a pass over the whole scene took seconds in
        // large scenes, and runs whenever the hover highlight changes.
        const EntityID parts[4] = {runtime.arrows[0], runtime.arrows[1], runtime.arrows[2], runtime.center};
        ResolveMaterialAssetBindings(ctx, parts);
    }
    return true;
}

struct RotateGizmoRuntime
{
    MeshHandle mesh;
    MeshHandle sphereMesh;
    EntityID rings[3]    = {NULL_ENTITY, NULL_ENTITY, NULL_ENTITY};
    EntityID center      = NULL_ENTITY;
    bool attemptedLoad   = false;
};

static RotateGizmoRuntime& GetRotateGizmoRuntime(const EditorFrameContext& ctx)
{
    static RotateGizmoRuntime scene, preview;
    return ctx.drawingAnimationPreviewGizmos ? preview : scene;
}

static EntityID CreateRotateGizmoEntity(EditorFrameContext& ctx,
                                        const char* name,
                                        MeshHandle mesh,
                                        int axis)
{
    const EntityID entity = ctx.world.CreateEntity();
    ctx.world.Add<ActiveComponent>(entity, ActiveComponent{false});
    ctx.world.Add<NameComponent>(entity, name);
    ctx.world.Add<TransformComponent>(entity);
    ctx.world.Add<WorldTransformComponent>(entity);
    ctx.world.Add<EditorRuntimeGizmoTag>(entity);
    ctx.world.Add<EditorRotateGizmoComponent>(entity, EditorRotateGizmoComponent{axis});

    MeshComponent meshComp{};
    meshComp.mesh = mesh;
    meshComp.castShadows = false;
    meshComp.receiveShadows = false;
    meshComp.layerMask = TransformGizmoLayer(ctx);
    if (const assets::MeshAsset* meshAsset = ctx.registry.meshes.Get(mesh))
        meshComp.meshAssetPath = meshAsset->path;
    ctx.world.Add<MeshComponent>(entity, meshComp);
    ctx.world.Add<MaterialComponent>(entity);
    return entity;
}

static void SetRotateGizmoActive(EditorFrameContext& ctx, bool active)
{
    RotateGizmoRuntime& runtime = GetRotateGizmoRuntime(ctx);
    auto setOne = [&](EntityID entity)
    {
        if (!IsLiveGizmoEntity<EditorRotateGizmoComponent>(ctx, entity)) return;
        if (auto* ac = ctx.world.Get<ActiveComponent>(entity))
            ac->active = active;
    };
    for (EntityID ring : runtime.rings)
        setOne(ring);
    setOne(runtime.center);
}

static bool EnsureRotateGizmo(EditorFrameContext& ctx)
{
    RotateGizmoRuntime& runtime = GetRotateGizmoRuntime(ctx);
    const bool alive =
        IsLiveGizmoEntity<EditorRotateGizmoComponent>(ctx, runtime.rings[0]) &&
        IsLiveGizmoEntity<EditorRotateGizmoComponent>(ctx, runtime.rings[1]) &&
        IsLiveGizmoEntity<EditorRotateGizmoComponent>(ctx, runtime.rings[2]) &&
        IsLiveGizmoEntity<EditorRotateGizmoComponent>(ctx, runtime.center);
    if (alive)
        return true;

    if (!ctx.assetPipeline)
        return false;
    if (runtime.attemptedLoad && (!runtime.mesh.IsValid() || !runtime.sphereMesh.IsValid()))
        return false;

    runtime.attemptedLoad = true;
    if (!runtime.mesh.IsValid())
        runtime.mesh = LoadEditorDpadMesh(ctx, EditorDpadAssetPath(ctx, "rotate.glb"));
    if (!runtime.sphereMesh.IsValid())
        runtime.sphereMesh = LoadEditorDpadMesh(ctx, EditorDpadAssetPath(ctx, "dpad_sphere.glb"));
    if (!runtime.mesh.IsValid() || !runtime.sphereMesh.IsValid())
        return false;

    DestroyGizmoEntities<EditorRotateGizmoComponent>(ctx, runtime.rings, runtime.center);
    runtime.rings[0] = CreateRotateGizmoEntity(ctx, "__editor_rotate_x",      runtime.mesh,       0);
    runtime.rings[1] = CreateRotateGizmoEntity(ctx, "__editor_rotate_y",      runtime.mesh,       1);
    runtime.rings[2] = CreateRotateGizmoEntity(ctx, "__editor_rotate_z",      runtime.mesh,       2);
    runtime.center   = CreateRotateGizmoEntity(ctx, "__editor_rotate_center", runtime.sphereMesh, -1);
    ctx.assetPipeline->UploadPendingGpuAssets();
    return true;
}

static void BuildRotateGizmoVisualRotations(const math::Quat& basisRotation,
                                            math::Quat (&rotations)[3])
{
    // rotate.glb braucht eine feste Y-Korrektur. In World bleibt basisRotation
    // Identity; in Local kommt die Objektrotation aus DrawRotationGizmo dazu.
    const math::Quat visualBasis =
        basisRotation * math::Quat::FromAxisAngleDeg({0.f, 1.f, 0.f}, 90.f);
    rotations[0] = visualBasis * math::Quat::FromAxisAngleDeg({1.f, 0.f, 0.f}, -90.f);
    rotations[1] = visualBasis;
    rotations[2] = visualBasis * math::Quat::FromAxisAngleDeg({0.f, 0.f, 1.f}, -90.f);
}

static bool UpdateRotateGizmo(EditorFrameContext& ctx,
                              const math::Vec3& center,
                              const math::Quat& basisRotation,
                              float radius)
{
    if (!EnsureRotateGizmo(ctx))
        return false;

    SetRotateGizmoActive(ctx, true);
    RotateGizmoRuntime& runtime = GetRotateGizmoRuntime(ctx);
    const bool handlesInput = GizmoInputInView(ctx);

    const std::string normalMat[3] = {
        PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_rot.mat")),
        PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_gruen.mat")),
        PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_blau.mat"))
    };
    const std::string yellowMat = PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_gelb.mat"));

    math::Quat rotations[3];
    BuildRotateGizmoVisualRotations(basisRotation, rotations);
    constexpr float kRotateMeshRadius = 1.3088281f;
    const float scale = std::max(0.001f, radius / kRotateMeshRadius);
    bool materialChanged = false;

    auto applyTransform = [&](EntityID entity,
                              const math::Quat& rotation,
                              const math::Vec3& localScale)
    {
        if (auto* transform = ctx.world.Get<TransformComponent>(entity))
        {
            transform->localPosition = center;
            transform->localRotation = rotation;
            transform->localScale = localScale;
            transform->dirty = false;
            ++transform->localVersion;
            ++transform->worldVersion;
            transform->parentWorldVersion = 0u;
        }
        if (auto* worldTransform = ctx.world.Get<WorldTransformComponent>(entity))
        {
            worldTransform->position = center;
            worldTransform->rotation = rotation;
            worldTransform->scale = localScale;
            worldTransform->matrix = math::Mat4::TRS(center, rotation, localScale);
            worldTransform->inverse = worldTransform->matrix.InverseAffine();
        }
    };

    for (int i = 0; i < 3; ++i)
    {
        const EntityID entity = runtime.rings[i];
        if (!IsLiveGizmoEntity<EditorRotateGizmoComponent>(ctx, entity))
            continue;
        if (GizmoAxisHiddenIn2D(ctx, i, true))
        {
            if (auto* active = ctx.world.Get<ActiveComponent>(entity))
                active->active = false;
            continue;
        }

        applyTransform(entity, rotations[i], {scale, scale, scale});
        const bool highlighted = handlesInput && (ctx.state.rotGizmoHoveredAxis == i || ctx.state.rotGizmoDragAxis == i);
        const std::string& materialPath = highlighted ? yellowMat : normalMat[i];
        if (auto* material = ctx.world.Get<MaterialComponent>(entity))
        {
            if (material->materialAssetPath != materialPath)
            {
                material->slotOverrides.clear();
                material->baseColorTexturePath.clear();
                material->materialAssetPath = materialPath;
                material->material = MaterialHandle::Invalid();
                materialChanged = true;
            }
        }
    }

    // Center-Sphere (Trackball, axis 3)
    if (IsLiveGizmoEntity<EditorRotateGizmoComponent>(ctx, runtime.center))
    {
        const float sphereScale = scale * 0.16f;  // gleiche Sichtgröße wie Positions-Sphere
        if (auto* transform = ctx.world.Get<TransformComponent>(runtime.center))
        {
            transform->localPosition = center;
            transform->localRotation = math::Quat::Identity();
            transform->localScale    = {sphereScale, sphereScale, sphereScale};
            transform->dirty = false;
            ++transform->localVersion; ++transform->worldVersion;
            transform->parentWorldVersion = 0u;
        }
        if (auto* wt = ctx.world.Get<WorldTransformComponent>(runtime.center))
        {
            const math::Vec3 ls{sphereScale, sphereScale, sphereScale};
            wt->position = center;
            wt->rotation = math::Quat::Identity();
            wt->scale    = ls;
            wt->matrix   = math::Mat4::TRS(center, math::Quat::Identity(), ls);
            wt->inverse  = wt->matrix.InverseAffine();
        }
        const bool hov = handlesInput && (ctx.state.rotGizmoHoveredAxis == 3 || ctx.state.rotGizmoDragAxis == 3);
        const std::string matPath = hov
            ? yellowMat
            : PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_weiss.mat"));
        if (auto* material = ctx.world.Get<MaterialComponent>(runtime.center))
        {
            if (material->materialAssetPath != matPath)
            {
                material->slotOverrides.clear();
                material->baseColorTexturePath.clear();
                material->materialAssetPath = matPath;
                material->material          = MaterialHandle::Invalid();
                materialChanged             = true;
            }
        }
    }

    if (materialChanged)
    {
        // Only the gizmo's own parts: a pass over the whole scene took seconds in
        // large scenes, and runs whenever the hover highlight changes.
        const EntityID parts[4] = {runtime.rings[0], runtime.rings[1], runtime.rings[2], runtime.center};
        ResolveMaterialAssetBindings(ctx, parts);
    }
    return true;
}

// =============================================================================
// Scale-Gizmo — drei farbige Pfeile (scale.glb) entlang X / Y / Z
// =============================================================================

struct ScaleGizmoRuntime
{
    MeshHandle scaleMesh;
    MeshHandle sphereMesh;
    EntityID   arrows[3]     = {NULL_ENTITY, NULL_ENTITY, NULL_ENTITY};
    EntityID   center        = NULL_ENTITY;
    bool       attemptedLoad = false;
};

static ScaleGizmoRuntime& GetScaleGizmoRuntime(const EditorFrameContext& ctx)
{
    static ScaleGizmoRuntime scene, preview;
    return ctx.drawingAnimationPreviewGizmos ? preview : scene;
}

static EntityID CreateScaleGizmoEntity(EditorFrameContext& ctx,
                                       const char* name,
                                       MeshHandle mesh,
                                       int axis)
{
    const EntityID entity = ctx.world.CreateEntity();
    ctx.world.Add<ActiveComponent>(entity, ActiveComponent{false});
    ctx.world.Add<NameComponent>(entity, name);
    ctx.world.Add<TransformComponent>(entity);
    ctx.world.Add<WorldTransformComponent>(entity);
    ctx.world.Add<EditorRuntimeGizmoTag>(entity);
    ctx.world.Add<EditorScaleGizmoComponent>(entity, EditorScaleGizmoComponent{axis});

    MeshComponent meshComp{};
    meshComp.mesh         = mesh;
    meshComp.castShadows  = false;
    meshComp.receiveShadows = false;
    meshComp.layerMask    = TransformGizmoLayer(ctx);
    if (const assets::MeshAsset* meshAsset = ctx.registry.meshes.Get(mesh))
        meshComp.meshAssetPath = meshAsset->path;
    ctx.world.Add<MeshComponent>(entity, meshComp);
    ctx.world.Add<MaterialComponent>(entity);
    return entity;
}

static void SetScaleGizmoActive(EditorFrameContext& ctx, bool active)
{
    ScaleGizmoRuntime& runtime = GetScaleGizmoRuntime(ctx);
    auto setOne = [&](EntityID entity)
    {
        if (!IsLiveGizmoEntity<EditorScaleGizmoComponent>(ctx, entity)) return;
        if (auto* ac = ctx.world.Get<ActiveComponent>(entity))
            ac->active = active;
    };
    for (EntityID arrow : runtime.arrows)
        setOne(arrow);
    setOne(runtime.center);
}

static bool EnsureScaleGizmo(EditorFrameContext& ctx)
{
    ScaleGizmoRuntime& runtime = GetScaleGizmoRuntime(ctx);
    const bool alive =
        IsLiveGizmoEntity<EditorScaleGizmoComponent>(ctx, runtime.arrows[0]) &&
        IsLiveGizmoEntity<EditorScaleGizmoComponent>(ctx, runtime.arrows[1]) &&
        IsLiveGizmoEntity<EditorScaleGizmoComponent>(ctx, runtime.arrows[2]) &&
        IsLiveGizmoEntity<EditorScaleGizmoComponent>(ctx, runtime.center);
    if (alive)
        return true;

    if (!ctx.assetPipeline)
        return false;
    if (runtime.attemptedLoad && (!runtime.scaleMesh.IsValid() || !runtime.sphereMesh.IsValid()))
        return false;

    runtime.attemptedLoad = true;
    if (!runtime.scaleMesh.IsValid())
        runtime.scaleMesh  = LoadEditorDpadMesh(ctx, EditorDpadAssetPath(ctx, "scale.glb"));
    if (!runtime.sphereMesh.IsValid())
        runtime.sphereMesh = LoadEditorDpadMesh(ctx, EditorDpadAssetPath(ctx, "dpad_sphere.glb"));
    if (!runtime.scaleMesh.IsValid() || !runtime.sphereMesh.IsValid())
        return false;

    DestroyGizmoEntities<EditorScaleGizmoComponent>(ctx, runtime.arrows, runtime.center);
    runtime.arrows[0] = CreateScaleGizmoEntity(ctx, "__editor_scale_x",      runtime.scaleMesh,  0);
    runtime.arrows[1] = CreateScaleGizmoEntity(ctx, "__editor_scale_y",      runtime.scaleMesh,  1);
    runtime.arrows[2] = CreateScaleGizmoEntity(ctx, "__editor_scale_z",      runtime.scaleMesh,  2);
    runtime.center    = CreateScaleGizmoEntity(ctx, "__editor_scale_center", runtime.sphereMesh, -1);
    ctx.assetPipeline->UploadPendingGpuAssets();
    return true;
}

static bool UpdateScaleGizmo(EditorFrameContext& ctx,
                             const math::Vec3& center,
                             const math::Quat& basisRotation,
                             float size)
{
    if (!EnsureScaleGizmo(ctx))
        return false;

    SetScaleGizmoActive(ctx, true);
    ScaleGizmoRuntime& runtime = GetScaleGizmoRuntime(ctx);
    const bool handlesInput = GizmoInputInView(ctx);

    const std::string normalMat[3] = {
        PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_rot.mat")),
        PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_gruen.mat")),
        PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_blau.mat"))
    };
    const std::string yellowMat = PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_gelb.mat"));
    const std::string centerMat = PathToGenericUtf8(EditorDpadAssetPath(ctx, "dpad_weiss.mat"));

    const math::Vec3 axes[3] = {
        basisRotation.Rotate({1.f, 0.f, 0.f}),
        basisRotation.Rotate({0.f, 1.f, 0.f}),
        basisRotation.Rotate({0.f, 0.f, 1.f})
    };
    const math::Quat rotations[3] = {
        basisRotation * math::Quat::FromAxisAngleDeg({0.f, 1.f, 0.f},  90.f),
        basisRotation * math::Quat::FromAxisAngleDeg({1.f, 0.f, 0.f}, -90.f),
        basisRotation
    };
    const float scale = std::max(0.001f, size / 8.0f);
    const float offsets[3] = {2.50218f, 2.11085f, 2.21877f};
    bool materialChanged = false;

    auto applyTransform = [&](EntityID entity,
                              const math::Vec3& position,
                              const math::Quat& rotation,
                              const math::Vec3& localScale)
    {
        if (auto* transform = ctx.world.Get<TransformComponent>(entity))
        {
            transform->localPosition = position;
            transform->localRotation = rotation;
            transform->localScale    = localScale;
            transform->dirty         = false;
            ++transform->localVersion;
            ++transform->worldVersion;
            transform->parentWorldVersion = 0u;
        }
        if (auto* worldTransform = ctx.world.Get<WorldTransformComponent>(entity))
        {
            worldTransform->position = position;
            worldTransform->rotation = rotation;
            worldTransform->scale    = localScale;
            worldTransform->matrix   = math::Mat4::TRS(position, rotation, localScale);
            worldTransform->inverse  = worldTransform->matrix.InverseAffine();
        }
    };

    for (int i = 0; i < 3; ++i)
    {
        const EntityID entity = runtime.arrows[i];
        if (!IsLiveGizmoEntity<EditorScaleGizmoComponent>(ctx, entity))
            continue;
        if (GizmoAxisHiddenIn2D(ctx, i, false))
        {
            if (auto* active = ctx.world.Get<ActiveComponent>(entity))
                active->active = false;
            continue;
        }
        applyTransform(entity,
                       center + axes[i] * (offsets[i] * scale),
                       rotations[i],
                       {scale, scale, scale});
        const bool highlighted = handlesInput && (ctx.state.sclGizmoHoveredAxis == i || ctx.state.sclGizmoDragAxis == i);
        const std::string& materialPath = highlighted ? yellowMat : normalMat[i];
        if (auto* material = ctx.world.Get<MaterialComponent>(entity))
        {
            if (material->materialAssetPath != materialPath)
            {
                material->slotOverrides.clear();
                material->baseColorTexturePath.clear();
                material->materialAssetPath = materialPath;
                material->material          = MaterialHandle::Invalid();
                materialChanged             = true;
            }
        }
    }

    // Center-Sphere (axis 3 = uniform)
    if (IsLiveGizmoEntity<EditorScaleGizmoComponent>(ctx, runtime.center))
    {
        applyTransform(runtime.center, center, basisRotation, {scale, scale, scale});
        const bool highlighted = handlesInput && (ctx.state.sclGizmoHoveredAxis == 3 || ctx.state.sclGizmoDragAxis == 3);
        const std::string& matPath = highlighted ? yellowMat : centerMat;
        if (auto* material = ctx.world.Get<MaterialComponent>(runtime.center))
        {
            if (material->materialAssetPath != matPath)
            {
                material->slotOverrides.clear();
                material->baseColorTexturePath.clear();
                material->materialAssetPath = matPath;
                material->material          = MaterialHandle::Invalid();
                materialChanged             = true;
            }
        }
    }

    if (materialChanged)
    {
        // Only the gizmo's own parts: a pass over the whole scene took seconds in
        // large scenes, and runs whenever the hover highlight changes.
        const EntityID parts[4] = {runtime.arrows[0], runtime.arrows[1], runtime.arrows[2], runtime.center};
        ResolveMaterialAssetBindings(ctx, parts);
    }
    return true;
}

// ── Raster-Snapping ──────────────────────────────────────────────────────────
// Strg waehrend des Ziehens kehrt den Schalter um (an → frei, aus → gerastert),
// wie Unitys Increment-Snap; die Schalter selbst sitzen in der Menueleiste (Unreal).
static bool IsSnapActive(bool enabled)
{
    return enabled != ImGui::GetIO().KeyCtrl;
}

static float SnapTo(float value, float step)
{
    return step > 0.f ? std::round(value / step) * step : value;
}

// 2D view: moved objects land on whole virtual pixels of the 2D camera (x, y),
// unless the move grid is on (it wins, Ctrl swaps it as everywhere).
static math::Vec3 SnapToPixels2D(const EditorState& st, math::Vec3 position)
{
    if (!st.viewport2D || st.viewport2DPixelStep <= 0.f || IsSnapActive(st.snap.moveEnabled))
        return position;
    position.x = SnapTo(position.x, st.viewport2DPixelStep);
    position.y = SnapTo(position.y, st.viewport2DPixelStep);
    return position;
}

} // namespace

namespace detail {

// Trackt die Bewegungsachse des selektierten Entitys anhand des Weltpositions-Deltas.
// Muss jeden Frame vor SnapEntityToSurface aufgerufen werden.
void UpdateSnapAxis(EditorFrameContext& ctx)
{
    EditorState& st = ctx.state;
    const EntityID selected = st.selectedEntity;

    if (!selected.IsValid())
    {
        st.snapAxis = -1;
        return;
    }

    const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);
    if (!wtc) { st.snapAxis = -1; return; }

    const math::Vec3 delta = {
        std::abs(wtc->position.x - st.snapLastPos.x),
        std::abs(wtc->position.y - st.snapLastPos.y),
        std::abs(wtc->position.z - st.snapLastPos.z)
    };
    st.snapLastPos = wtc->position;

    constexpr float kThreshold = 0.0005f; // unter diesem Wert: keine Bewegung erkannt
    const float maxDelta = std::max({delta.x, delta.y, delta.z});
    if (maxDelta < kThreshold)
        return; // Achse beibehalten wenn keine Bewegung

    if (delta.x >= delta.y && delta.x >= delta.z)      st.snapAxis = 0;
    else if (delta.y >= delta.x && delta.y >= delta.z) st.snapAxis = 1;
    else                                                st.snapAxis = 2;
}

// Rastet das selektierte Entity an der nächsten Oberfläche entlang der erkannten Achse ein.
// snapAxis == -1: alle 6 Richtungen; 0/1/2: nur ±X/±Y/±Z.
void SnapEntityToSurface(EditorFrameContext& ctx)
{
    const EntityID selected = ctx.state.selectedEntity;
    if (!selected.IsValid()) return;

    const auto* bounds = std::as_const(ctx.world).Get<BoundsComponent>(selected);
    const auto* wtc    = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);
    auto*       tc     = ctx.world.Get<TransformComponent>(selected);
    if (!bounds || !wtc || !tc) return;

    const math::Vec3 cx = bounds->centerWorld;
    const math::Vec3 ex = bounds->extentsWorld;

    struct SnapCandidate { math::Vec3 origin; math::Vec3 dir; };
    const SnapCandidate kAll[6] = {
        { {cx.x - ex.x, cx.y, cx.z}, {-1.f,  0.f,  0.f} },
        { {cx.x + ex.x, cx.y, cx.z}, { 1.f,  0.f,  0.f} },
        { {cx.x, cx.y - ex.y, cx.z}, { 0.f, -1.f,  0.f} },
        { {cx.x, cx.y + ex.y, cx.z}, { 0.f,  1.f,  0.f} },
        { {cx.x, cx.y, cx.z - ex.z}, { 0.f,  0.f, -1.f} },
        { {cx.x, cx.y, cx.z + ex.z}, { 0.f,  0.f,  1.f} },
    };

    // Kandidaten nach erkannter Achse filtern
    const int axis = ctx.state.snapAxis;
    int first = 0, last = 6;
    if (axis == 0) { first = 0; last = 2; } // ±X
    if (axis == 1) { first = 2; last = 4; } // ±Y
    if (axis == 2) { first = 4; last = 6; } // ±Z

    constexpr float kMaxDist = 50.f;
    float      bestT   = kMaxDist;
    math::Vec3 bestDir = {0.f, -1.f, 0.f};
    bool       found   = false;

    for (int ci = first; ci < last; ++ci)
    {
        const auto& cand = kAll[ci];
        ctx.world.ForEachAlive([&](EntityID e)
        {
            if (e == selected) return;
            const auto* ob = std::as_const(ctx.world).Get<BoundsComponent>(e);
            if (!ob) return;
            const float t = RayVsWorldAABB(cand.origin, cand.dir, *ob);
            if (t > 0.f && t < bestT)
            {
                bestT   = t;
                bestDir = cand.dir;
                found   = true;
            }
        });
    }

    if (!found) return;

    const math::Vec3 newWorldPos = wtc->position + bestDir * bestT;

    EditComponents<TransformComponent>(ctx, "history.position", selected, [&] {
        SetWorldPosition(ctx, selected, *tc, newWorldPos);
    });
}

// ── Phase 1: DebugDraw-Rendering ─────────────────────────────────────────────
// Wird aus DrawLightDebugLines (Pre-Render-Phase, vor ImGui::NewFrame) aufgerufen.
// Flaechen-Griffe der Kollisionsbox (wie Unity/Unreal): gefuelltes Quadrat, immer zur
// Kamera gedreht, feste Groesse in Pixeln. Zeichnen und Picking nutzen dieselbe
// Rechnung, damit Sichtbares und Klickbares uebereinstimmen.
static constexpr float kOBBHandleRadiusPx = 3.5f;   // Quadrat ~7 px
static constexpr float kOBBGizmoClearPx   = 20.f;   // Abstand zur Mitte des Verschiebe-Gizmos

struct OBBHandleView
{
    bool       onScreen    = false;
    bool       pickable    = false;   // nicht unter der Gizmo-Mitte
    bool       facesCamera = false;   // Vorderseite: wird bei Ueberlappung bevorzugt
    ImVec2     screen{};
    float      worldRadius = 0.f;     // kOBBHandleRadiusPx in Welt-Einheiten auf dieser Tiefe
};

static math::Vec3 EditorCameraForward(const EditorCameraState& cam)
{
    return math::Quat::FromEulerDeg(cam.pitchDeg, cam.yawDeg, 0.f).Rotate({0.f, 0.f, -1.f});
}

// Zur Kamera gedrehtes, gefuelltes Quadrat (halbe Kantenlaenge half) aus dicht
// liegenden Linien plus dunklem Rand; lines ~ Kantenlaenge in Pixeln.
static void DrawCameraFacingSquare(engine::addons::debug_draw::DebugDrawRenderer& dd,
                                   const EditorCameraState& cam, const math::Vec3& center,
                                   float half, int lines, const math::Vec4& fill)
{
    const math::Quat rot = math::Quat::FromEulerDeg(cam.pitchDeg, cam.yawDeg, 0.f);
    const math::Vec3 right = rot.Rotate({1.f, 0.f, 0.f}) * half;
    const math::Vec3 up    = rot.Rotate({0.f, 1.f, 0.f}) * half;
    lines = std::max(lines, 2);
    for (int i = 0; i < lines; ++i)
    {
        const float t = -1.f + 2.f * static_cast<float>(i) / static_cast<float>(lines - 1);
        dd.Line(center - right + up * t, center + right + up * t, fill);
    }
    const math::Vec4 edge{fill.x * 0.3f, fill.y * 0.3f, fill.z * 0.3f, 1.f};
    const math::Vec3 r = right * 1.15f;
    const math::Vec3 u = up * 1.15f;
    dd.Line(center - r - u, center + r - u, edge);
    dd.Line(center + r - u, center + r + u, edge);
    dd.Line(center + r + u, center - r + u, edge);
    dd.Line(center - r + u, center - r - u, edge);
}

// Liegt das Symbol eines anderen Objekts (Licht, Partikel, Kamera ...) unter der Maus,
// hat es Vorrang vor allen Gizmo-Griffen der Auswahl. Sonst waeren nah beieinander
// liegende Symbole nicht erreichbar, weil sie auf Pfeilen/Ringen des Gizmos liegen.
// Mit Weiterschalten: ein Symbol unter dem ausgewaehlten zaehlt ebenfalls.
static bool ForeignEditorIconUnderMouse(EditorFrameContext& ctx)
{
    const EntityID icon = PickEditorIcon(ctx, ImGui::GetIO().MousePos, /*cycleFromSelection=*/true);
    if (!icon.IsValid() || icon == ctx.state.selectedEntity)
        return false;
    const auto& multi = ctx.state.multiSelection;
    return std::find(multi.begin(), multi.end(), icon) == multi.end();
}

// Welt-Einheiten pro Bildschirmpixel in der Sichttiefe depth (vertikal ueber die
// Fensterhoehe, wie WorldToScreenPx abbildet).
static float EditorUnitsPerPixel(const EditorFrameContext& ctx, float depth)
{
    const EditorCameraState& cam = ctx.state.editorCamera;
    const float tanHalfFov = std::tan(cam.fovDeg * math::DEG_TO_RAD * 0.5f);
    return 2.f * std::max(depth, cam.nearPlane) * tanHalfFov / GetSceneScreenRect(ctx).size.y;
}

static std::array<OBBHandleView, 6> ComputeOBBHandleViews(const EditorFrameContext& ctx,
                                                          const std::array<OBBFace, 6>& faces,
                                                          const math::Vec3& pivotWorld)
{
    const EditorCameraState& cam = ctx.state.editorCamera;
    const math::Vec3 camForward = EditorCameraForward(cam);
    const math::Mat4 vp = BuildEditorViewProjection(ctx);
    const SceneScreenRect display = GetSceneScreenRect(ctx);

    ImVec2 pivotScreen{};
    const bool pivotOnScreen = WorldToScreenPx(pivotWorld, vp, display, pivotScreen);

    std::array<OBBHandleView, 6> views{};
    for (int i = 0; i < 6; ++i)
    {
        const OBBFace& f = faces[i];
        OBBHandleView& v = views[i];
        const math::Vec3 toFace = f.worldCenter - cam.position;
        const float depth = math::Vec3::Dot(toFace, camForward);
        if (depth <= cam.nearPlane || !WorldToScreenPx(f.worldCenter, vp, display, v.screen))
            continue;
        v.onScreen = true;
        v.worldRadius = kOBBHandleRadiusPx * EditorUnitsPerPixel(ctx, depth);

        const bool facesCamera = math::Vec3::Dot(f.worldNormal, toFace) < 0.f;
        bool underGizmo = false;
        if (pivotOnScreen)
        {
            const float dx = v.screen.x - pivotScreen.x;
            const float dy = v.screen.y - pivotScreen.y;
            underGizmo = dx * dx + dy * dy < kOBBGizmoClearPx * kOBBGizmoClearPx;
        }
        // Rueckseiten bleiben greifbar (sonst ist die hintere Flaeche unerreichbar),
        // werden aber blasser gezeichnet und verlieren bei Ueberlappung.
        v.facesCamera = facesCamera;
        v.pickable = !underGizmo;
    }
    return views;
}

// Liest obbHoveredFace aus dem letzten ImGui-Frame für Hover-Highlighting.
void DrawOBBDebugLines(EditorFrameContext& ctx)
{
    if (!ctx.debugDraw) return;
    const EntityID selected = ctx.state.selectedEntity;
    if (!selected.IsValid()) return;
    EditableBox box;
    if (!FindEditableBox(ctx, selected, box)) return;
    const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);

    using namespace engine::addons::debug_draw;
    DebugDrawRenderer& dd = *ctx.debugDraw;

    // Trigger orange, feste Kollision gruen (the volume draws its own box lines)
    if (box.source == EditableBoxSource::Collider)
    {
        OBBComponent shapeBox{};
        shapeBox.centerOffset = *box.centerOffset;
        shapeBox.orientation  = box.orientation;
        shapeBox.halfExtents  = *box.halfExtents;
        dd.Box(ComputeOBBCorners(wtc->matrix, shapeBox), math::Vec4{0.f, 1.f, 0.2f, 1.f});
    }
    else if (const auto* obb = box.source == EditableBoxSource::Obb ? std::as_const(ctx.world).Get<OBBComponent>(selected) : nullptr)
    {
        const math::Vec4 boxColor = obb->isTrigger ? math::Vec4{1.f, 0.6f, 0.f, 1.f}
                                                   : math::Vec4{0.f, 1.f, 0.2f, 1.f};
        dd.Box(ComputeOBBCorners(wtc->matrix, *obb), boxColor);
    }

    const auto faces = ComputeBoxFaces(box);
    const auto views = ComputeOBBHandleViews(ctx, faces, wtc->position);

    for (int i = 0; i < 6; ++i)
    {
        const OBBHandleView& v = views[i];
        if (!v.onScreen)
            continue;

        const bool hovered = ctx.state.obbHoveredFace == i || ctx.state.obbDragFaceIdx == i;
        const float scale = hovered ? 1.4f : 1.f;
        const float r = v.worldRadius * scale;
        math::Vec4 col = hovered ? math::Vec4{1.f, 0.4f, 0.f, 1.f}
                                 : math::Vec4{1.f, 0.9f, 0.f, 1.f};
        if (!hovered && (!v.pickable || !v.facesCamera))
        {
            // Unter dem Gizmo (gesperrt) bzw. Rueckseite: abgedunkelt, da
            // Overlay-Linien nicht blenden.
            const float k = v.pickable ? 0.6f : 0.3f;
            col = math::Vec4{col.x * k, col.y * k, col.z * k, 1.f};
        }

        DrawCameraFacingSquare(dd, ctx.state.editorCamera, faces[i].worldCenter, r,
                               static_cast<int>(kOBBHandleRadiusPx * 2.f * scale) + 1, col);
    }
}

// Influence box of the selected reflection probe, its inner blend boundary
// and a cross at the capture point.
void DrawReflectionProbeLines(EditorFrameContext& ctx)
{
    if (!ctx.debugDraw) return;
    const EntityID selected = ctx.state.selectedEntity;
    if (!selected.IsValid() || !ctx.world.IsAlive(selected)) return;
    const auto* probe = std::as_const(ctx.world).Get<ReflectionProbeComponent>(selected);
    const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);
    if (!probe || !wtc) return;

    const math::Vec3 capture = wtc->position;
    const math::Quat rot = wtc->rotation.Normalized();
    const math::Vec3 center = capture + rot.Rotate(probe->boxOffset);
    auto boxCorners = [&](const math::Vec3& e) {
        const math::Vec3 local[8] = {
            {-e.x,-e.y,-e.z}, { e.x,-e.y,-e.z}, { e.x, e.y,-e.z}, {-e.x, e.y,-e.z},
            {-e.x,-e.y, e.z}, { e.x,-e.y, e.z}, { e.x, e.y, e.z}, {-e.x, e.y, e.z}
        };
        std::array<math::Vec3, 8> out;
        for (int i = 0; i < 8; ++i)
            out[i] = center + rot.Rotate(local[i]);
        return out;
    };
    const math::Vec4 color{ 1.f, 0.7f, 0.1f, 1.f };
    engine::addons::debug_draw::DebugDrawRenderer& dd = *ctx.debugDraw;
    dd.Box(boxCorners(probe->extents), color);
    // Inner edge of the blend band: inside it the probe has full weight.
    const float b = probe->blendDistance;
    const math::Vec3 inner{ probe->extents.x - b, probe->extents.y - b, probe->extents.z - b };
    if (b > 0.f && inner.x > 0.f && inner.y > 0.f && inner.z > 0.f)
        dd.Box(boxCorners(inner), math::Vec4{ 1.f, 0.7f, 0.1f, 0.35f });
    const float m = 0.25f;
    for (const math::Vec3& axis : { math::Vec3{ m, 0.f, 0.f }, math::Vec3{ 0.f, m, 0.f },
                                    math::Vec3{ 0.f, 0.f, m } })
        dd.Line(capture - axis, capture + axis, color);
}

// Box of the selected post-process volume and, dashed, the inner edge of its
// blend band (inside it the volume has full weight). Global volumes: no box.
// The face handles come from DrawOBBDebugLines / UpdateOBBHandles.
void DrawPostProcessVolumeLines(EditorFrameContext& ctx)
{
    if (!ctx.debugDraw) return;
    const EntityID selected = ctx.state.selectedEntity;
    if (!selected.IsValid() || !ctx.world.IsAlive(selected)) return;
    const auto* volume = std::as_const(ctx.world).Get<PostProcessVolumeComponent>(selected);
    const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);
    if (!volume || !wtc || volume->global) return;

    const math::Quat rot = wtc->rotation.Normalized();
    const math::Vec3 center = wtc->position + rot.Rotate(volume->boxOffset);
    auto boxCorners = [&](const math::Vec3& e) {
        const math::Vec3 local[8] = {
            {-e.x,-e.y,-e.z}, { e.x,-e.y,-e.z}, { e.x, e.y,-e.z}, {-e.x, e.y,-e.z},
            {-e.x,-e.y, e.z}, { e.x,-e.y, e.z}, { e.x, e.y, e.z}, {-e.x, e.y, e.z}
        };
        std::array<math::Vec3, 8> out;
        for (int i = 0; i < 8; ++i)
            out[i] = center + rot.Rotate(local[i]);
        return out;
    };
    const math::Vec4 color{ 0.35f, 0.75f, 1.f, 1.f };
    engine::addons::debug_draw::DebugDrawRenderer& dd = *ctx.debugDraw;
    dd.Box(boxCorners(volume->extents), color);

    const float b = volume->blendDistance;
    const math::Vec3 inner{ volume->extents.x - b, volume->extents.y - b, volume->extents.z - b };
    if (b > 0.f && inner.x > 0.f && inner.y > 0.f && inner.z > 0.f)
    {
        const auto c = boxCorners(inner);
        static constexpr int kEdges[12][2] = { {0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},
                                               {0,4},{1,5},{2,6},{3,7} };
        const math::Vec4 dashColor{ 0.35f, 0.75f, 1.f, 0.6f };
        for (const auto& e : kEdges)
        {
            const math::Vec3 a = c[e[0]];
            const math::Vec3 d = c[e[1]] - a;
            const float length = d.Length();
            // Dashes of about 0.25 m, at least 4 per edge.
            const int dashes = std::clamp(static_cast<int>(length / 0.25f), 4, 256);
            for (int i = 0; i < dashes; ++i)
            {
                const float t0 = static_cast<float>(i) / static_cast<float>(dashes);
                const float t1 = (static_cast<float>(i) + 0.5f) / static_cast<float>(dashes);
                dd.Line(a + d * t0, a + d * t1, dashColor);
            }
        }
    }
}

// Aim constraint of the selected object: its axis, the line to the target and
// the limits as two arcs around the animated direction.
void DrawAimConstraintLines(EditorFrameContext& ctx)
{
    if (!ctx.debugDraw) return;
    const EntityID selected = ctx.state.selectedEntity;
    if (!selected.IsValid() || !ctx.world.IsAlive(selected)) return;
    const auto* aim = std::as_const(ctx.world).Get<AimConstraintComponent>(selected);
    const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);
    if (!aim || !wtc) return;

    engine::addons::debug_draw::DebugDrawRenderer& dd = *ctx.debugDraw;
    const math::Vec3 origin = wtc->position;
    const math::Vec3 axis = wtc->matrix.TransformDirection(AimAxisVector(aim->axis)).Normalized();
    if (axis.LengthSq() < 0.5f) return;

    // The target: while playing what the solver used, else the target object.
    bool hasTarget = aim->solved;
    math::Vec3 target = aim->targetWorld;
    if (!hasTarget && ctx.world.IsAlive(aim->targetEntity))
        if (const auto* targetWorld = std::as_const(ctx.world).Get<WorldTransformComponent>(aim->targetEntity))
        {
            target = targetWorld->position;
            hasTarget = true;
        }
    const float distance = hasTarget ? (target - origin).Length() : 0.f;
    const float radius = hasTarget ? std::clamp(distance * 0.5f, 0.05f, 0.4f) : 0.4f;

    const math::Vec4 axisColor{0.35f, 0.9f, 1.f, 1.f};
    const math::Vec4 targetColor{1.f, 0.85f, 0.3f, 1.f};
    const math::Vec4 limitColor{1.f, 0.55f, 0.25f, 0.9f};
    dd.Line(origin, origin + axis * (radius * 1.25f), axisColor);
    if (hasTarget)
    {
        dd.Line(origin, target, targetColor);
        const float cross = radius * 0.15f;
        dd.Line(target - math::Vec3{cross, 0.f, 0.f}, target + math::Vec3{cross, 0.f, 0.f}, targetColor);
        dd.Line(target - math::Vec3{0.f, cross, 0.f}, target + math::Vec3{0.f, cross, 0.f}, targetColor);
        dd.Line(target - math::Vec3{0.f, 0.f, cross}, target + math::Vec3{0.f, 0.f, cross}, targetColor);
    }

    // Limits are measured against the animated direction (outside play: the axis as it stands).
    const math::Vec3 forward = aim->solved ? aim->animatedDirectionWorld : axis;
    math::Vec3 up{0.f, 1.f, 0.f};
    if (const EntityID animator = engine::addons::animation::FindAimAnimator(ctx.world, selected); animator.IsValid())
        if (const auto* animatorWorld = std::as_const(ctx.world).Get<WorldTransformComponent>(animator))
            up = animatorWorld->matrix.TransformDirection({0.f, 1.f, 0.f}).Normalized();
    math::Vec3 right = math::Vec3::Cross(up, forward);
    if (right.Length() < 1e-4f)
        right = math::Vec3::Cross(std::abs(forward.x) < 0.9f ? math::Vec3{1.f, 0.f, 0.f} : math::Vec3{0.f, 1.f, 0.f}, forward);
    right = right.Normalized();
    const math::Vec3 upward = math::Vec3::Cross(forward, right);
    const auto arc = [&](const math::Vec3& side, float limitDeg) {
        if (limitDeg <= 0.f)
            return;
        const int segments = std::max(2, static_cast<int>(limitDeg * 2.f / 6.f));
        const auto point = [&](int i) {
            const float angle = (-limitDeg + 2.f * limitDeg * static_cast<float>(i) / static_cast<float>(segments)) * math::DEG_TO_RAD;
            return origin + (side * std::sin(angle) + forward * std::cos(angle)) * radius;
        };
        for (int i = 0; i < segments; ++i)
            dd.Line(point(i), point(i + 1), limitColor);
        dd.Line(origin, point(0), limitColor);
        dd.Line(origin, point(segments), limitColor);
    };
    arc(right, std::min(aim->maxYaw, 180.f));
    arc(upward, std::min(aim->maxPitch, 90.f));
}

// Foot placement of the selected figure: per foot the ray, while playing also
// the ground it found and where the foot was sent.
void DrawFootPlacementLines(EditorFrameContext& ctx)
{
    if (!ctx.debugDraw) return;
    const EntityID selected = ctx.state.selectedEntity;
    if (!selected.IsValid() || !ctx.world.IsAlive(selected)) return;
    const auto* placement = std::as_const(ctx.world).Get<FootPlacementComponent>(selected);
    if (!placement) return;

    engine::addons::debug_draw::DebugDrawRenderer& dd = *ctx.debugDraw;
    const math::Vec4 rayColor{0.35f, 0.9f, 1.f, 1.f};
    const math::Vec4 hitColor{1.f, 0.85f, 0.3f, 1.f};
    const math::Vec4 footColor{0.45f, 1.f, 0.45f, 1.f};
    const float size = 0.04f;
    const auto cross = [&](const math::Vec3& at, const math::Vec4& color) {
        dd.Line(at - math::Vec3{size, 0.f, 0.f}, at + math::Vec3{size, 0.f, 0.f}, color);
        dd.Line(at - math::Vec3{0.f, size, 0.f}, at + math::Vec3{0.f, size, 0.f}, color);
        dd.Line(at - math::Vec3{0.f, 0.f, size}, at + math::Vec3{0.f, 0.f, size}, color);
    };
    // Outside Play: the bone object of a foot below the figure, as it stands.
    const auto boneObject = [&](const std::string& name, math::Vec3& out) {
        bool found = false;
        ctx.world.View<NameComponent, WorldTransformComponent>(
            [&](EntityID id, const NameComponent& label, const WorldTransformComponent& world) {
                if (found || label.name != name)
                    return;
                for (EntityID current = id; current.IsValid() && ctx.world.IsAlive(current);)
                {
                    if (current == selected)
                    {
                        out = world.position;
                        found = true;
                        return;
                    }
                    const auto* parent = std::as_const(ctx.world).Get<ParentComponent>(current);
                    current = parent ? parent->parent : NULL_ENTITY;
                }
            });
        return found;
    };
    for (const FootPlacementComponent::Foot& foot : placement->feet)
    {
        if (foot.traced)
        {
            dd.Line(foot.rayStart, foot.rayEnd, rayColor);
            if (foot.hit)
                cross(foot.hitPoint, hitColor);
            dd.Line(foot.animatedWorld, foot.footWorld, footColor);
            cross(foot.footWorld, footColor);
            continue;
        }
        math::Vec3 at;
        if (foot.bone.empty() || !boneObject(foot.bone, at))
            continue;
        dd.Line(at + math::Vec3{0.f, placement->traceUp, 0.f}, at - math::Vec3{0.f, placement->traceDown, 0.f}, rayColor);
        cross(at, footColor);
    }
}

// Two-bone IK of the selected object: the chain root - mid - object, the line
// to the target and the line from the mid joint to the pole.
void DrawTwoBoneIkLines(EditorFrameContext& ctx)
{
    if (!ctx.debugDraw) return;
    const EntityID selected = ctx.state.selectedEntity;
    if (!selected.IsValid() || !ctx.world.IsAlive(selected)) return;
    const auto* ik = std::as_const(ctx.world).Get<TwoBoneIkComponent>(selected);
    const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);
    if (!ik || !wtc) return;

    // While playing what the solver left, else the bone objects as they stand.
    math::Vec3 tip = wtc->position, mid = wtc->position, root = wtc->position;
    bool hasChain = ik->solved;
    if (ik->solved)
    {
        tip = ik->tipWorld;
        mid = ik->midWorld;
        root = ik->rootWorld;
    }
    else if (const auto chain = engine::addons::animation::ListAimChainBones(ctx.world, ctx.registry, selected); chain.size() >= 3)
    {
        const std::string midName = ik->midBone.empty() ? chain[1] : ik->midBone;
        const auto midIt = std::find(chain.begin() + 1, chain.end(), midName);
        std::string rootName = ik->rootBone;
        if (rootName.empty() && midIt != chain.end() && midIt + 1 != chain.end())
            rootName = *(midIt + 1);
        const auto objectAbove = [&](const std::string& name, math::Vec3& out) {
            const auto* parent = std::as_const(ctx.world).Get<ParentComponent>(selected);
            EntityID current = parent ? parent->parent : NULL_ENTITY;
            for (uint32_t depth = 0u; current.IsValid() && ctx.world.IsAlive(current) && depth < 1024u; ++depth)
            {
                const auto* label = std::as_const(ctx.world).Get<NameComponent>(current);
                const auto* world = std::as_const(ctx.world).Get<WorldTransformComponent>(current);
                if (label && world && label->name == name)
                {
                    out = world->position;
                    return true;
                }
                const auto* next = std::as_const(ctx.world).Get<ParentComponent>(current);
                current = next ? next->parent : NULL_ENTITY;
            }
            return false;
        };
        hasChain = !rootName.empty() && objectAbove(midName, mid) && objectAbove(rootName, root);
    }

    engine::addons::debug_draw::DebugDrawRenderer& dd = *ctx.debugDraw;
    const math::Vec4 chainColor{0.35f, 0.9f, 1.f, 1.f};
    const math::Vec4 targetColor{1.f, 0.85f, 0.3f, 1.f};
    const math::Vec4 poleColor{1.f, 0.55f, 0.25f, 0.9f};
    const float size = hasChain ? std::clamp(((mid - root).Length() + (tip - mid).Length()) * 0.06f, 0.01f, 0.1f) : 0.05f;
    const auto cross = [&](const math::Vec3& at, const math::Vec4& color) {
        dd.Line(at - math::Vec3{size, 0.f, 0.f}, at + math::Vec3{size, 0.f, 0.f}, color);
        dd.Line(at - math::Vec3{0.f, size, 0.f}, at + math::Vec3{0.f, size, 0.f}, color);
        dd.Line(at - math::Vec3{0.f, 0.f, size}, at + math::Vec3{0.f, 0.f, size}, color);
    };
    if (hasChain)
    {
        dd.Line(root, mid, chainColor);
        dd.Line(mid, tip, chainColor);
    }

    bool hasTarget = ik->solved;
    math::Vec3 target = ik->targetWorld;
    if (!hasTarget && ctx.world.IsAlive(ik->targetEntity))
        if (const auto* targetWorld = std::as_const(ctx.world).Get<WorldTransformComponent>(ik->targetEntity))
        {
            target = targetWorld->position;
            hasTarget = true;
        }
    if (hasTarget)
    {
        dd.Line(tip, target, targetColor);
        cross(target, targetColor);
    }
    if (ctx.world.IsAlive(ik->poleEntity))
        if (const auto* poleWorld = std::as_const(ctx.world).Get<WorldTransformComponent>(ik->poleEntity))
        {
            dd.Line(hasChain ? mid : tip, poleWorld->position, poleColor);
            cross(poleWorld->position, poleColor);
        }
}

void DrawPhysicsColliderLines(EditorFrameContext& ctx)
{
    if (!ctx.debugDraw) return;
    const EntityID selected = ctx.state.selectedEntity;
    if (!selected.IsValid() || !ctx.world.IsAlive(selected)) return;

    // Hat die Selektion selbst eine ausgeblendete Kollisionsform, schaltet das die
    // Anzeige des ganzen Koerpers (inkl. Kollisions-Kinder) ab.
    const auto hidden = [&](bool hasShape, bool visible) { return hasShape && !visible; };
    const auto* obb      = std::as_const(ctx.world).Get<OBBComponent>(selected);
    const auto* collider = std::as_const(ctx.world).Get<ColliderComponent>(selected);
    const auto* cc       = std::as_const(ctx.world).Get<CharacterControllerComponent>(selected);
    if (hidden(obb != nullptr && !obb->isTrigger, obb && obb->showInEditor) ||
        hidden(collider != nullptr, collider && collider->showInEditor) ||
        hidden(cc != nullptr, cc && cc->showInEditor))
        return;

    EntityID root = FindRigidBodyAncestor(ctx.world, selected);
    if (!root.IsValid())
        root = selected;
    DrawColliderSubtree(ctx, root, selected);
}

} // namespace detail

// Scene view helpers of the extensions (EditorExtension.hpp).
bool EditorWorldToScreen(const EditorFrameContext& ctx, const math::Vec3& world, math::Vec2& screen)
{
    using namespace detail;
    ImVec2 out;
    if (!WorldToScreenPx(world, BuildEditorViewProjection(ctx), GetSceneScreenRect(ctx), out))
        return false;
    screen = {out.x, out.y};
    return true;
}

bool EditorScreenRay(const EditorFrameContext& ctx, const math::Vec2& screen, math::Vec3& origin, math::Vec3& direction)
{
    using namespace detail;
    const SceneScreenRect view = GetSceneScreenRect(ctx);
    if (view.size.x <= 1.f || view.size.y <= 1.f)
        return false;
    // The same ray as the viewport click (PickViewportEntityAt).
    const float ndcX = ((screen.x - view.min.x) / view.size.x) * 2.f - 1.f;
    const float ndcY = 1.f - ((screen.y - view.min.y) / view.size.y) * 2.f;
    const EditorCameraState& cam = ctx.state.editorCamera;
    const float aspect = EditorProjectionAspect(ctx);
    const float tanHalfFov = std::tan((cam.fovDeg * math::DEG_TO_RAD) * 0.5f);
    const math::Quat rot = math::Quat::FromEulerDeg(cam.pitchDeg, cam.yawDeg, 0.f);
    origin = cam.position;
    direction = rot.Rotate({ndcX * aspect * tanHalfFov, ndcY * tanHalfFov, -1.f}).Normalized();
    return true;
}

bool EditorMouseInSceneView(const EditorFrameContext& ctx)
{
    using namespace detail;
    if (SceneMouseBlocked(ctx))
        return false;
    const SceneScreenRect view = GetSceneScreenRect(ctx);
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    return mouse.x >= view.min.x && mouse.y >= view.min.y && mouse.x < view.min.x + view.size.x &&
           mouse.y < view.min.y + view.size.y;
}

namespace detail {

void FinishViewportDragEdits(EditorFrameContext& ctx)
{
    auto& state = ctx.state;
    const auto finish = [&](int& drag, const char* key) {
        if (drag >= 0)
        {
            CommitPendingComponentEdit(ctx, key);
            drag = -1;
        }
    };
    finish(state.gizmoDragAxis, "gizmo.translate");
    finish(state.rotGizmoDragAxis, "gizmo.rotate");
    finish(state.sclGizmoDragAxis, "gizmo.scale");
    finish(state.obbDragFaceIdx, "viewport.obb");
}

// ── Phase 2: ImGui-Input-Handling ────────────────────────────────────────────
// Wird aus DrawEditorPanels aufgerufen (nach ImGui::NewFrame, vor SelectEntityUnderMouse).
// Schreibt obbHoveredFace / obbDragFaceIdx in EditorState.
void UpdateOBBHandles(EditorFrameContext& ctx)
{
    EditorState& st = ctx.state;

    // Aktiver Gizmo-Drag (Position oder Rotation) oder Snap-Lock → OBB-Handles sperren
    if (st.gizmoDragAxis >= 0 || st.rotGizmoDragAxis >= 0 || st.sclGizmoDragAxis >= 0 || st.snapMoveLocked)
    {
        st.obbHoveredFace = -1;
        return;
    }

    const EntityID selected = st.selectedEntity;
    if (!selected.IsValid()) { st.obbHoveredFace = -1; return; }
    EditableBox box;
    if (!FindEditableBox(ctx, selected, box))
    {
        if (st.obbDragFaceIdx >= 0)
            FinishViewportDragEdits(ctx);
        st.obbHoveredFace = -1;
        return;
    }
    const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);

    ImGuiIO& io = ImGui::GetIO();
    if (SceneMouseBlocked(ctx)) { st.obbHoveredFace = -1; return; }
    if (st.obbDragFaceIdx < 0 && ForeignEditorIconUnderMouse(ctx)) { st.obbHoveredFace = -1; return; }

    const auto faces = ComputeBoxFaces(box);

    // ── Hover-Erkennung (nur wenn kein Drag läuft) ──
    st.obbHoveredFace = -1;
    if (st.obbDragFaceIdx < 0)
    {
        // Klickbereich = sichtbares Quadrat (+4 px Toleranz). Vorderseiten gewinnen
        // vor Rueckseiten, sonst der naechste Griff.
        const auto views = ComputeOBBHandleViews(ctx, faces, wtc->position);
        const float pickHalf = kOBBHandleRadiusPx + 4.f;
        bool  bestFront = false;
        float bestSq = 0.f;
        for (int i = 0; i < 6; ++i)
        {
            if (!views[i].pickable)
                continue;
            const float dx = io.MousePos.x - views[i].screen.x;
            const float dy = io.MousePos.y - views[i].screen.y;
            if (std::abs(dx) > pickHalf || std::abs(dy) > pickHalf)
                continue;
            const float distSq = dx * dx + dy * dy;
            const bool front = views[i].facesCamera;
            const bool better = st.obbHoveredFace < 0 ||
                                (front && !bestFront) ||
                                (front == bestFront && distSq < bestSq);
            if (better)
            {
                st.obbHoveredFace = i;
                bestFront = front;
                bestSq = distSq;
            }
        }
    }

    // ── Drag starten ──
    if (st.obbHoveredFace >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        if (box.source == EditableBoxSource::ReflectionProbe)
            BeginPendingComponentEdit<ReflectionProbeComponent>(ctx, "viewport.obb", "history.probe_size", selected);
        else if (box.source == EditableBoxSource::PostProcessVolume)
            BeginPendingComponentEdit<PostProcessVolumeComponent>(ctx, "viewport.obb", "history.ppv_box", selected);
        else if (box.source == EditableBoxSource::Collider)
            BeginPendingComponentEdit<ColliderComponent>(ctx, "viewport.obb", "history.edit_collider", selected);
        else
            BeginPendingComponentEdit<OBBComponent>(ctx, "viewport.obb", "history.edit_box", selected);
        const OBBFace& f  = faces[st.obbHoveredFace];
        st.obbDragFaceIdx     = st.obbHoveredFace;
        // Sichttiefe (nicht Abstand): passt zur Perspektive in EditorUnitsPerPixel.
        st.obbDragDepth       = math::Vec3::Dot(f.worldCenter - st.editorCamera.position,
                                                EditorCameraForward(st.editorCamera));
        st.obbDragStartMouse  = { io.MousePos.x, io.MousePos.y };
        st.obbDragStartExtent = (&box.halfExtents->x)[f.axis];
        st.obbDragStartCenter = (&box.centerOffset->x)[f.axis];
    }

    // ── Drag fortführen ──
    if (st.obbDragFaceIdx >= 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        const OBBFace& f = faces[st.obbDragFaceIdx];

        // Echte Kamera-Oeffnung statt fester 60°: die Flaeche folgt genau der Maus.
        const float unitsPerPixel = EditorUnitsPerPixel(ctx, st.obbDragDepth);

        // Face-Normale in Kamera-Raum → Bildschirm-Richtung
        const math::Mat4 view = BuildEditorViewMatrix(st.editorCamera);
        const math::Vec3 camNormal = view.TransformDirection(f.worldNormal);
        const float snx =  camNormal.x;
        const float sny = -camNormal.y; // Kamera-Y nach oben, Screen-Y nach unten
        const float len = std::sqrt(snx * snx + sny * sny);

        if (len > 1e-4f)
        {
            const float nx = snx / len;
            const float ny = sny / len;
            const float dx = io.MousePos.x - st.obbDragStartMouse.x;
            const float dy = io.MousePos.y - st.obbDragStartMouse.y;
            const float worldDelta = (nx * dx + ny * dy) * unitsPerPixel;

            float& he = (&box.halfExtents->x)[f.axis];
            float& co = (&box.centerOffset->x)[f.axis];

            const bool ctrl = ImGui::IsKeyDown(ImGuiKey_LeftCtrl) ||
                              ImGui::IsKeyDown(ImGuiKey_RightCtrl);
            if (ctrl)
            {
                // Symmetrisch: beide Flächen wachsen, Zentrum bleibt
                he = std::max(box.minHalfExtent, st.obbDragStartExtent + worldDelta);
                co = st.obbDragStartCenter;
            }
            else
            {
                // Einseitig: nur die gezogene Fläche bewegt sich
                he = std::max(box.minHalfExtent, st.obbDragStartExtent + worldDelta * 0.5f);
                co = st.obbDragStartCenter + f.sign * worldDelta * 0.5f;
            }
        }
    }
}

void DrawLightGizmos(EditorFrameContext& ctx)
{
    if (!ctx.debugDraw)
        return;
    const EntityID selected = ctx.state.selectedEntity;
    if (!selected.IsValid())
        return;
    const auto* light = std::as_const(ctx.world).Get<LightComponent>(selected);
    if (!light)
        return;

    using namespace engine::addons::debug_draw;
    DebugDrawRenderer& dd = *ctx.debugDraw;

    const math::Vec3 pos     = WorldPosition(ctx, selected);
    const math::Quat rot     = WorldRotation(ctx, selected);
    const math::Vec4 col     = {light->color.x, light->color.y, light->color.z, 1.f};
    const math::Vec3 forward = rot.Rotate({0.f, 0.f, -1.f});

    switch (light->type)
    {
    case LightType::Area:
    {
        const auto x = rot.Rotate({light->areaWidth * 0.5f, 0.f, 0.f});
        const auto y = rot.Rotate({0.f, light->areaHeight * 0.5f, 0.f});
        dd.Line(pos - x - y, pos + x - y, col);
        dd.Line(pos + x - y, pos + x + y, col);
        dd.Line(pos + x + y, pos - x + y, col);
        dd.Line(pos - x + y, pos - x - y, col);
        const auto end = pos + forward * std::min(light->range, 1.f);
        dd.Line(pos, end, col);
        dd.Line(end, end + rot.Rotate({0.07f, 0.f, 0.15f}), col);
        dd.Line(end, end + rot.Rotate({-0.07f, 0.f, 0.15f}), col);
        break;
    }
    case LightType::Spot:
    {
        const float outerR = light->range * std::tan(light->spotOuterDeg * math::DEG_TO_RAD);
        const float innerR = light->range * std::tan(light->spotInnerDeg * math::DEG_TO_RAD);
        const math::Vec3 tip = pos + forward * light->range;

        dd.Circle(tip, forward, outerR, 32, col);
        dd.Circle(tip, forward, innerR, 32, {col.x, col.y, col.z, 0.5f});

        math::Vec3 right, up;
        BuildBasis(forward, right, up);
        constexpr int kRays = 6;
        for (int i = 0; i < kRays; ++i)
        {
            const float a   = (static_cast<float>(i) / kRays) * math::TWO_PI;
            const math::Vec3 rim = tip + (right * std::cos(a) + up * std::sin(a)) * outerR;
            dd.Line(pos, rim, col);
        }
        break;
    }
    case LightType::Directional:
    {
        constexpr float kLen       = 2.f;
        constexpr float kHeadLen   = 0.35f;
        constexpr float kHeadWidth = 0.12f;
        constexpr float kSpacing   = 0.25f;

        const math::Vec3 end = pos + forward * kLen;
        dd.Line(pos, end, col);

        math::Vec3 right, up;
        BuildBasis(forward, right, up);

        const math::Vec3 headBase = end - forward * kHeadLen;
        dd.Line(end, headBase + right * kHeadWidth, col);
        dd.Line(end, headBase - right * kHeadWidth, col);
        dd.Line(end, headBase + up    * kHeadWidth, col);
        dd.Line(end, headBase - up    * kHeadWidth, col);

        dd.Line(pos + right * kSpacing, end + right * kSpacing, col);
        dd.Line(pos - right * kSpacing, end - right * kSpacing, col);
        dd.Line(pos + up    * kSpacing, end + up    * kSpacing, col);
        dd.Line(pos - up    * kSpacing, end - up    * kSpacing, col);
        break;
    }
    case LightType::Point:
    {
        dd.Circle(pos, {0.f, 1.f, 0.f}, light->range, 32, col);
        dd.Circle(pos, {1.f, 0.f, 0.f}, light->range, 32, col);
        dd.Circle(pos, {0.f, 0.f, 1.f}, light->range, 32, col);
        break;
    }
    }
}

void DrawScaleGizmo(EditorFrameContext& ctx)
{
    const bool handlesInput = GizmoInputInView(ctx);
    if (ctx.state.gizmoMode != GizmoMode::Scale)
    {
        SetScaleGizmoActive(ctx, false);
        if (!handlesInput)
            return;
        // Hover/Drag aus dem Scale-Modus nicht stehen lassen - sonst blockiert
        // IsEditorHandleActiveOrHovered nach einem Moduswechsel jede Selektion.
        if (ctx.state.sclGizmoDragAxis >= 0)
            CommitPendingComponentEdit(ctx, "gizmo.scale");
        ctx.state.sclGizmoHoveredAxis = -1;
        ctx.state.sclGizmoDragAxis    = -1;
        return;
    }

    EditorState& st = ctx.state;
    const bool isMulti = st.multiSelection.size() >= 2;

    math::Vec3 center;
    math::Quat basisRotation = math::Quat::Identity();
    math::Vec3 axes[3] = {{1,0,0},{0,1,0},{0,0,1}};

    if (isMulti)
    {
        center = st.multiSelectionPivot;
        // Multi-Selektion: immer World-Space-Achsen
    }
    else
    {
        const EntityID selected = st.selectedEntity;
        if (!selected.IsValid())
        {
            SetScaleGizmoActive(ctx, false);
            if (handlesInput)
                st.sclGizmoHoveredAxis = -1;
            return;
        }
        const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);
        if (!wtc)
        {
            SetScaleGizmoActive(ctx, false);
            if (handlesInput)
                st.sclGizmoHoveredAxis = -1;
            return;
        }
        center = wtc->position;
        basisRotation = wtc->rotation;
        axes[0] = wtc->rotation.Rotate({1.f, 0.f, 0.f});
        axes[1] = wtc->rotation.Rotate({0.f, 1.f, 0.f});
        axes[2] = wtc->rotation.Rotate({0.f, 0.f, 1.f});
    }

    const float camDist = (center - st.editorCamera.position).Length();
    const float sz      = std::max(0.15f, camDist * 0.10f) * (GetEditorPreferences().gizmoScale * ctx.state.gizmoScaleFactor);
    const bool meshOk   = UpdateScaleGizmo(ctx, center, basisRotation, sz);
    if (!handlesInput)
        return;

    ImGuiIO& io = ImGui::GetIO();
    if (SceneMouseBlocked(ctx)) { st.sclGizmoHoveredAxis = -1; return; }
    if (st.sclGizmoDragAxis < 0 && ForeignEditorIconUnderMouse(ctx)) { st.sclGizmoHoveredAxis = -1; return; }
    // Griff der Kollisionsbox unter der Maus hat Vorrang (liegt oft auf einer Achse).
    if (st.sclGizmoDragAxis < 0 && (st.obbHoveredFace >= 0 || st.obbDragFaceIdx >= 0 || st.extensionOwnsMouse)) { st.sclGizmoHoveredAxis = -1; return; }

    const math::Mat4 vp = BuildEditorViewProjection(ctx);

    ImVec2 screenCenter;
    if (!WorldToScreenPx(center, vp, GetSceneScreenRect(ctx), screenCenter))
    {
        st.sclGizmoHoveredAxis = -1;
        return;
    }

    if (!meshOk) { st.sclGizmoHoveredAxis = -1; return; }

    // Hover-Erkennung
    st.sclGizmoHoveredAxis = -1;
    if (st.sclGizmoDragAxis < 0)
    {
        constexpr float kPickDist       = 22.f;
        constexpr float kVisualTipScale = 1.45f;
        constexpr float kCenterRadius   = 20.f;  // Pixel-Radius für Center-Sphere
        float bestDist = kPickDist;

        // Center-Sphere zuerst prüfen (hat Vorrang)
        const float dcx = io.MousePos.x - screenCenter.x;
        const float dcy = io.MousePos.y - screenCenter.y;
        const float distCenter = std::sqrt(dcx * dcx + dcy * dcy);
        if (distCenter < kCenterRadius)
        {
            st.sclGizmoHoveredAxis = 3;
        }
        else
        {
            for (int i = 0; i < 3; ++i)
            {
                if (GizmoAxisHiddenIn2D(ctx, i, false))
                    continue;
                ImVec2 screenTip;
                if (!WorldToScreenPx(center + axes[i] * (sz * kVisualTipScale), vp, GetSceneScreenRect(ctx), screenTip))
                    continue;
                const float d = DistPointToSegment2D(io.MousePos, screenCenter, screenTip);
                if (d < bestDist) { bestDist = d; st.sclGizmoHoveredAxis = i; }
            }
        }
    }
    else
    {
        st.sclGizmoHoveredAxis = st.sclGizmoDragAxis;
    }

    // Drag starten
    if (st.sclGizmoHoveredAxis >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        // Für Einzel-Achsen: Screen-Space-Richtung einfrieren
        // Für Center (axis 3): diagonal nach rechts-oben als Drag-Richtung
        float snx = 1.f, sny = -1.f;
        if (st.sclGizmoHoveredAxis < 3)
        {
            const math::Vec3& axisDir = axes[st.sclGizmoHoveredAxis];
            ImVec2 screenTip;
            if (WorldToScreenPx(center + axisDir, vp, GetSceneScreenRect(ctx), screenTip))
            {
                const float sdx  = screenTip.x - screenCenter.x;
                const float sdy  = screenTip.y - screenCenter.y;
                const float sLen = std::sqrt(sdx * sdx + sdy * sdy);
                if (sLen > 1e-4f) { snx = sdx / sLen; sny = sdy / sLen; }
            }
        }
        else
        {
            // uniform: diagonal (rechts = größer, links = kleiner)
            const float diag = std::sqrt(2.f);
            snx = 1.f / diag;
            sny = -1.f / diag;
        }

        BeginPendingSelectionComponentEdit<TransformComponent>(ctx, "gizmo.scale", "history.scale");
        st.sclGizmoDragAxis       = st.sclGizmoHoveredAxis;
        st.sclGizmoDragStartMouse = {io.MousePos.x, io.MousePos.y};
        st.sclGizmoDragSnx        = snx;
        st.sclGizmoDragSny        = sny;

        // Start-Scales sichern
        if (isMulti)
        {
            st.multiSelectionDragStartScales.clear();
            for (EntityID e : st.multiSelection)
            {
                math::Vec3 s{1.f, 1.f, 1.f};
                if (e.IsValid() && ctx.world.IsAlive(e))
                    if (const auto* tc = std::as_const(ctx.world).Get<TransformComponent>(e))
                        s = tc->localScale;
                st.multiSelectionDragStartScales.push_back(s);
            }
            st.sclGizmoDragStartScale = {1.f, 1.f, 1.f};
        }
        else
        {
            if (const auto* tc = std::as_const(ctx.world).Get<TransformComponent>(st.selectedEntity))
                st.sclGizmoDragStartScale = tc->localScale;
        }
    }

    // Drag fortführen
    if (st.sclGizmoDragAxis >= 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        const float mouseDx    = io.MousePos.x - st.sclGizmoDragStartMouse.x;
        const float mouseDy    = io.MousePos.y - st.sclGizmoDragStartMouse.y;
        const float projPixels = st.sclGizmoDragSnx * mouseDx + st.sclGizmoDragSny * mouseDy;

        constexpr float kSensitivity = 1.f / 200.f;
        const bool  snapScale   = IsSnapActive(st.snap.scaleEnabled) && st.snap.scaleStep > 0.f;
        // Uniform: Faktor relativ rastern (Proportionen bleiben); Achse: Endwert absolut rastern.
        const float scaleFactor = (snapScale && st.sclGizmoDragAxis == 3)
            ? 1.f + SnapTo(projPixels * kSensitivity, st.snap.scaleStep)
            : 1.f + projPixels * kSensitivity;

        auto applyScale = [&](math::Vec3 s0, TransformComponent* tc)
        {
            if (!tc) return;
            const bool snapAxisValue = snapScale && st.sclGizmoDragAxis < 3;
            auto clampV = [&](float v, float f) -> float
            {
                float r = v * f;
                if (snapAxisValue)
                {
                    r = SnapTo(r, st.snap.scaleStep);
                    if (std::abs(r) < st.snap.scaleStep)          // nie auf 0 rasten
                        r = v >= 0.f ? st.snap.scaleStep : -st.snap.scaleStep;
                }
                return v >= 0.f ? std::max(0.0001f, r) : std::min(-0.0001f, r);
            };
            math::Vec3 newScale = s0;
            switch (st.sclGizmoDragAxis)
            {
                case 0: newScale.x = clampV(s0.x, scaleFactor); break;
                case 1: newScale.y = clampV(s0.y, scaleFactor); break;
                case 2: newScale.z = clampV(s0.z, scaleFactor); break;
                case 3:
                    newScale.x = clampV(s0.x, scaleFactor);
                    newScale.y = clampV(s0.y, scaleFactor);
                    newScale.z = clampV(s0.z, scaleFactor);
                    break;
                default: break;
            }
            tc->localScale = newScale;
            tc->dirty      = true;
        };

        if (isMulti)
        {
            for (size_t i = 0; i < st.multiSelection.size(); ++i)
            {
                const EntityID e = st.multiSelection[i];
                if (!e.IsValid() || !ctx.world.IsAlive(e)) continue;
                const math::Vec3 s0 = (i < st.multiSelectionDragStartScales.size())
                    ? st.multiSelectionDragStartScales[i] : math::Vec3{1.f, 1.f, 1.f};
                applyScale(s0, ctx.world.Get<TransformComponent>(e));
            }
        }
        else
        {
            applyScale(st.sclGizmoDragStartScale,
                       ctx.world.Get<TransformComponent>(st.selectedEntity));
        }
    }
}

// =============================================================================

void DrawTransformGizmo(EditorFrameContext& ctx)
{
    if (ctx.state.gizmoMode != GizmoMode::Position)
    {
        SetDpadGizmoActive(ctx, false);
        return;
    }

    math::Vec3 center;
    math::Vec3 axes[3];
    math::Quat basisRotation = math::Quat::Identity();

    const bool isMulti = ctx.state.multiSelection.size() >= 2;
    if (isMulti)
    {
        center  = ctx.state.multiSelectionPivot;
        axes[0] = {1.f, 0.f, 0.f};
        axes[1] = {0.f, 1.f, 0.f};
        axes[2] = {0.f, 0.f, 1.f};
    }
    else
    {
        const EntityID selected = ctx.state.selectedEntity;
        if (!selected.IsValid())
        {
            SetDpadGizmoActive(ctx, false);
            return;
        }
        const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);
        if (!wtc)
        {
            SetDpadGizmoActive(ctx, false);
            return;
        }
        center = wtc->position;
        if (ctx.state.transformSpace == EditorTransformSpace::Local)
        {
            basisRotation = wtc->rotation;
            axes[0] = wtc->rotation.Rotate({1.f, 0.f, 0.f});
            axes[1] = wtc->rotation.Rotate({0.f, 1.f, 0.f});
            axes[2] = wtc->rotation.Rotate({0.f, 0.f, 1.f});
        }
        else
        {
            axes[0] = {1.f, 0.f, 0.f};
            axes[1] = {0.f, 1.f, 0.f};
            axes[2] = {0.f, 0.f, 1.f};
        }
    }

    const float camDist = (center - ctx.state.editorCamera.position).Length();
    const float sz      = std::max(0.15f, camDist * 0.10f) * (GetEditorPreferences().gizmoScale * ctx.state.gizmoScaleFactor);
    if (UpdateDpadGizmo(ctx, center, basisRotation, sz))
        return;

    if (!ctx.debugDraw) return;
    using namespace engine::addons::debug_draw;
    DebugDrawRenderer& dd = *ctx.debugDraw;

    const math::Vec4 kAxisCol[3] = {
        {1.0f, 0.20f, 0.20f, 1.f},   // X – Rot
        {0.2f, 1.00f, 0.20f, 1.f},   // Y – Grün
        {0.2f, 0.50f, 1.00f, 1.f},   // Z – Blau
    };
    const math::Vec4 kHover{1.f, 1.f, 0.f, 1.f};  // Gelb beim Hover

    const float shaftLen = sz * 0.82f;
    const float headW    = sz * 0.07f;

    const bool handlesInput = GizmoInputInView(ctx);
    for (int i = 0; i < 3; ++i)
    {
        if (GizmoAxisHiddenIn2D(ctx, i, false, false))
            continue;
        const bool       hovered  = (ctx.state.gizmoHoveredAxis == i);
        const bool       dragging = (ctx.state.gizmoDragAxis    == i);
        const math::Vec4 col      = handlesInput && (hovered || dragging) ? kHover : kAxisCol[i];

        const math::Vec3 tip      = center + axes[i] * sz;
        const math::Vec3 headBase = center + axes[i] * shaftLen;

        // Schaft
        dd.Line(center, headBase, col);

        // Pfeilkopf: 4 Linien von Spitze zur Basis
        math::Vec3 t, bu;
        BuildBasis(axes[i], t, bu);
        dd.Line(tip, headBase + t  * headW, col);
        dd.Line(tip, headBase - t  * headW, col);
        dd.Line(tip, headBase + bu * headW, col);
        dd.Line(tip, headBase - bu * headW, col);
    }

    // Mittelpunkt-Marker (kleines weißes Kreuz)
    const float  cSz = sz * 0.06f;
    const math::Vec4 cCol{1.f, 1.f, 1.f, 0.7f};
    dd.Line(center - math::Vec3{cSz, 0.f, 0.f}, center + math::Vec3{cSz, 0.f, 0.f}, cCol);
    dd.Line(center - math::Vec3{0.f, cSz, 0.f}, center + math::Vec3{0.f, cSz, 0.f}, cCol);
    dd.Line(center - math::Vec3{0.f, 0.f, cSz}, center + math::Vec3{0.f, 0.f, cSz}, cCol);
}

// ── Phase 2: ImGui-Input ──────────────────────────────────────────────────────
void UpdateTransformGizmoInput(EditorFrameContext& ctx)
{
    EditorState& st = ctx.state;

    if (st.gizmoMode != GizmoMode::Position) { st.gizmoHoveredAxis = -1; return; }

    // Snap-Lock: nach G-Snap keine Bewegung bis Maus vollständig losgelassen
    if (st.snapMoveLocked)
    {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            st.snapMoveLocked = false;  // freigeben sobald Maus los
        else
        {
            st.gizmoHoveredAxis = -1;
            return;                     // noch gedrückt → alles sperren
        }
    }

    const bool isMulti = st.multiSelection.size() >= 2;

    math::Vec3 center;
    math::Vec3 axes[3];

    if (isMulti)
    {
        center  = st.multiSelectionPivot;
        axes[0] = {1.f, 0.f, 0.f};
        axes[1] = {0.f, 1.f, 0.f};
        axes[2] = {0.f, 0.f, 1.f};
    }
    else
    {
        const EntityID selected = st.selectedEntity;
        if (!selected.IsValid()) { st.gizmoHoveredAxis = -1; return; }
        const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);
        if (!wtc) { st.gizmoHoveredAxis = -1; return; }
        center = wtc->position;
        if (st.transformSpace == EditorTransformSpace::Local)
        {
            axes[0] = wtc->rotation.Rotate({1.f, 0.f, 0.f});
            axes[1] = wtc->rotation.Rotate({0.f, 1.f, 0.f});
            axes[2] = wtc->rotation.Rotate({0.f, 0.f, 1.f});
        }
        else
        {
            axes[0] = {1.f, 0.f, 0.f};
            axes[1] = {0.f, 1.f, 0.f};
            axes[2] = {0.f, 0.f, 1.f};
        }
    }

    ImGuiIO& io = ImGui::GetIO();
    if (SceneMouseBlocked(ctx)) { st.gizmoHoveredAxis = -1; return; }
    if (st.gizmoDragAxis < 0 && ForeignEditorIconUnderMouse(ctx)) { st.gizmoHoveredAxis = -1; return; }
    // Griff der Kollisionsbox unter der Maus hat Vorrang (liegt oft auf einer Achse).
    if (st.gizmoDragAxis < 0 && (st.obbHoveredFace >= 0 || st.obbDragFaceIdx >= 0 || st.extensionOwnsMouse)) { st.gizmoHoveredAxis = -1; return; }

    const float camDist = (center - st.editorCamera.position).Length();
    const float sz      = std::max(0.15f, camDist * 0.10f) * (GetEditorPreferences().gizmoScale * ctx.state.gizmoScaleFactor);

    // VP-Matrix
    const math::Mat4 vp = BuildEditorViewProjection(ctx);

    ImVec2 screenCenter;
    if (!WorldToScreenPx(center, vp, GetSceneScreenRect(ctx), screenCenter))
    {
        st.gizmoHoveredAxis = -1;
        return;
    }

    // Hover-Erkennung (nur wenn kein Drag läuft)
    st.gizmoHoveredAxis = -1;
    if (st.gizmoDragAxis < 0)
    {
        // Center-Sphere zuerst (hat Vorrang) - ausser das Symbol eines anderen
        // Objekts (Licht, Partikel, Audio) liegt darunter: das soll anklickbar
        // bleiben, z. B. ein Emitter mitten auf dem ausgewaehlten Objekt.
        // Mit Weiterschalten: liegt ein weiteres Symbol unter dem ausgewaehlten, gewinnt
        // es gegen die Gizmo-Mitte, damit ueberlappende Symbole erreichbar bleiben.
        const EntityID iconUnderMouse = PickEditorIcon(ctx, io.MousePos, /*cycleFromSelection=*/true);
        const bool foreignIcon = iconUnderMouse.IsValid() && iconUnderMouse != st.selectedEntity &&
            std::find(st.multiSelection.begin(), st.multiSelection.end(), iconUnderMouse) == st.multiSelection.end();
        constexpr float kCenterRadius = 18.f;
        const float dcx = io.MousePos.x - screenCenter.x;
        const float dcy = io.MousePos.y - screenCenter.y;
        if (!foreignIcon && std::sqrt(dcx * dcx + dcy * dcy) < kCenterRadius)
        {
            st.gizmoHoveredAxis = 3;
        }
        else
        {
            constexpr float kPickDist = 22.f;
            constexpr float kVisualTipScale = 1.45f;
            float bestDist = kPickDist;
            for (int i = 0; i < 3; ++i)
            {
                if (GizmoAxisHiddenIn2D(ctx, i, false, false))
                    continue;
                ImVec2 screenTip;
                if (!WorldToScreenPx(center + axes[i] * (sz * kVisualTipScale), vp, GetSceneScreenRect(ctx), screenTip))
                    continue;
                const float d = DistPointToSegment2D(io.MousePos, screenCenter, screenTip);
                if (d < bestDist) { bestDist = d; st.gizmoHoveredAxis = i; }
            }
        }
    }
    else
    {
        st.gizmoHoveredAxis = st.gizmoDragAxis;
    }

    // Drag starten
    if (st.gizmoHoveredAxis >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        float snx = 1.f, sny = 0.f;
        if (st.gizmoHoveredAxis < 3)
        {
            const math::Vec3& axisDir = axes[st.gizmoHoveredAxis];
            ImVec2 screenTip;
            if (WorldToScreenPx(center + axisDir, vp, GetSceneScreenRect(ctx), screenTip))
            {
                const float sdx = screenTip.x - screenCenter.x;
                const float sdy = screenTip.y - screenCenter.y;
                const float sLen = std::sqrt(sdx * sdx + sdy * sdy);
                if (sLen > 1e-4f) { snx = sdx / sLen; sny = sdy / sLen; }
            }
        }
        // Achse 3 (Screen-Plane): snx/sny werden beim Drag nicht genutzt

        BeginPendingSelectionComponentEdit<TransformComponent>(ctx, "gizmo.translate", "history.position");
        st.gizmoDragAxis       = st.gizmoHoveredAxis;
        st.gizmoDragStartPos   = center;
        st.gizmoDragStartMouse = {io.MousePos.x, io.MousePos.y};
        st.gizmoDragDepth      = camDist;
        st.gizmoDragSnx        = snx;
        st.gizmoDragSny        = sny;

        // Start-Positionen aller Entities sichern (für stabilen Multi-Selektion-Drag)
        if (isMulti)
        {
            st.multiSelectionDragStartPositions.clear();
            for (EntityID e : st.multiSelection)
            {
                math::Vec3 pos{0.f, 0.f, 0.f};
                if (e.IsValid() && ctx.world.IsAlive(e))
                    if (const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(e))
                        pos = wtc->position;
                st.multiSelectionDragStartPositions.push_back(pos);
            }
        }
    }

    // Drag fortführen
    if (st.gizmoDragAxis >= 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        const float mouseDx    = io.MousePos.x - st.gizmoDragStartMouse.x;
        const float mouseDy    = io.MousePos.y - st.gizmoDragStartMouse.y;

        const float tanHalfFov = std::tan(st.editorCamera.fovDeg * 0.5f * math::DEG_TO_RAD);
        const float unitsPerPx = 2.f * st.gizmoDragDepth * tanHalfFov /
                                 GetSceneScreenRect(ctx).size.y;

        // Achse 3: freies Bewegen in der Kamera-Ebene (Screen-Plane)
        if (st.gizmoDragAxis == 3)
        {
            const math::Mat4 viewMat = BuildEditorViewMatrix(st.editorCamera);
            const math::Vec3 camRight = { viewMat.m[0][0], viewMat.m[1][0], viewMat.m[2][0] };
            const math::Vec3 camUp    = { viewMat.m[0][1], viewMat.m[1][1], viewMat.m[2][1] };
            math::Vec3 newPos   = st.gizmoDragStartPos
                + camRight * ( mouseDx * unitsPerPx)
                + camUp    * (-mouseDy * unitsPerPx);  // Y invertiert (Screen nach unten)
            if (IsSnapActive(st.snap.moveEnabled) && st.snap.moveStep > 0.f)
            {
                newPos.x = SnapTo(newPos.x, st.snap.moveStep);
                newPos.y = SnapTo(newPos.y, st.snap.moveStep);
                newPos.z = SnapTo(newPos.z, st.snap.moveStep);
            }
            newPos = SnapToPixels2D(st, newPos);

            if (isMulti)
            {
                for (size_t i = 0; i < st.multiSelection.size(); ++i)
                {
                    const EntityID e = st.multiSelection[i];
                    if (!e.IsValid() || !ctx.world.IsAlive(e)) continue;
                    auto* tc = ctx.world.Get<TransformComponent>(e);
                    if (!tc) continue;
                    const math::Vec3 startPos = (i < st.multiSelectionDragStartPositions.size())
                        ? st.multiSelectionDragStartPositions[i] : math::Vec3{0.f, 0.f, 0.f};
                    const math::Vec3 delta = newPos - st.gizmoDragStartPos;
                    SetWorldPosition(ctx, e, *tc, startPos + delta);
                }
                st.multiSelectionPivot = newPos;
            }
            else
            {
                const EntityID selected = st.selectedEntity;
                auto* tc = ctx.world.Get<TransformComponent>(selected);
                if (tc)
                {
                    SetWorldPosition(ctx, selected, *tc, newPos);
                }
            }
            return;  // nicht in Achsen-Drag-Code fallen
        }

        const math::Vec3& axisDir = axes[st.gizmoDragAxis];
        const float projPixels = st.gizmoDragSnx * mouseDx + st.gizmoDragSny * mouseDy;
        float displacement = projPixels * unitsPerPx;
        if (IsSnapActive(st.snap.moveEnabled) && st.snap.moveStep > 0.f)
        {
            const bool worldAxis = isMulti || st.transformSpace == EditorTransformSpace::World;
            if (worldAxis)
            {
                // Weltachse: absolute Koordinate auf das Raster setzen (wie Unreal)
                const float start = (&st.gizmoDragStartPos.x)[st.gizmoDragAxis];
                displacement = SnapTo(start + displacement, st.snap.moveStep) - start;
            }
            else
            {
                // Lokale (gedrehte) Achse: in Raster-Schritten entlang der Achse
                displacement = SnapTo(displacement, st.snap.moveStep);
            }
        }

        if (isMulti)
        {
            for (size_t i = 0; i < st.multiSelection.size(); ++i)
            {
                const EntityID e = st.multiSelection[i];
                if (!e.IsValid() || !ctx.world.IsAlive(e)) continue;
                auto* tc = ctx.world.Get<TransformComponent>(e);
                if (!tc) continue;
                const math::Vec3 startPos = (i < st.multiSelectionDragStartPositions.size())
                    ? st.multiSelectionDragStartPositions[i]
                    : math::Vec3{0.f, 0.f, 0.f};
                SetWorldPosition(ctx, e, *tc, startPos + (SnapToPixels2D(st, st.gizmoDragStartPos + axisDir * displacement) - st.gizmoDragStartPos));
            }
            // Pivot mitbewegen
            st.multiSelectionPivot = SnapToPixels2D(st, st.gizmoDragStartPos + axisDir * displacement);
        }
        else
        {
            const EntityID   selected     = st.selectedEntity;
            auto*            tc           = ctx.world.Get<TransformComponent>(selected);
            const math::Vec3 newParentPos = SnapToPixels2D(st, st.gizmoDragStartPos + axisDir * displacement);
            if (tc)
            {
                SetWorldPosition(ctx, selected, *tc, newParentPos);
            }
        }
    }
}

// =============================================================================
// Rotations-Gizmo – drei farbige Ringe um alle drei Achsen
// =============================================================================

void DrawRotationGizmo(EditorFrameContext& ctx)
{
    if (ctx.state.gizmoMode != GizmoMode::Rotation)
    {
        SetRotateGizmoActive(ctx, false);
        return;
    }

    math::Vec3 center;
    math::Vec3 axes[3];
    math::Quat basisRotation = math::Quat::Identity();
    const bool isMulti = ctx.state.multiSelection.size() >= 2;

    if (isMulti)
    {
        center  = ctx.state.multiSelectionPivot;
        axes[0] = {1.f, 0.f, 0.f};
        axes[1] = {0.f, 1.f, 0.f};
        axes[2] = {0.f, 0.f, 1.f};
    }
    else
    {
        const EntityID selected = ctx.state.selectedEntity;
        if (!selected.IsValid())
        {
            SetRotateGizmoActive(ctx, false);
            return;
        }
        const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);
        if (!wtc)
        {
            SetRotateGizmoActive(ctx, false);
            return;
        }
        center = wtc->position;
        if (ctx.state.transformSpace == EditorTransformSpace::Local)
        {
            basisRotation = wtc->rotation;
            axes[0] = wtc->rotation.Rotate({1.f, 0.f, 0.f});
            axes[1] = wtc->rotation.Rotate({0.f, 1.f, 0.f});
            axes[2] = wtc->rotation.Rotate({0.f, 0.f, 1.f});
        }
        else
        {
            axes[0] = {1.f, 0.f, 0.f};
            axes[1] = {0.f, 1.f, 0.f};
            axes[2] = {0.f, 0.f, 1.f};
        }
    }

    const float camDist = (center - ctx.state.editorCamera.position).Length();
    const float radius  = std::max(0.15f, camDist * 0.10f) * (GetEditorPreferences().gizmoScale * ctx.state.gizmoScaleFactor);

    if (UpdateRotateGizmo(ctx, center, basisRotation, radius))
        return;

    if (!ctx.debugDraw) return;
    using namespace engine::addons::debug_draw;
    DebugDrawRenderer& dd = *ctx.debugDraw;

    const math::Vec4 kColors[3] = {
        {1.0f, 0.20f, 0.20f, 1.f},
        {0.2f, 1.00f, 0.20f, 1.f},
        {0.2f, 0.50f, 1.00f, 1.f},
    };
    const math::Vec4 kHover{1.f, 1.f, 0.f, 1.f};

    const bool handlesInput = GizmoInputInView(ctx);
    for (int i = 0; i < 3; ++i)
    {
        if (GizmoAxisHiddenIn2D(ctx, i, true))
            continue;
        const bool hov = handlesInput && (ctx.state.rotGizmoHoveredAxis == i || ctx.state.rotGizmoDragAxis == i);
        dd.Circle(center, axes[i], radius, 48, hov ? kHover : kColors[i]);
    }
}

void UpdateRotationGizmoInput(EditorFrameContext& ctx)
{
    EditorState& st = ctx.state;
    if (st.gizmoMode != GizmoMode::Rotation) { st.rotGizmoHoveredAxis = -1; return; }

    // Snap-Lock
    if (st.snapMoveLocked) { st.rotGizmoHoveredAxis = -1; return; }

    const bool isMulti = st.multiSelection.size() >= 2;

    math::Vec3 center;
    if (isMulti)
    {
        center = st.multiSelectionPivot;
    }
    else
    {
        const EntityID selected = st.selectedEntity;
        if (!selected.IsValid()) { st.rotGizmoHoveredAxis = -1; return; }
        const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(selected);
        const auto* tc  = std::as_const(ctx.world).Get<TransformComponent>(selected);
        if (!wtc || !tc) { st.rotGizmoHoveredAxis = -1; return; }
        center = wtc->position;
    }

    ImGuiIO& io = ImGui::GetIO();
    if (SceneMouseBlocked(ctx)) { st.rotGizmoHoveredAxis = -1; return; }
    if (st.rotGizmoDragAxis < 0 && ForeignEditorIconUnderMouse(ctx)) { st.rotGizmoHoveredAxis = -1; return; }
    // Griff der Kollisionsbox unter der Maus hat Vorrang (liegt oft auf einer Achse).
    if (st.rotGizmoDragAxis < 0 && (st.obbHoveredFace >= 0 || st.obbDragFaceIdx >= 0 || st.extensionOwnsMouse)) { st.rotGizmoHoveredAxis = -1; return; }

    // center bereits gesetzt oben
    const float      camDist = (center - st.editorCamera.position).Length();
    const float      radius  = std::max(0.15f, camDist * 0.10f) * (GetEditorPreferences().gizmoScale * ctx.state.gizmoScaleFactor);

    // Bei Single-Selection: Local-Space-Achsen aus Entity-Rotation
    math::Vec3 axes[3];
    math::Quat basisRotation = math::Quat::Identity();
    if (!isMulti && st.transformSpace == EditorTransformSpace::Local)
    {
        const auto* wtcSingle = std::as_const(ctx.world).Get<WorldTransformComponent>(st.selectedEntity);
        if (wtcSingle)
        {
            basisRotation = wtcSingle->rotation;
            axes[0] = wtcSingle->rotation.Rotate({1.f, 0.f, 0.f});
            axes[1] = wtcSingle->rotation.Rotate({0.f, 1.f, 0.f});
            axes[2] = wtcSingle->rotation.Rotate({0.f, 0.f, 1.f});
        }
        else
        {
            axes[0] = {1.f, 0.f, 0.f};
            axes[1] = {0.f, 1.f, 0.f};
            axes[2] = {0.f, 0.f, 1.f};
        }
    }
    else
    {
        axes[0] = {1.f, 0.f, 0.f};
        axes[1] = {0.f, 1.f, 0.f};
        axes[2] = {0.f, 0.f, 1.f};
    }

    const math::Mat4 vp = BuildEditorViewProjection(ctx);

    ImVec2 screenCenter;
    const bool screenCenterValid = WorldToScreenPx(center, vp, GetSceneScreenRect(ctx), screenCenter);

    // Hover: zuerst Center-Sphere prüfen, dann Ringe
    st.rotGizmoHoveredAxis = -1;
    if (st.rotGizmoDragAxis < 0)
    {
        constexpr float kCenterRadius = 18.f;
        if (screenCenterValid)
        {
            const float dcx = io.MousePos.x - screenCenter.x;
            const float dcy = io.MousePos.y - screenCenter.y;
            if (std::sqrt(dcx * dcx + dcy * dcy) < kCenterRadius)
                st.rotGizmoHoveredAxis = 3;
        }

        if (st.rotGizmoHoveredAxis < 0)  // Ringe nur prüfen wenn Sphere nicht getroffen
        {
        constexpr int   kSamples  = 18;
        constexpr float kPickDist = 18.f;
        float bestDist = kPickDist;
        math::Quat visualRotations[3];
        BuildRotateGizmoVisualRotations(basisRotation, visualRotations);

        for (int i = 0; i < 3; ++i)
        {
            if (GizmoAxisHiddenIn2D(ctx, i, true))
                continue;
            ImVec2 prev{};
            bool prevValid = false;
            for (int s = 0; s <= kSamples; ++s)
            {
                const float a = (static_cast<float>(s) / kSamples) * math::TWO_PI;
                const math::Vec3 localPoint{
                    -std::cos(a) * radius,
                    0.f,
                    std::sin(a) * radius
                };
                const math::Vec3 wp = center + visualRotations[i].Rotate(localPoint);
                ImVec2 sp;
                const bool valid = WorldToScreenPx(wp, vp, GetSceneScreenRect(ctx), sp);
                if (valid && prevValid)
                {
                    const float d = DistPointToSegment2D(io.MousePos, prev, sp);
                    if (d < bestDist) { bestDist = d; st.rotGizmoHoveredAxis = i; }
                }
                prev = sp;
                prevValid = valid;
            }
        }
        } // end if (rotGizmoHoveredAxis < 0)
        // 2D: the centre turns around z as well (the trackball would tilt sprites out of the plane).
        if (st.rotGizmoHoveredAxis == 3 && GizmoAxisHiddenIn2D(ctx, 0, true))
            st.rotGizmoHoveredAxis = 2;
    }
    else
    {
        st.rotGizmoHoveredAxis = st.rotGizmoDragAxis;
    }

    // Drag starten — Achse + Startwinkel einfrieren (oder Trackball)
    if (st.rotGizmoHoveredAxis >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        ImVec2 sc;
        if (!WorldToScreenPx(center, vp, GetSceneScreenRect(ctx), sc)) return;

        BeginPendingSelectionComponentEdit<TransformComponent>(ctx, "gizmo.rotate", "history.rotation");
        st.rotGizmoDragAxis         = st.rotGizmoHoveredAxis;
        st.rotGizmoDragStartMouse   = {io.MousePos.x, io.MousePos.y};
        st.rotGizmoDragScreenCenter = {sc.x, sc.y};

        if (st.rotGizmoHoveredAxis < 3)
        {
            // Normaler Ring-Drag: Winkel einfrieren
            st.rotGizmoDragWorldAxis  = axes[st.rotGizmoHoveredAxis];
            st.rotGizmoDragStartAngle = std::atan2(-(io.MousePos.y - sc.y), io.MousePos.x - sc.x);
        }
        else
        {
            // Trackball: Kamera-Right/Up beim Drag-Start einfrieren
            const math::Mat4 viewMat = BuildEditorViewMatrix(st.editorCamera);
            // Right = erste Zeile (X), Up = zweite Zeile (Y) der View-Matrix (transponiert = Kamera-Weltachsen)
            st.rotGizmoDragCamRight = { viewMat.m[0][0], viewMat.m[1][0], viewMat.m[2][0] };
            st.rotGizmoDragCamUp    = { viewMat.m[0][1], viewMat.m[1][1], viewMat.m[2][1] };
        }

        if (isMulti)
        {
            // Start-Quats + Positionen aller Entities sichern
            st.multiSelectionDragStartPositions.clear();
            st.multiSelectionDragStartRotations.clear();
            for (EntityID e : st.multiSelection)
            {
                math::Vec3 pos{0.f, 0.f, 0.f};
                math::Quat rot = math::Quat::Identity();
                if (e.IsValid() && ctx.world.IsAlive(e))
                    if (const auto* wtc = std::as_const(ctx.world).Get<WorldTransformComponent>(e))
                    {
                        pos = wtc->position;
                        rot = wtc->rotation;
                    }
                st.multiSelectionDragStartPositions.push_back(pos);
                st.multiSelectionDragStartRotations.push_back(rot);
            }
        }
        else
        {
            st.rotGizmoDragStartQuat = WorldRotation(ctx, st.selectedEntity);
        }
    }

    // Drag fortführen
    if (st.rotGizmoDragAxis >= 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        math::Quat deltaRot;

        if (st.rotGizmoDragAxis < 3)
        {
            // Ring-Drag: Winkel-Delta um eingefrorene Weltachse
            float currentAngle = std::atan2(
                -(io.MousePos.y - st.rotGizmoDragScreenCenter.y),
                  (io.MousePos.x - st.rotGizmoDragScreenCenter.x));
            float deltaAngle = currentAngle - st.rotGizmoDragStartAngle;
            while (deltaAngle >  math::PI)  deltaAngle -= math::TWO_PI;
            while (deltaAngle < -math::PI)  deltaAngle += math::TWO_PI;
            float deltaDeg = deltaAngle * math::RAD_TO_DEG;
            if (IsSnapActive(st.snap.rotateEnabled))
                deltaDeg = SnapTo(deltaDeg, st.snap.rotateStepDeg);
            deltaRot = math::Quat::FromAxisAngleDeg(st.rotGizmoDragWorldAxis, deltaDeg);
        }
        else
        {
            // Trackball: Maus-Delta → Rotation um senkrechte Kamera-Achse
            const float mouseDx = io.MousePos.x - st.rotGizmoDragStartMouse.x;
            const float mouseDy = io.MousePos.y - st.rotGizmoDragStartMouse.y;
            constexpr float kSensitivity = 0.4f;  // Grad pro Pixel
            // Rechts ziehen = um Kamera-Up drehen (Yaw),
            // Hoch ziehen   = um Kamera-Right drehen (Pitch, negiert weil Y nach unten)
            float angleYaw   = mouseDx * kSensitivity;
            float anglePitch = -mouseDy * kSensitivity;
            if (IsSnapActive(st.snap.rotateEnabled))
            {
                angleYaw   = SnapTo(angleYaw,   st.snap.rotateStepDeg);
                anglePitch = SnapTo(anglePitch, st.snap.rotateStepDeg);
            }
            const math::Quat yawRot   = math::Quat::FromAxisAngleDeg(st.rotGizmoDragCamUp,    angleYaw);
            const math::Quat pitchRot = math::Quat::FromAxisAngleDeg(st.rotGizmoDragCamRight, anglePitch);
            deltaRot = (yawRot * pitchRot).Normalized();
        }

        if (isMulti)
        {
            // Jede Entity: Rotation um Pivot
            // newPos  = pivot + deltaRot * (startPos - pivot)
            // newQuat = deltaRot * startQuat
            for (size_t i = 0; i < st.multiSelection.size(); ++i)
            {
                const EntityID e = st.multiSelection[i];
                if (!e.IsValid() || !ctx.world.IsAlive(e)) continue;
                auto* tc = ctx.world.Get<TransformComponent>(e);
                if (!tc) continue;

                const math::Vec3 startPos = (i < st.multiSelectionDragStartPositions.size())
                    ? st.multiSelectionDragStartPositions[i] : math::Vec3{0.f, 0.f, 0.f};
                const math::Quat startQuat = (i < st.multiSelectionDragStartRotations.size())
                    ? st.multiSelectionDragStartRotations[i] : math::Quat::Identity();

                const math::Vec3 offset    = startPos - st.multiSelectionPivot;
                const math::Vec3 newOffset = deltaRot.Rotate(offset);
                const math::Vec3 newPos    = st.multiSelectionPivot + newOffset;
                const math::Quat newQuat   = (deltaRot * startQuat).Normalized();

                const math::Mat4 desiredWorld = math::Mat4::TRS(newPos, newQuat,
                    WorldScale(ctx, e));
                SetWorldTransform(ctx, e, *tc, desiredWorld);
            }
        }
        else
        {
            auto* tc = ctx.world.Get<TransformComponent>(st.selectedEntity);
            if (tc)
            {
                const math::Quat newParentRot = (deltaRot * st.rotGizmoDragStartQuat).Normalized();
                SetWorldRotation(ctx, st.selectedEntity, *tc, newParentRot);
            }
        }
    }
}

// Bodenraster auf y = 0 um die Kamera. Gezeichnet ueber DebugDraw::LineDepthTested,
// also gegen die Szenentiefe getestet: Objekte verdecken das Raster wie in Unreal/Unity.
// Die Linien landen im HDR-Puffer vor dem Tonemapping — daher dunkle Farbwerte.
// Linienabstand = Positions-Rasterweite, bei grossem Abstand vergroebert (x10).
// Jede 10. Linie heller, Welt-X rot, Welt-Z blau, zum Rand hin ausgeblendet.
void DrawSnapGrid(EditorFrameContext& ctx)
{
    const EditorSnapSettings& snap = ctx.state.snap;
    if (!ctx.debugDraw || !snap.showGrid || ctx.currentProjectName.empty())
        return;

    if (ctx.state.viewport2D)
    {
        DrawGridLines2D(ctx, *ctx.debugDraw);
        return;
    }
    DrawGridLines(ctx, *ctx.debugDraw, ctx.state.editorCamera.position, 0.f);
}

// 2D view: raster on z = 0 over the visible area; spacing grows with the zoom
// (x10) so there are never more than about 60 lines across. Y axis green, X axis red.
void DrawGridLines2D(const EditorFrameContext& ctx, engine::addons::debug_draw::DebugDrawRenderer& dd)
{
    const EditorState& state = ctx.state;
    const math::Vec3& cam = state.editorCamera.position;
    const SceneScreenRect rect = GetSceneScreenRect(ctx);
    const float unitsPerPixel = Viewport2DUnitsPerPixel(state, rect.size.y);
    const float halfW = 0.5f * rect.size.x * unitsPerPixel;
    const float halfH = 0.5f * rect.size.y * unitsPerPixel;
    float spacing = state.snap.moveStep > 0.f ? state.snap.moveStep : 1.f;
    while (2.f * halfH / spacing > 60.f)
        spacing *= 10.f;
    const float majorSpacing = spacing * 10.f;
    const auto isMajor = [&](float v) { return std::abs(v / majorSpacing - std::round(v / majorSpacing)) < 1e-3f; };

    const math::Vec4 minorColor{0.08f, 0.08f, 0.08f, 0.45f};
    const math::Vec4 majorColor{0.16f, 0.16f, 0.16f, 0.65f};
    const math::Vec4 xAxisColor{0.45f, 0.06f, 0.06f, 0.90f};
    const math::Vec4 yAxisColor{0.08f, 0.40f, 0.08f, 0.90f};
    // Zoomed in far enough (a virtual pixel at least 8 screen pixels): the pixel grid.
    const float pixel = state.viewport2DPixelStep;
    if (pixel > 0.f && unitsPerPixel > 0.f && pixel / unitsPerPixel >= 8.f && 2.f * halfW / pixel <= 400.f)
    {
        const math::Vec4 pixelColor{0.06f, 0.06f, 0.06f, 0.30f};
        const float px0 = std::floor((cam.x - halfW) / pixel) * pixel;
        const float py0 = std::floor((cam.y - halfH) / pixel) * pixel;
        for (float x = px0; x <= cam.x + halfW + pixel; x += pixel)
            dd.LineDepthTested({x, cam.y - halfH - pixel, 0.f}, {x, cam.y + halfH + pixel, 0.f}, pixelColor);
        for (float y = py0; y <= cam.y + halfH + pixel; y += pixel)
            dd.LineDepthTested({cam.x - halfW - pixel, y, 0.f}, {cam.x + halfW + pixel, y, 0.f}, pixelColor);
    }
    const float x0 = std::floor((cam.x - halfW) / spacing) * spacing;
    const float y0 = std::floor((cam.y - halfH) / spacing) * spacing;
    for (float x = x0; x <= cam.x + halfW + spacing; x += spacing)
        dd.LineDepthTested({x, cam.y - halfH - spacing, 0.f}, {x, cam.y + halfH + spacing, 0.f},
                           std::abs(x) < spacing * 0.01f ? yAxisColor : (isMajor(x) ? majorColor : minorColor));
    for (float y = y0; y <= cam.y + halfH + spacing; y += spacing)
        dd.LineDepthTested({cam.x - halfW - spacing, y, 0.f}, {cam.x + halfW + spacing, y, 0.f},
                           std::abs(y) < spacing * 0.01f ? xAxisColor : (isMajor(y) ? majorColor : minorColor));
}

void DrawGridLines(const EditorFrameContext& ctx, engine::addons::debug_draw::DebugDrawRenderer& dd,
                   const math::Vec3& cam, float groundY)
{
    const EditorSnapSettings& snap = ctx.state.snap;
    const float extent = std::clamp(std::abs(cam.y - groundY) * 6.f + 20.f, 20.f, 2000.f);
    float spacing = snap.moveStep > 0.f ? snap.moveStep : 1.f;
    while (extent / spacing > 100.f)
        spacing *= 10.f;

    const float majorSpacing = spacing * 10.f;
    const float cx = std::floor(cam.x / spacing) * spacing;
    const float cz = std::floor(cam.z / spacing) * spacing;
    const int   halfCount = static_cast<int>(std::ceil(extent / spacing));

    const math::Vec4 minorColor{0.08f, 0.08f, 0.08f, 0.45f};
    const math::Vec4 majorColor{0.16f, 0.16f, 0.16f, 0.65f};
    const math::Vec4 xAxisColor{0.45f, 0.06f, 0.06f, 0.90f};
    const math::Vec4 zAxisColor{0.06f, 0.12f, 0.50f, 0.90f};

    auto isMajor = [&](float v) {
        return std::abs(v / majorSpacing - std::round(v / majorSpacing)) < 1e-3f;
    };

    // Gegen Z-Fighting mit Boeden auf y = 0: jeden Punkt minimal entlang des
    // Sichtstrahls zur Kamera ziehen. Die Bildschirmposition bleibt exakt gleich,
    // nur die Tiefe sinkt um einen konstanten Bruchteil des Abstands.
    constexpr float kTowardCamera = 0.002f;
    auto lift = [&](const math::Vec3& p) { return p + (cam - p) * kTowardCamera; };

    // Jede Linie in Segmente teilen, Alpha nach Abstand zur Kamera (Ausblenden zum Rand).
    constexpr int kSegments = 16;
    auto fadeLine = [&](const math::Vec3& from, const math::Vec3& to, const math::Vec4& color)
    {
        for (int s = 0; s < kSegments; ++s)
        {
            const math::Vec3 p0 = from + (to - from) * (static_cast<float>(s) / kSegments);
            const math::Vec3 p1 = from + (to - from) * (static_cast<float>(s + 1) / kSegments);
            const math::Vec3 mid = (p0 + p1) * 0.5f;
            const float dist = std::sqrt((mid.x - cam.x) * (mid.x - cam.x) + (mid.z - cam.z) * (mid.z - cam.z));
            const float fade = std::clamp(1.f - (dist - extent * 0.4f) / (extent * 0.6f), 0.f, 1.f);
            if (fade > 0.f)
                dd.LineDepthTested(lift(p0), lift(p1), {color.x, color.y, color.z, color.w * fade});
        }
    };

    for (int i = -halfCount; i <= halfCount; ++i)
    {
        // Linien parallel zu Z (konstantes x)
        const float x = cx + static_cast<float>(i) * spacing;
        fadeLine({x, groundY, cz - extent}, {x, groundY, cz + extent},
                 std::abs(x) < spacing * 0.01f ? zAxisColor : (isMajor(x) ? majorColor : minorColor));

        // Linien parallel zu X (konstantes z)
        const float z = cz + static_cast<float>(i) * spacing;
        fadeLine({cx - extent, groundY, z}, {cx + extent, groundY, z},
                 std::abs(z) < spacing * 0.01f ? xAxisColor : (isMajor(z) ? majorColor : minorColor));
    }
}


// ── Editor-Symbole im Viewport (wie Unity-Icons / Unreal-Billboards) ────────
// Komponenten ohne eigenes Modell (Licht, Partikel, Audio) bekommen ein
// anklickbares 2D-Symbol mit fester Pixelgroesse, auch hinter Waenden sichtbar.
// Pro Entity genau ein Symbol: Licht vor Partikel vor Audio-Quelle vor Listener.
// Gezeichnet vor UpdateEditorCamera (gleiche Kamera wie das 3D-Bild des Frames).

static constexpr float kEditorIconRadiusPx = 11.f;

enum class EditorIconKind : uint8_t
{
    DirectionalLight, PointLight, SpotLight, AreaLight, Particles, AudioSource, AudioListener, Camera,
};

struct EditorIcon
{
    EntityID       id;
    EditorIconKind kind = EditorIconKind::PointLight;
    ImU32          tint = 0u;
    bool           dim  = false;   // z.B. Emitter nicht aktiv, Licht ohne Intensitaet
    const char*    glyph = nullptr; // Symbol einer Erweiterung (sonst nach kind)
    ImVec2         screen{};
    float          depth = 0.f;
};

static ImU32 IconTintFromColor(const math::Vec3& c)
{
    // Lichtfarbe auf darstellbare Helligkeit normieren (Farbton bleibt, auch bei HDR-Werten).
    const float m = std::max({c.x, c.y, c.z, 1e-4f});
    const float s = 255.f / m;
    return IM_COL32(static_cast<int>(c.x * s), static_cast<int>(c.y * s), static_cast<int>(c.z * s), 255);
}

static std::vector<EditorIcon> CollectEditorIcons(EditorFrameContext& ctx)
{
    std::vector<EditorIcon> icons;
    if (!ctx.state.showEditorIcons)
        return icons;

    const ImGuiIO& io = ImGui::GetIO();
    const math::Mat4 vp = BuildEditorViewProjection(ctx);
    ctx.world.View<WorldTransformComponent>([&](EntityID id, const WorldTransformComponent& wt)
    {
        EditorIcon icon{};
        icon.id = id;
        if (const auto* light = std::as_const(ctx.world).Get<LightComponent>(id))
        {
            icon.kind = light->type == LightType::Directional ? EditorIconKind::DirectionalLight
                      : light->type == LightType::Area        ? EditorIconKind::AreaLight
                      : light->type == LightType::Spot        ? EditorIconKind::SpotLight
                                                              : EditorIconKind::PointLight;
            icon.tint = IconTintFromColor(light->color);
            icon.dim  = light->intensity <= 0.f;
        }
        else if (ctx.state.viewport2D && ctx.world.Has<CameraComponent>(id))
        {
            // In 2D the camera model would be a flat box seen from the front: a symbol instead.
            icon.kind = EditorIconKind::Camera;
            icon.tint = IM_COL32(205, 215, 230, 255);
        }
        else if (const auto* emitter = std::as_const(ctx.world).Get<ParticleEmitterComponent>(id))
        {
            icon.kind = EditorIconKind::Particles;
            icon.tint = IM_COL32(255, 180, 70, 255);
            icon.dim  = !emitter->playing;
        }
        else if (ctx.world.Has<AudioSourceComponent>(id))
        {
            icon.kind = EditorIconKind::AudioSource;
            icon.tint = IM_COL32(120, 200, 255, 255);
        }
        else if (ctx.world.Has<AudioListenerComponent>(id) && !ctx.world.Has<CameraComponent>(id))
        {
            // Listener an der Kamera: das Kamera-Gizmo zeigt den Ort bereits.
            icon.kind = EditorIconKind::AudioListener;
            icon.tint = IM_COL32(120, 200, 255, 255);
        }
        else
        {
            return;
        }

        if (!IsScenePickEntity(ctx.world, id))
            return;
        // Hidden objects lose their icon; inactive ones keep it, dimmed, so a
        // switched-off light can still be found and picked in the viewport.
        if (!IsEntityVisibleInHierarchy(ctx.world, id))
            return;
        if (!IsEntityActiveInHierarchy(ctx.world, id))
            icon.dim = true;
        if (!WorldToScreenPx(wt.position, vp, GetSceneScreenRect(ctx), icon.screen))
            return;
        icon.depth = (vp * math::Vec4{wt.position, 1.f}).w;
        icons.push_back(icon);
    });

    // Symbole der Erweiterungen (z.B. 2D-Licht); ein Symbol pro Entity.
    std::vector<EditorViewportIcon> extra;
    for (const auto& extension : EditorExtensions())
        extension->AppendViewportIcons(ctx, extra);
    for (const EditorViewportIcon& e : extra)
    {
        if (!e.id.IsValid() || !e.glyph || !IsScenePickEntity(ctx.world, e.id) ||
            !IsEntityVisibleInHierarchy(ctx.world, e.id))
            continue;
        if (std::any_of(icons.begin(), icons.end(), [&](const EditorIcon& i) { return i.id == e.id; }))
            continue;
        const auto* wt = std::as_const(ctx.world).Get<WorldTransformComponent>(e.id);
        if (!wt)
            continue;
        EditorIcon icon{};
        icon.id = e.id;
        icon.glyph = e.glyph;
        icon.tint = e.tint;
        icon.dim = e.dim || !IsEntityActiveInHierarchy(ctx.world, e.id);
        if (!WorldToScreenPx(wt->position, vp, GetSceneScreenRect(ctx), icon.screen))
            continue;
        icon.depth = (vp * math::Vec4{wt->position, 1.f}).w;
        icons.push_back(icon);
    }
    return icons;
}

EntityID PickEditorIcon(EditorFrameContext& ctx, const ImVec2& mouse, bool cycleFromSelection)
{
    // Kandidaten unter der Maus: naechster Mittelpunkt zuerst, bei Gleichstand das vordere.
    struct Candidate { EntityID id; float distSq; float depth; };
    std::vector<Candidate> candidates;
    const float r = kEditorIconRadiusPx + 2.f;
    for (const EditorIcon& icon : CollectEditorIcons(ctx))
    {
        const float dx = mouse.x - icon.screen.x;
        const float dy = mouse.y - icon.screen.y;
        const float distSq = dx * dx + dy * dy;
        if (distSq <= r * r)
            candidates.push_back({ icon.id, distSq, icon.depth });
    }
    if (candidates.empty())
        return NULL_ENTITY;
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        constexpr float kSamePixelsSq = 4.f;
        if (std::abs(a.distSq - b.distSq) > kSamePixelsSq)
            return a.distSq < b.distSq;
        return a.depth < b.depth;
    });

    // Erneuter Klick auf ueberlappende Symbole: zum naechsten darunter weiterschalten.
    if (cycleFromSelection && candidates.size() > 1)
    {
        const EntityID selected = ctx.state.selectedEntity;
        for (size_t i = 0; i < candidates.size(); ++i)
            if (candidates[i].id == selected)
                return candidates[(i + 1) % candidates.size()].id;
    }
    return candidates.front().id;
}

static void DrawIconGlyph(ImDrawList* dl, const ImVec2& c, float r, EditorIconKind kind, ImU32 col)
{
    const char* glyph = ICON_LC_LIGHTBULB;
    switch (kind)
    {
    case EditorIconKind::DirectionalLight: glyph = ICON_LC_SUN; break;
    case EditorIconKind::PointLight:       glyph = ICON_LC_LIGHTBULB; break;
    case EditorIconKind::AreaLight:        glyph = ICON_LC_SQUARE; break;
    case EditorIconKind::SpotLight:        glyph = ICON_LC_FLASHLIGHT; break;
    case EditorIconKind::Particles:        glyph = ICON_LC_SPARKLES; break;
    case EditorIconKind::AudioSource:      glyph = ICON_LC_VOLUME_2; break;
    case EditorIconKind::AudioListener:    glyph = ICON_LC_EAR; break;
    case EditorIconKind::Camera:           glyph = ICON_LC_VIDEO; break;
    }
    DrawIcon(dl, glyph, c, r * 1.3f, col);
}

namespace {
struct PendingEditorIcon
{
    EditorIcon icon;
    ImU32 ring = 0;
    ImU32 glyph = 0;
    bool selected = false;
};
// Vor der Kamerabewegung berechnet (passt zum Bild dieses Frames),
// gezeichnet im Viewport-Fenster ueber dem Szenenbild.
std::vector<PendingEditorIcon> g_pendingEditorIcons;
}

void DrawEditorIcons(EditorFrameContext& ctx)
{
    g_pendingEditorIcons.clear();
    if (ctx.renderViewWidth <= 1.f || ctx.renderViewHeight <= 1.f)
        return;
    const std::vector<EditorIcon> icons = CollectEditorIcons(ctx);
    if (icons.empty())
        return;

    const ImGuiIO& io = ImGui::GetIO();
    const EntityID hovered = SceneMouseBlocked(ctx) ? NULL_ENTITY : PickEditorIcon(ctx, io.MousePos);
    const EntityID selected = ctx.state.selectedEntity;
    const auto& multi = ctx.state.multiSelection;

    for (const EditorIcon& icon : icons)
    {
        PendingEditorIcon pending{};
        pending.icon = icon;
        pending.selected = icon.id == selected || std::find(multi.begin(), multi.end(), icon.id) != multi.end();
        pending.ring = pending.selected ? IM_COL32(255, 160, 40, 255)
                     : (icon.id == hovered ? IM_COL32(235, 235, 235, 255) : IM_COL32(170, 170, 170, 200));
        pending.glyph = icon.dim ? IM_COL32(150, 150, 150, 230) : icon.tint;
        g_pendingEditorIcons.push_back(pending);
    }
}

void RenderPendingEditorIcons(EditorFrameContext& ctx, ImDrawList* dl)
{
    if (!dl || g_pendingEditorIcons.empty())
        return;
    dl->PushClipRect(ImVec2(ctx.renderViewX, ctx.renderViewY),
                     ImVec2(ctx.renderViewX + ctx.renderViewWidth, ctx.renderViewY + ctx.renderViewHeight),
                     true);
    const float r = kEditorIconRadiusPx;
    for (const PendingEditorIcon& pending : g_pendingEditorIcons)
    {
        dl->AddCircleFilled(pending.icon.screen, r, IM_COL32(25, 25, 28, 180), 20);
        dl->AddCircle(pending.icon.screen, r, pending.ring, 20, pending.selected ? 2.f : 1.2f);
        if (pending.icon.glyph)
            DrawIcon(dl, pending.icon.glyph, pending.icon.screen, r * 1.3f, pending.glyph);
        else
            DrawIconGlyph(dl, pending.icon.screen, r, pending.icon.kind, pending.glyph);
    }
    dl->PopClipRect();
}

// Ausgewaehlter Emitter: Spawn-Form und Startrichtung.
void DrawParticleEmitterGizmo(EditorFrameContext& ctx)
{
    if (!ctx.debugDraw)
        return;
    const EntityID selected = ctx.state.selectedEntity;
    if (!selected.IsValid())
        return;
    const auto* emitter = std::as_const(ctx.world).Get<ParticleEmitterComponent>(selected);
    if (!emitter)
        return;

    engine::addons::debug_draw::DebugDrawRenderer& dd = *ctx.debugDraw;
    const math::Quat rot = WorldRotation(ctx, selected);
    const math::Vec3 origin = WorldPosition(ctx, selected);
    const math::Vec3 pos = origin + rot.Rotate(emitter->spawnOffset);
    const math::Vec4 col{1.f, 0.63f, 0.16f, 1.f};

    switch (emitter->spawnShape)
    {
    case ParticleSpawnShape::Sphere:
        if (emitter->emitterRadius > 0.f)
        {
            dd.Circle(pos, {0.f, 1.f, 0.f}, emitter->emitterRadius, 32, col);
            dd.Circle(pos, {1.f, 0.f, 0.f}, emitter->emitterRadius, 32, col);
            dd.Circle(pos, {0.f, 0.f, 1.f}, emitter->emitterRadius, 32, col);
        }
        break;
    case ParticleSpawnShape::Box:
    {
        OBBComponent box;
        box.halfExtents = emitter->boxSize * 0.5f;
        dd.Box(ComputeOBBCorners(math::Mat4::TRS(pos, rot, math::Vec3::One()), box), col);
        break;
    }
    case ParticleSpawnShape::Torus:
    {
        const float radius = std::max(emitter->torusRadius, 0.f);
        const float tube = std::clamp(emitter->torusTubeRadius, 0.f, radius);
        const math::Vec3 up = rot.Rotate(math::Vec3::Up());
        dd.Circle(pos, up, radius + tube, 32, col);
        if (tube > 0.f)
        {
            dd.Circle(pos, up, radius - tube, 32, col);
            dd.Circle(pos + up * tube, up, radius, 32, col);
            dd.Circle(pos - up * tube, up, radius, 32, col);
            for (const auto& axis : {math::Vec3::Right(), math::Vec3::Forward()})
            {
                const math::Vec3 radial = rot.Rotate(axis);
                const math::Vec3 normal = math::Vec3::Cross(up, radial);
                dd.Circle(pos + radial * radius, normal, tube, 16, col);
                dd.Circle(pos - radial * radius, normal, tube, 16, col);
            }
        }
        break;
    }
    case ParticleSpawnShape::Plane:
    {
        const math::Vec3 x = rot.Rotate({emitter->planeWidth * 0.5f, 0.f, 0.f});
        const math::Vec3 z = rot.Rotate({0.f, 0.f, emitter->planeDepth * 0.5f});
        dd.Line(pos - x - z, pos + x - z, col);
        dd.Line(pos + x - z, pos + x + z, col);
        dd.Line(pos + x + z, pos - x + z, col);
        dd.Line(pos - x + z, pos - x - z, col);
        break;
    }
    }

    if (emitter->collideWithFloor)
    {
        // Bodenebene als Gitter um den Emitter (1 m Raster, 4 x 4 m).
        const float floorY = emitter->floorRelative ? origin.y + emitter->floorHeight : emitter->floorHeight;
        constexpr float kHalf = 2.f;
        const math::Vec4 floorCol{1.f, 0.63f, 0.16f, 0.6f};
        for (int i = -2; i <= 2; ++i)
        {
            const float o = static_cast<float>(i);
            dd.LineDepthTested({pos.x + o, floorY, pos.z - kHalf}, {pos.x + o, floorY, pos.z + kHalf}, floorCol);
            dd.LineDepthTested({pos.x - kHalf, floorY, pos.z + o}, {pos.x + kHalf, floorY, pos.z + o}, floorCol);
        }
    }

    const math::Vec3 dir = rot.Rotate(emitter->initialVelocity);
    if (dir.LengthSq() > 1e-6f)
    {
        const math::Vec3 forward = dir.Normalized();
        const math::Vec3 end = pos + forward * 1.f;
        dd.Line(pos, end, col);
        math::Vec3 right, up;
        BuildBasis(forward, right, up);
        const math::Vec3 headBase = end - forward * 0.18f;
        dd.Line(end, headBase + right * 0.07f, col);
        dd.Line(end, headBase - right * 0.07f, col);
        dd.Line(end, headBase + up * 0.07f, col);
        dd.Line(end, headBase - up * 0.07f, col);
    }
}

} // namespace detail

} // namespace engine::renderer::addons::editor

#endif // KROM_EDITOR_HAS_IMGUI
