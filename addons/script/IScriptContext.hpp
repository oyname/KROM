#pragma once
#include "addons/script/IAnimationService.hpp"
#include "addons/script/IAudioService.hpp"
#include "addons/script/IParticleService.hpp"
#include "addons/script/IMaterialService.hpp"
#include "addons/script/IPhysicsService.hpp"
#include "addons/script/IRenderSettingsService.hpp"
#include "addons/script/ISprite2DService.hpp"
#include "addons/script/ITextService.hpp"
#include "addons/script/IUiService.hpp"
#include "addons/postprocess/PostProcessVolumeComponent.hpp"
#include "collision/SceneQueries.hpp"
#include "core/Math.hpp"
#include "core/Types.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "platform/IInput.hpp"
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace engine::jobs { class JobSystem; }

namespace engine::script {

// Bezugsraum fuer Translate().
enum class Space : uint8_t { Local, World };

// Vorgemerkter Szenenwechsel; die Runtime fuehrt ihn nach dem Script-Update aus.
struct SceneLoadRequest
{
    std::string path;          // leer → index verwenden
    int         index = 0;     // 1-basiert (Projekt-Szenenreihenfolge)
    bool        additive = false;
};

// Nachricht zwischen Scripts (SendEvent/BroadcastEvent → ComponentScript::OnEvent).
// Neben dem Namen traegt sie optional eine Zahl, einen Vektor und einen Text.
struct ScriptEvent
{
    std::string name;
    EntityID    sender = NULL_ENTITY;
    EntityID    target = NULL_ENTITY;   // NULL_ENTITY = an alle Scripts (Broadcast)
    float       value  = 0.f;
    math::Vec3  vector{ 0.f, 0.f, 0.f };
    std::string text;
};

// Zeitstand der Runtime, pro Frame vor den Scripts aktualisiert (ScriptServices::clock).
// "Skaliert" heisst: mit timeScale multipliziert (0 = Pause, 0.5 = Zeitlupe).
struct ScriptClock
{
    float    deltaTime         = 0.f;          // skaliertes Frame-Delta
    float    unscaledDeltaTime = 0.f;          // echtes Frame-Delta
    float    fixedDeltaTime    = 1.f / 60.f;   // Dauer eines festen Schritts (OnFixedUpdate)
    double   time              = 0.0;          // skalierte Zeit seit Start
    double   unscaledTime      = 0.0;          // echte Zeit seit Start
    uint64_t frameCount        = 0u;
    // Gesetzt per SetTimeScale(); wirkt ab dem naechsten Frame.
    float    timeScale         = 1.f;
    // Physik-Posen zwischen den letzten zwei festen Schritten interpolieren.
    bool     physicsInterpolation = true;
};

// Kontext, den jedes Script in OnStart/OnUpdate/OnFixedUpdate/OnDestroy bekommt.
//
// Alle Entity-Parameter sind optional: NULL_ENTITY (Default) meint die eigene Entity.
// Transform-Helfer arbeiten auf TransformComponent (lokaler Raum) und markieren
// die Komponente selbst als dirty — Scripts muessen das nicht mehr von Hand tun.
//
// In OnDestroy (und in Tests ohne Runtime) koennen World und Input fehlen;
// die Helfer liefern dann neutrale Werte (nullptr, false, Null-Vektor).
class IScriptContext
{
public:
    virtual ~IScriptContext() = default;

    // ── Frame ────────────────────────────────────────────────────────────────
    // In OnFixedUpdate die feste Schrittdauer, sonst das skalierte Frame-Delta.
    [[nodiscard]] virtual float    DeltaTime() const noexcept = 0;
    [[nodiscard]] virtual EntityID GetEntity() const noexcept = 0;
    // true waehrend OnFixedUpdate.
    [[nodiscard]] virtual bool     IsFixedStep() const noexcept { return false; }

    // ── Zeit ─────────────────────────────────────────────────────────────────
    // Ohne Runtime-Uhr (Tests, OnDestroy) neutral: Zeit 0, Skala 1.
    [[nodiscard]] virtual ScriptClock* GetClock() const noexcept { return nullptr; }

    [[nodiscard]] float UnscaledDeltaTime() const noexcept
    {
        const ScriptClock* clock = GetClock();
        return clock ? clock->unscaledDeltaTime : DeltaTime();
    }
    [[nodiscard]] float FixedDeltaTime() const noexcept
    {
        const ScriptClock* clock = GetClock();
        return clock ? clock->fixedDeltaTime : 1.f / 60.f;
    }
    // Sekunden seit Start (auch in OnFixedUpdate die Zeit des aktuellen Frames).
    [[nodiscard]] float Time() const noexcept
    {
        const ScriptClock* clock = GetClock();
        return clock ? static_cast<float>(clock->time) : 0.f;
    }
    [[nodiscard]] float UnscaledTime() const noexcept
    {
        const ScriptClock* clock = GetClock();
        return clock ? static_cast<float>(clock->unscaledTime) : 0.f;
    }
    [[nodiscard]] uint64_t FrameCount() const noexcept
    {
        const ScriptClock* clock = GetClock();
        return clock ? clock->frameCount : 0u;
    }
    [[nodiscard]] float GetTimeScale() const noexcept
    {
        const ScriptClock* clock = GetClock();
        return clock ? clock->timeScale : 1.f;
    }
    // 0 = Pause (OnUpdate laeuft weiter mit DeltaTime 0, Physik und OnFixedUpdate
    // stehen), 1 = normal. Begrenzt auf [0, 100]; wirkt ab dem naechsten Frame.
    void SetTimeScale(float scale) noexcept;

    // Glaettet die Darstellung von Physik-Objekten bei mehr Frames als
    // Physikschritten (Standard: an). Ohne Runtime-Uhr wirkungslos.
    [[nodiscard]] bool GetPhysicsInterpolation() const noexcept
    {
        const ScriptClock* clock = GetClock();
        return clock ? clock->physicsInterpolation : true;
    }
    void SetPhysicsInterpolation(bool enabled) noexcept
    {
        if (ScriptClock* clock = GetClock())
            clock->physicsInterpolation = enabled;
    }

    // ── Dienste ──────────────────────────────────────────────────────────────
    [[nodiscard]] virtual ecs::World*             GetWorld() noexcept { return nullptr; }
    [[nodiscard]] virtual const platform::IInput* GetInput() const noexcept { return nullptr; }

    [[nodiscard]] virtual EntityID InstantiatePrefab(
        std::string_view prefabAssetPath,
        const math::Vec3& position = {0.f, 0.f, 0.f},
        const math::Quat& rotation = math::Quat::Identity(),
        const math::Vec3& scale = {1.f, 1.f, 1.f}) = 0;

    // Zerstoert die Entity (inkl. Kinder) am Ende des Script-Updates dieses Frames.
    // Sicher aufrufbar waehrend OnUpdate, auch fuer die eigene Entity.
    virtual void Destroy(EntityID entity = NULL_ENTITY) { (void)entity; }

    // Kollisionssicht des aktuellen Frames (Stand: Ende des letzten Frames).
    [[nodiscard]] virtual const collision::SceneQueries* GetSceneQueries() const noexcept { return nullptr; }

    // Merkt einen Szenenwechsel vor; der letzte Aufruf im Frame gewinnt.
    virtual void RequestSceneLoad(const SceneLoadRequest& request) { (void)request; }

    // Physik (null, wenn die Runtime ohne Physik laeuft).
    [[nodiscard]] virtual IPhysicsService* GetPhysics() noexcept { return nullptr; }

    // Audio (null, wenn die Runtime ohne Audio laeuft).
    [[nodiscard]] virtual IAudioService* GetAudio() noexcept { return nullptr; }

    // Bildschirmtext (null, wenn die Runtime ohne Text laeuft).
    [[nodiscard]] virtual ITextService* GetText() noexcept { return nullptr; }

    // Partikel (null, wenn die Runtime ohne Partikel laeuft).
    [[nodiscard]] virtual IParticleService* GetParticles() noexcept { return nullptr; }

    // Materialwerte pro Objekt (null, wenn die Runtime sie nicht anbietet).
    [[nodiscard]] virtual IMaterialService* GetMaterials() noexcept { return nullptr; }

    // Sets a material graph Parameter node for one entity. Returns false if the name is absent.
    // Connect the Parameter node "Tiling" to a texture's Scale input, then call:
    // ctx.SetMaterialParameter("Tiling", math::Vec2{4.f, 2.f}, e);
    bool SetMaterialParameter(std::string_view name, float value, EntityID entity = NULL_ENTITY);
    bool SetMaterialParameter(std::string_view name, const math::Vec2& value, EntityID entity = NULL_ENTITY);
    bool SetMaterialParameter(std::string_view name, const math::Vec3& value, EntityID entity = NULL_ENTITY);
    // Sets this entity's material UV transform for direct textures. Graph links take
    // precedence on their inputs. Returns false if the material has no UV transform.
    bool SetMaterialUV(EntityID entity, const math::Vec2& scale, const math::Vec2& offset);

    // Reiht ein Event zur Zustellung ein (siehe SendEvent/BroadcastEvent).
    virtual bool PostEvent(ScriptEvent event) { (void)event; return false; }

    // ── Events zwischen Scripts ──────────────────────────────────────────────
    // Zustellung im selben Frame nach allen OnUpdate-Aufrufen an OnEvent der
    // Scripts der Ziel-Entity bzw. aller Scripts (Broadcast). Events, die
    // waehrend der Zustellung entstehen, kommen im naechsten Frame an.
    bool SendEvent(EntityID target, std::string_view name, float value = 0.f,
                   const math::Vec3& vector = {0.f, 0.f, 0.f}, std::string_view text = {})
    {
        if (!target.IsValid())
            return false;
        return PostEvent({std::string(name), GetEntity(), target, value, vector, std::string(text)});
    }
    bool BroadcastEvent(std::string_view name, float value = 0.f,
                        const math::Vec3& vector = {0.f, 0.f, 0.f}, std::string_view text = {})
    {
        return PostEvent({std::string(name), GetEntity(), NULL_ENTITY, value, vector, std::string(text)});
    }

    // ── Szenen ───────────────────────────────────────────────────────────────
    // Wechselt nach dem Script-Update dieses Frames die Szene (Pfad relativ zum
    // Asset-Root oder 1-basierter Index aus der Projekt-Szenenreihenfolge).
    void LoadScene(std::string_view path) { RequestSceneLoad({std::string(path), 0, false}); }
    void LoadScene(int index)             { RequestSceneLoad({{}, index, false}); }
    void LoadSceneAdditive(std::string_view path) { RequestSceneLoad({std::string(path), 0, true}); }

    // Ends the game after this frame; in the editor it stops Play.
    void QuitGame() { RequestQuit(); }

    // ── Komponenten ──────────────────────────────────────────────────────────
    template<typename T>
    [[nodiscard]] T* Get(EntityID entity = NULL_ENTITY) noexcept
    {
        ecs::World* world = GetWorld();
        const EntityID id = Resolve(entity);
        return (world && world->IsAlive(id)) ? world->Get<T>(id) : nullptr;
    }

    template<typename T>
    [[nodiscard]] bool Has(EntityID entity = NULL_ENTITY) noexcept
    {
        ecs::World* world = GetWorld();
        const EntityID id = Resolve(entity);
        return world && world->IsAlive(id) && world->Has<T>(id);
    }

    // Fuegt die Komponente hinzu oder gibt die vorhandene zurueck.
    // nullptr nur, wenn keine World verfuegbar oder die Entity tot ist.
    template<typename T, typename... Args>
    T* Add(EntityID entity, Args&&... args)
    {
        ecs::World* world = GetWorld();
        const EntityID id = Resolve(entity);
        if (!world || !world->IsAlive(id))
            return nullptr;
        if (T* existing = world->Get<T>(id))
            return existing;
        return &world->Add<T>(id, std::forward<Args>(args)...);
    }

    // ── Post-process volumes ─────────────────────────────────────────────────
    // Weight 0..1 of the PostProcessVolumeComponent of the entity (e.g. a damage
    // effect). Set returns false without a volume; Get then returns 0.
    bool SetPostProcessWeight(float weight, EntityID entity = NULL_ENTITY) noexcept
    {
        PostProcessVolumeComponent* volume = Get<PostProcessVolumeComponent>(entity);
        if (!volume)
            return false;
        volume->weight = weight >= 0.f ? (weight <= 1.f ? weight : 1.f) : 0.f;   // NaN -> 0
        return true;
    }
    [[nodiscard]] float GetPostProcessWeight(EntityID entity = NULL_ENTITY) noexcept
    {
        const PostProcessVolumeComponent* volume = Get<PostProcessVolumeComponent>(entity);
        return volume ? volume->weight : 0.f;
    }

    // Erste lebende Entity mit diesem NameComponent-Namen, sonst NULL_ENTITY.
    [[nodiscard]] EntityID FindEntity(std::string_view name);
    // Kind (oder tieferer Nachfahre) mit diesem Namen unter parent, wie
    // Unitys transform.Find; NULL_ENTITY, wenn keins. Die Position eines Kindes
    // (SetPosition/GetPosition) ist relativ zu seinem Parent.
    [[nodiscard]] EntityID FindChild(std::string_view name, EntityID parent = NULL_ENTITY);

    // Oberstes Element der Hierarchie (Entity ohne Parent) — "das Objekt",
    // zu dem z.B. ein getroffenes Child-Mesh gehoert.
    [[nodiscard]] EntityID GetRoot(EntityID entity = NULL_ENTITY);

    // ── Kollisionsabfragen ───────────────────────────────────────────────────
    // Arbeiten auf den umschliessenden Boxen der Kollisionsformen (Collider bzw.
    // OBBComponent ohne Trigger) und sonst den Mesh-Bounds.
    // Ergebnis-Entities sind Hierarchie-Wurzeln (siehe GetRoot). ignoreSelf
    // blendet die eigene Hierarchie aus.
    bool Raycast(const math::Vec3& origin, const math::Vec3& direction, float maxDistance,
                 collision::RaycastHit& outHit, bool ignoreSelf = true);
    [[nodiscard]] std::vector<EntityID> OverlapSphere(const math::Vec3& center, float radius,
                                                      bool ignoreSelf = true);
    [[nodiscard]] std::vector<EntityID> OverlapBox(const math::Vec3& center, const math::Vec3& halfExtents,
                                                   bool ignoreSelf = true);

    // Wie Raycast, aber ueber die Physik gegen die exakten Kollisionsformen
    // (gedrehte Boxen, Kugeln, Kapseln, auch an Kindern, Figuren). Trifft nur
    // Objekte mit Kollision, keine reinen Meshes. outHit.entity = Koerper-Entity
    // (Rigidbody bzw. statische Kollision). ignoreSelf blendet den Koerper der
    // Hierarchie-Wurzel dieses Scripts aus. false ohne Physik.
    bool PhysicsRaycast(const math::Vec3& origin, const math::Vec3& direction, float maxDistance,
                        collision::RaycastHit& outHit, bool ignoreSelf = true);

    // ── Physik ───────────────────────────────────────────────────────────────
    // Wirken auf den dynamischen Rigidbody der Entity (bzw. ihres Rigidbody-
    // Parents, wenn die Entity ein Collider-Kind ist). Impuls wirkt sofort
    // (N*s, bei 1 kg = Delta m/s). Kraft (N): in OnFixedUpdate ueber genau
    // diesen Physikschritt; ausserhalb (OnUpdate, Callbacks) als Impuls
    // Kraft * Frame-Delta, damit die Wirkung nicht von der Framerate abhaengt.
    // false / Null-Vektor ohne Physik oder ohne dynamischen Koerper.
    bool AddForce(const math::Vec3& force, EntityID entity = NULL_ENTITY);
    bool AddImpulse(const math::Vec3& impulse, EntityID entity = NULL_ENTITY);
    bool SetVelocity(const math::Vec3& velocity, EntityID entity = NULL_ENTITY);
    [[nodiscard]] math::Vec3 GetVelocity(EntityID entity = NULL_ENTITY);

    // Spielfigur (CharacterControllerComponent): horizontale Laufgeschwindigkeit
    // in Weltkoordinaten (m/s, Y ignoriert; gilt bis zum naechsten Aufruf),
    // Sprung mit Startgeschwindigkeit (nur auf dem Boden) und Bodenkontakt.
    bool SetMoveVelocity(const math::Vec3& velocity, EntityID entity = NULL_ENTITY);
    bool Jump(float speed, EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool IsGrounded(EntityID entity = NULL_ENTITY);

    // ── Audio ────────────────────────────────────────────────────────────────
    // PlayAudio/StopAudio wirken auf die AudioSourceComponent der Entity.
    // One-Shots spielen eine Datei einmal ab (Pfad relativ zum Asset-Root),
    // 2D bzw. an einer Weltposition. false ohne Audio oder bei Ladefehler.
    bool PlayAudio(EntityID entity = NULL_ENTITY);
    bool StopAudio(EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool IsAudioPlaying(EntityID entity = NULL_ENTITY);
    bool PlayOneShot(std::string_view clipPath, float volume = 1.f);
    bool PlayOneShotAt(std::string_view clipPath, const math::Vec3& position, float volume = 1.f);

    // ── Partikel ─────────────────────────────────────────────────────────────
    // Wirken auf den Partikel-Emitter (ParticleEmitterComponent) der Entity.
    // PlayParticles startet von vorn (inkl. Burst); StopParticles haelt die
    // Emission an, clear = vorhandene Partikel sofort entfernen.
    // BurstParticles erzeugt count Partikel sofort, auch ohne laufenden Emitter.
    // EmitParticlesAt: einmaliger Effekt mit den Einstellungen des Emitters
    // templateEntity an position (z. B. Funken beim Aufsammeln); die Vorlage
    // ist typischerweise ein Emitter mit "Aktiv" aus. false ohne Partikel-Dienst
    // oder ohne Emitter an der Entity.
    bool PlayParticles(EntityID entity = NULL_ENTITY);
    bool StopParticles(bool clear = false, EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool AreParticlesPlaying(EntityID entity = NULL_ENTITY);
    bool BurstParticles(uint32_t count, EntityID entity = NULL_ENTITY);
    bool EmitParticlesAt(EntityID templateEntity, const math::Vec3& position, uint32_t count);
    [[nodiscard]] uint32_t GetParticleCount(EntityID entity = NULL_ENTITY);

    bool SetEmitterTexture(EntityID emitter, const std::string& texturePath);
    bool SetEmitterAtlasGrid(EntityID emitter, uint32_t columns, uint32_t rows);
    bool SetEmitterFrames(EntityID emitter, std::span<const ParticleFrame> frames);
    uint32_t GetEmitterFrameCount(EntityID emitter);
    ParticleID SpawnParticle(EntityID emitter, const math::Vec3& position);
    bool SetParticlePosition(ParticleID particle, const math::Vec3& position);
    bool SetParticleVelocity(ParticleID particle, const math::Vec3& velocity);
    bool SetParticleMotionEnabled(ParticleID particle, bool enabled);
    bool SetParticleSize(ParticleID particle, const math::Vec2& size);
    bool SetParticleFrame(ParticleID particle, uint32_t frame);
    bool PlayParticleFrames(ParticleID particle, uint32_t firstFrame, uint32_t lastFrame, float fps, bool loop = false);
    bool PlayParticleFramesOverLifetime(ParticleID particle, uint32_t firstFrame, uint32_t lastFrame);
    bool SetParticleFrameProgress(ParticleID particle, uint32_t firstFrame, uint32_t lastFrame, float progress);
    bool SetParticleAnimationPaused(ParticleID particle, bool paused);
    std::optional<uint32_t> GetParticleFrame(ParticleID particle);
    bool IsParticleAlive(ParticleID particle);
    bool RemoveParticle(ParticleID particle);
    bool PlayParticleClip(ParticleID particle, std::string_view name);
    std::optional<ParticleClip> FindEmitterClip(EntityID emitter, std::string_view name);
    // Effekt-Prefab (z. B. "Prefabs/Explosion.prefab") an position abspielen:
    // wie InstantiatePrefab, das Objekt entfernt sich aber selbst, sobald alle
    // Emitter darin fertig sind. Liefert die Wurzel - Kinder lassen sich mit
    // FindChild holen und mit SetPosition/SetRotation relativ zum Parent setzen.
    // NULL_ENTITY, wenn das Prefab fehlt.
    EntityID SpawnEffect(std::string_view prefabPath, const math::Vec3& position,
                         const math::Quat& rotation = math::Quat::Identity());

    // ── Bildschirmtext ───────────────────────────────────────────────────────
    // Zeichnet UTF-8-Text als Overlay ueber dem fertigen Bild, nur fuer diesen
    // Frame (also jeden Frame in OnUpdate aufrufen). x/y = linke obere Ecke in
    // Pixeln, (0,0) = oben links; size = Zeilenhoehe in Pixeln; color in sRGB
    // mit Alpha. '

    // (Bewusst nicht "DrawText": das ist unter Windows ein Makro.)
    void DrawScreenText(std::string_view text, float x, float y, float size = 24.f,
                        const math::Vec4& color = math::Vec4{1.f, 1.f, 1.f, 1.f});
    // Breite der laengsten Zeile und Gesamthoehe in Pixeln (z. B. zum
    // Zentrieren); Null-Vektor ohne Text-Dienst.
    [[nodiscard]] math::Vec2 MeasureScreenText(std::string_view text, float size = 24.f);
    // Bildschirmgroesse in Pixeln; Null-Vektor ohne Text-Dienst.
    [[nodiscard]] math::Vec2 GetScreenSize();

    // ── UI layouts ───────────────────────────────────────────────────────────
    // Values of the layout (*.kui) at an object, default: this one. `element` is the
    // name of an element, or its path if the name is not unique ("Health/Bar"), e.g.
    //   ctx.SetUiText("Score", std::to_string(score));
    //   ctx.SetUiValue("Health", ctx.GetUiValue("Health") - 0.1f);
    // Changes belong to this object and the running game; the file stays as it is.
    // What was written can be read at once, also while the layout is hidden. Buttons
    // of a menu send their event to OnEvent of the scripts at this object
    // (event.name, event.text = path of the button); a text field sends its event when
    // Enter is pressed in it, and GetUiText reads what was typed. False / neutral values without
    // such an element (one warning in the log) or if it has no such value.
    bool SetUiText(std::string_view element, std::string_view text, EntityID entity = NULL_ENTITY);
    [[nodiscard]] std::string GetUiText(std::string_view element, EntityID entity = NULL_ENTITY);
    // How full a bar is, 0 to 1.
    bool SetUiValue(std::string_view element, float value, EntityID entity = NULL_ENTITY);
    [[nodiscard]] float GetUiValue(std::string_view element, EntityID entity = NULL_ENTITY);
    bool SetUiVisible(std::string_view element, bool visible, EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool GetUiVisible(std::string_view element, EntityID entity = NULL_ENTITY);
    // A disabled button or text field is drawn in its own colors and cannot be used.
    bool SetUiEnabled(std::string_view element, bool enabled, EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool GetUiEnabled(std::string_view element, EntityID entity = NULL_ENTITY);
    // Color of a text, of the growing part of a bar, otherwise of the area; sRGB with
    // alpha. The second form sets a gradient by its corners: top left, top right,
    // bottom left, bottom right.
    bool SetUiColor(std::string_view element, const math::Vec4& color, EntityID entity = NULL_ENTITY);
    bool SetUiColor(std::string_view element, const std::array<math::Vec4, 4>& corners, EntityID entity = NULL_ENTITY);
    [[nodiscard]] math::Vec4 GetUiColor(std::string_view element, EntityID entity = NULL_ENTITY);
    [[nodiscard]] std::array<math::Vec4, 4> GetUiColors(std::string_view element, EntityID entity = NULL_ENTITY);
    // 0 to 1, with everything inside the element.
    bool SetUiOpacity(std::string_view element, float opacity, EntityID entity = NULL_ENTITY);
    [[nodiscard]] float GetUiOpacity(std::string_view element, EntityID entity = NULL_ENTITY);
    // Offset and size as in the UI window (units of the reference size or percent).
    bool SetUiOffset(std::string_view element, const math::Vec2& offset, EntityID entity = NULL_ENTITY);
    [[nodiscard]] math::Vec2 GetUiOffset(std::string_view element, EntityID entity = NULL_ENTITY);
    bool SetUiSize(std::string_view element, const math::Vec2& size, EntityID entity = NULL_ENTITY);
    [[nodiscard]] math::Vec2 GetUiSize(std::string_view element, EntityID entity = NULL_ENTITY);
    // Picture of an image or a button, relative to the asset folder ("UI/Heart.png").
    bool SetUiImage(std::string_view element, std::string_view path, EntityID entity = NULL_ENTITY);
    [[nodiscard]] std::string GetUiImage(std::string_view element, EntityID entity = NULL_ENTITY);
    // Shows or hides the whole layout, e.g. a pause menu. While a menu is shown it gets
    // all input: KeyHit, MouseDelta, ActionDown etc. tell scripts nothing.
    bool ShowUi(bool show = true, EntityID entity = NULL_ENTITY);

    // ── 2D ───────────────────────────────────────────────────────────────────
    // Switches a camera to 2D (orthographic, virtualWidth x virtualHeight pixels,
    // stretch 0 pixel, 1 fit, 2 expand) and back to 3D, e.g.
    //   ctx.Set2DMode(camera, 640, 480);   ...   ctx.Set3DMode(camera, 60.f);
    // Positions of sprites are virtual pixels of the 2D main camera (y down).
    // False / neutral values in a runtime without 2D.
    bool Set2DMode(EntityID camera, uint32_t virtualWidth, uint32_t virtualHeight, int stretch = 1,
                   float pixelsPerUnit = 100.f);
    bool Set3DMode(EntityID camera, float fovYDeg = 60.f);
    [[nodiscard]] bool Is2DMode(EntityID camera);
    // Scrolling: the virtual pixel at the top left of the camera's virtual area.
    bool SetCamera2DPosition(EntityID camera, const math::Vec2& topLeft);
    // A window pixel (mouse) to virtual pixels of the 2D main camera.
    [[nodiscard]] math::Vec2 ScreenToVirtual(const math::Vec2& windowPixel);
    // Text in virtual pixels of the 2D main camera (as the sprites; size is the line
    // height in virtual pixels), drawn for this frame like DrawScreenText:
    //   ctx.DrawText2D("SCORE: " + std::to_string(score), 310.f, 218.f, 26.f);
    // Without a 2D camera one virtual pixel is one screen pixel.
    void DrawText2D(std::string_view text, float x, float y, float size = 24.f,
                    const math::Vec4& color = math::Vec4{1.f, 1.f, 1.f, 1.f});
    // Width and height of the text in virtual pixels.
    [[nodiscard]] math::Vec2 MeasureText2D(std::string_view text, float size = 24.f);
    // Sprite of an object, default: this one. Frame 0 is the first of the sheet.
    bool SetSpriteFrame(uint32_t frame, EntityID entity = NULL_ENTITY);
    [[nodiscard]] uint32_t GetSpriteFrame(EntityID entity = NULL_ENTITY);
    // Picture or .sprite sheet relative to the asset folder.
    bool SetSpriteImage(std::string_view path, EntityID entity = NULL_ENTITY);
    [[nodiscard]] std::string GetSpriteImage(EntityID entity = NULL_ENTITY);
    bool SetSpriteColor(const math::Vec4& srgb, EntityID entity = NULL_ENTITY);
    bool SetSpriteFlip(bool flipX, bool flipY, EntityID entity = NULL_ENTITY);
    // Sorting layer by name and order within it; higher is in front.
    bool SetSpriteOrder(std::string_view layer, int order, EntityID entity = NULL_ENTITY);
    bool SetSpriteVisible(bool visible, EntityID entity = NULL_ENTITY);
    // Local position in virtual pixels.
    bool SetSpritePosition(const math::Vec2& pixels, EntityID entity = NULL_ENTITY);
    [[nodiscard]] math::Vec2 GetSpritePosition(EntityID entity = NULL_ENTITY);
    // Animation: a clip of the sprite's sheet.
    //   ctx.PlaySpriteAnimation("walk", false);   // every frame while walking
    //   if (ctx.SpriteAnimationEvent("step")) PlaySound(...);
    bool PlaySpriteAnimation(std::string_view clip, bool restart = true, EntityID entity = NULL_ENTITY);
    bool StopSpriteAnimation(EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool IsSpriteAnimationPlaying(EntityID entity = NULL_ENTITY);
    bool SetSpriteAnimationSpeed(float speed, EntityID entity = NULL_ENTITY);
    // An event of the clip, or "end" when a clip without loop finished, in this frame.
    [[nodiscard]] bool SpriteAnimationEvent(std::string_view event, EntityID entity = NULL_ENTITY);
    // 2D collision (component "Collider 2D"), default: this object.
    //   if (ctx.CollisionEntered2D()) ...            // touched anyone this frame
    //   if (ctx.IsTouching2D(coin)) ...              // touches the coin now
    //   if (ctx.SpritePixelsTouch(enemy)) ...        // pixel-exact, without collider
    //   EntityID wall = ctx.Raycast2D(pos, {1, 0}, 64.f);   // ignores this object
    [[nodiscard]] bool SpriteOverlaps(EntityID other, EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool SpritePixelsTouch(EntityID other, EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool CollisionEntered2D(EntityID other = NULL_ENTITY, EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool CollisionExited2D(EntityID other = NULL_ENTITY, EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool IsTouching2D(EntityID other = NULL_ENTITY, EntityID entity = NULL_ENTITY);
    [[nodiscard]] EntityID ColliderAt2D(const math::Vec2& pixels);
    [[nodiscard]] EntityID Raycast2D(const math::Vec2& from, const math::Vec2& direction, float maxPixels,
                                     math::Vec2* hit = nullptr, EntityID ignore = NULL_ENTITY);
    // 2D physics (component "Rigidbody 2D"), pixels per second, y down; default: this object.
    //   ctx.SetVelocity2D({120.f, ctx.GetVelocity2D().y});   // run, keep falling
    //   ctx.AddImpulse2D({0.f, -400.f});                     // jump
    bool SetVelocity2D(const math::Vec2& pixelsPerSecond, EntityID entity = NULL_ENTITY);
    [[nodiscard]] math::Vec2 GetVelocity2D(EntityID entity = NULL_ENTITY);
    bool AddImpulse2D(const math::Vec2& impulse, EntityID entity = NULL_ENTITY);
    bool AddForce2D(const math::Vec2& force, EntityID entity = NULL_ENTITY);
    bool SetGravity2D(const math::Vec2& pixelsPerSecond2);
    // Tilemaps (component "Tilemap"): tile = frame of the tile set, -1 = empty; default: this object.
    //   uint32_t c, r;
    //   if (ctx.TileAt2D(mouse, c, r)) ctx.SetTile2D(c, r, -1);   // dig out
    bool SetTile2D(uint32_t column, uint32_t row, int tile, EntityID map = NULL_ENTITY);
    [[nodiscard]] int GetTile2D(uint32_t column, uint32_t row, EntityID map = NULL_ENTITY);
    bool TileAt2D(const math::Vec2& pixels, uint32_t& column, uint32_t& row, EntityID map = NULL_ENTITY);
    // 9-slice: draw the sprite sliced at this size in pixels; {0, 0} = normal again.
    bool SetSpriteSize2D(const math::Vec2& pixels, EntityID entity = NULL_ENTITY);
    // 2D light (component "Light 2D"): colour 0..1, radius in pixels (0 = keep).
    //   ctx.SetLight2D({1.f, 0.6f, 0.2f}, 1.f + 0.2f * flicker, 120.f);   // torch
    bool SetLight2D(const math::Vec3& color, float intensity, float radiusPixels = 0.f, EntityID entity = NULL_ENTITY);
    bool SetLight2DEnabled(bool enabled, EntityID entity = NULL_ENTITY);
    // Tile tools: rectangle, auto-tile terrain by name ("" clears), solid test.
    //   ctx.PaintTerrain2D(c, r, "Wall");
    bool FillTiles2D(uint32_t column0, uint32_t row0, uint32_t column1, uint32_t row1, int tile, EntityID map = NULL_ENTITY);
    bool PaintTerrain2D(uint32_t column, uint32_t row, const char* terrain, EntityID map = NULL_ENTITY);
    [[nodiscard]] bool IsTileSolid2D(uint32_t column, uint32_t row, EntityID map = NULL_ENTITY);
    // 2D shadows: the light casts them; the object blocks light (shadow caster).
    bool SetLight2DShadows(bool enabled, float strength = 0.85f, EntityID light = NULL_ENTITY);
    bool SetShadowCaster2D(bool enabled, bool selfShadow = false, EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool IsUiShown(EntityID entity = NULL_ENTITY);
    // Chooses a button or text field of the menu, e.g. the name field right after
    // ShowUi, so the player can type at once. Works also before the menu is shown.
    bool FocusUi(std::string_view element, EntityID entity = NULL_ENTITY);

    // ── Animation (Controller) ───────────────────────────────────────────────
    // Wirken auf den Animator (AnimationPlayerComponent) mit Controller (*.animctrl)
    // der Entity. Parameter per Name; FindAnimationParameter liefert den Index fuer
    // die schnellere Index-Variante (z. B. jeden Frame "speed"). Ein Trigger bleibt
    // gesetzt, bis eine Transition ihn verbraucht. Schon in OnStart nutzbar.
    // false / 0 / leer ohne Animator mit Controller oder bei unbekanntem Namen
    // (einmal im Log) bzw. falschem Parametertyp.
    [[nodiscard]] int32_t FindAnimationParameter(std::string_view name, EntityID entity = NULL_ENTITY);
    bool SetAnimationFloat(std::string_view name, float value, EntityID entity = NULL_ENTITY);
    bool SetAnimationInt(std::string_view name, int value, EntityID entity = NULL_ENTITY);
    bool SetAnimationBool(std::string_view name, bool value, EntityID entity = NULL_ENTITY);
    bool SetAnimationTrigger(std::string_view name, EntityID entity = NULL_ENTITY);
    bool ResetAnimationTrigger(std::string_view name, EntityID entity = NULL_ENTITY);
    // Index aus FindAnimationParameter; Bool/Trigger als 0 oder 1.
    bool SetAnimationParameter(int32_t index, float value, EntityID entity = NULL_ENTITY);
    [[nodiscard]] float GetAnimationFloat(std::string_view name, EntityID entity = NULL_ENTITY);
    [[nodiscard]] int   GetAnimationInt(std::string_view name, EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool  GetAnimationBool(std::string_view name, EntityID entity = NULL_ENTITY);
    // Name des aktiven States (beim Ueberblenden: der Ziel-State).
    [[nodiscard]] std::string_view GetAnimationState(EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool IsAnimationState(std::string_view state, EntityID entity = NULL_ENTITY);
    // Zeit im aktiven State, 1 = ein Durchlauf seines Clips.
    [[nodiscard]] float GetAnimationNormalizedTime(EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool IsAnimationInTransition(EntityID entity = NULL_ENTITY);
    // Blendet sofort in den State ueber, ohne Transition (blendSeconds 0 = hart).
    bool CrossFadeAnimation(std::string_view state, float blendSeconds = 0.25f, EntityID entity = NULL_ENTITY);
    // Weight 0..1 of a controller layer by name, for this figure only: how strongly
    // the layer replaces the pose below, or for an additive layer how much of its
    // motion is added. Starts at the controller's value. False (0) without a
    // controller or a layer of that name; the base layer has no weight.
    bool SetAnimationLayerWeight(std::string_view layer, float weight, EntityID entity = NULL_ENTITY);
    [[nodiscard]] float GetAnimationLayerWeight(std::string_view layer, EntityID entity = NULL_ENTITY);

    // ── Root Motion ──────────────────────────────────────────────────────────
    // Fuer jeden Animator (mit oder ohne Controller). Bewegung des Wurzelknochens
    // im letzten Animations-Update, im lokalen Raum des Objekts (Blickrichtung zu
    // Beginn des Schritts, ohne Skalierung). Selbst anwenden z. B. bei
    // ausgeschaltetem "Root Motion anwenden": Translate(position, Space::Self).
    // false ohne Animator oder wenn kein Clip mit Root Motion lief.
    bool GetRootMotionDelta(math::Vec3& position, math::Quat& rotation, EntityID entity = NULL_ENTITY);
    // Schalter "Root Motion anwenden" des Animators; false ohne Animator.
    bool SetRootMotionEnabled(bool enabled, EntityID entity = NULL_ENTITY);
    [[nodiscard]] bool IsRootMotionEnabled(EntityID entity = NULL_ENTITY);

    // ── Aim Constraint ───────────────────────────────────────────────────────
    // `constrained` is the object with the Aim Constraint, or an object above it
    // (then its first constraint below is used); default: this object. False
    // without a constraint.
    // The object to point at; NULL_ENTITY clears the target.
    bool SetAimTarget(EntityID target, EntityID constrained = NULL_ENTITY);
    // A world point to point at, until SetAimTarget is called.
    bool SetAimPoint(const math::Vec3& point, EntityID constrained = NULL_ENTITY);
    // Weight 0..1 against the animated pose.
    bool SetAimWeight(float weight, EntityID constrained = NULL_ENTITY);
    [[nodiscard]] float GetAimWeight(EntityID constrained = NULL_ENTITY);

    // ── Two-Bone IK ──────────────────────────────────────────────────────────
    // `constrained` is the object with the Two-Bone IK (hand, foot), or an object
    // above it (then its first IK below is used); default: this object. False
    // without one. A figure with several IK chains names the object of each.
    // The object to reach; NULL_ENTITY clears the target.
    bool SetIkTarget(EntityID target, EntityID constrained = NULL_ENTITY);
    // A world point to reach (a ray hit on the ground), until SetIkTarget is called.
    bool SetIkPoint(const math::Vec3& point, EntityID constrained = NULL_ENTITY);
    // Weight 0..1 against the animated pose.
    bool SetIkWeight(float weight, EntityID constrained = NULL_ENTITY);
    [[nodiscard]] float GetIkWeight(EntityID constrained = NULL_ENTITY);

    // ── Foot Placement ───────────────────────────────────────────────────────
    // `figure` is the object with the Foot Placement, or an object above it;
    // default: this object. Weight 0..1 against the animated pose: 0 leaves the
    // feet as animated (a figure without a character controller in the air, a
    // roll, a ladder). False without a Foot Placement.
    bool SetFootPlacementWeight(float weight, EntityID figure = NULL_ENTITY);
    [[nodiscard]] float GetFootPlacementWeight(EntityID figure = NULL_ENTITY);

    // ── Transform (lokaler Raum) ─────────────────────────────────────────────
    [[nodiscard]] math::Vec3 GetPosition(EntityID entity = NULL_ENTITY);
    void SetPosition(const math::Vec3& position, EntityID entity = NULL_ENTITY);
    // Space::Local verschiebt entlang der eigenen Achsen (z.B. Forward()).
    void Translate(const math::Vec3& delta, Space space = Space::World, EntityID entity = NULL_ENTITY);

    [[nodiscard]] math::Quat GetRotation(EntityID entity = NULL_ENTITY);
    void SetRotation(const math::Quat& rotation, EntityID entity = NULL_ENTITY);
    void SetRotationEulerDeg(float pitch, float yaw, float roll, EntityID entity = NULL_ENTITY);
    // Dreht relativ zur aktuellen Ausrichtung — um die eigenen Achsen (Local)
    // oder um die Weltachsen (World, z.B. Yaw um die globale Y-Achse).
    void RotateEulerDeg(float pitch, float yaw, float roll,
                        Space space = Space::Local, EntityID entity = NULL_ENTITY);

    [[nodiscard]] math::Vec3 GetScale(EntityID entity = NULL_ENTITY);
    void SetScale(const math::Vec3& scale, EntityID entity = NULL_ENTITY);

    // Richtungsvektoren aus der lokalen Rotation (Forward = -Z).
    [[nodiscard]] math::Vec3 Forward(EntityID entity = NULL_ENTITY);
    [[nodiscard]] math::Vec3 Right(EntityID entity = NULL_ENTITY);
    [[nodiscard]] math::Vec3 Up(EntityID entity = NULL_ENTITY);

    // World position (including the parent chain), current also right after
    // SetPosition/Translate in the same frame (before the TransformSystem update).
    [[nodiscard]] math::Vec3 GetWorldPosition(EntityID entity = NULL_ENTITY);
    // World rotation (including the parent chain), current like GetWorldPosition:
    // e.g. the direction of a muzzle point below a hand bone,
    // ctx.GetWorldRotation(muzzle).Rotate({0, 0, -1}).
    [[nodiscard]] math::Quat GetWorldRotation(EntityID entity = NULL_ENTITY);

    // ── Hierarchy ────────────────────────────────────────────────────────────
    // Hangs the entity below `parent`, e.g. a weapon below the bone object of a
    // hand or below an empty object placed there (both found with FindChild); it
    // then follows the animated bone. NULL_ENTITY as parent makes it a root again.
    // keepWorldTransform: it stays where it is in the world. Otherwise its local
    // position, rotation and scale stay as they are (zero / identity sits exactly
    // on the parent). False if either entity is dead or the parent is the entity
    // itself or one of its descendants.
    bool SetParent(EntityID parent, bool keepWorldTransform = true, EntityID entity = NULL_ENTITY);
    // The parent, NULL_ENTITY for a root.
    [[nodiscard]] EntityID GetParent(EntityID entity = NULL_ENTITY);

    // ── Input────────────────────────────────────────────────────────────────
    [[nodiscard]] bool KeyDown(platform::Key key) const;
    [[nodiscard]] bool KeyHit(platform::Key key) const;
    [[nodiscard]] bool KeyReleased(platform::Key key) const;
    [[nodiscard]] bool MouseButtonDown(platform::MouseButton button) const;
    [[nodiscard]] bool MouseButtonHit(platform::MouseButton button) const;
    [[nodiscard]] math::Vec2 MouseDelta() const;
    [[nodiscard]] float MouseScroll() const;
    // -1 / 0 / +1 aus zwei Tasten, z.B. Axis(Key::S, Key::W).
    [[nodiscard]] float Axis(platform::Key negative, platform::Key positive) const;
    // Projektweit benannte Eingabeaktion (Tastatur oder Gamepad).
    [[nodiscard]] virtual bool ActionDown(std::string_view) const { return false; }
    [[nodiscard]] virtual bool ActionHit(std::string_view) const { return false; }

    // Animation-Controller (null, wenn die Runtime keine Animation anbietet).
    // Steht bewusst am Ende: neue virtuelle Funktionen nur hinten anfuegen.
    [[nodiscard]] virtual IAnimationService* GetAnimation() noexcept { return nullptr; }

    // Worker pool of the engine for short compute jobs, e.g.
    //   if (auto* jobs = ctx.GetJobSystem()) (void)jobs->ParallelFor(count, fn);
    // Null when the runtime has no pool (tests, OnDestroy). Jobs must not touch the
    // World concurrently with the main thread and must be finished before the script
    // returns from the callback that started them (ParallelFor does that by itself).
    [[nodiscard]] virtual jobs::JobSystem* GetJobSystem() noexcept { return nullptr; }

    // Render options (tonemapping, MSAA, AO, BRDF options), e.g.
    //   if (auto* render = ctx.GetRenderSettings())
    //   { auto s = render->Get(); s.msaaSamples = 4u; render->Set(s); }
    // Null when the runtime does not offer them (tests).
    [[nodiscard]] virtual IRenderSettingsService* GetRenderSettings() noexcept { return nullptr; }

    // UI layouts (null, if the runtime has none).
    [[nodiscard]] virtual IUiService* GetUi() noexcept { return nullptr; }

    // See QuitGame.
    virtual void RequestQuit() {}

    // Sprites and 2D cameras (null, if the runtime has no 2D). See Set2DMode.
    [[nodiscard]] virtual ISprite2DService* GetSprites2D() noexcept { return nullptr; }

private:
    [[nodiscard]] EntityID Resolve(EntityID entity) const noexcept
    {
        return entity.IsValid() ? entity : GetEntity();
    }

    TransformComponent* EditTransform(EntityID entity);
    std::vector<EntityID> FilterRoots(const std::vector<EntityID>& entities, bool ignoreSelf);
};

} // namespace engine::script
