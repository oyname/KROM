#include "LevelSpawner.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>

namespace {

float MillisecondsSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// Sizes of the prefab meshes (their bounds): cubue2 is a cube of 0.8 m, the
// plate 10 x 1 x 10 m, the car about 2.4 x 1.4 x 4.8 m at scale 0.4 with its
// bottom 0.62 m below its origin.
constexpr float kCubeSize = 0.8f;
constexpr float kPlateSize = 10.f;
constexpr float kPlateHeight = 1.f;
constexpr float kCarScale = 0.4f;
constexpr float kCarLift = 0.62f;
constexpr float kStreet = 8.f;   // width of the streets between the blocks

} // namespace

void LevelSpawner::OnStart(engine::script::IScriptContext& ctx)
{
    using engine::math::Quat;
    using engine::math::Vec3;
    cars.clear();
    staticCount = 0u;
    if (blocks <= 0 || blockSize <= kStreet)
        return;

    const auto start = std::chrono::steady_clock::now();
    std::mt19937 rng(static_cast<uint32_t>(seed));
    std::uniform_real_distribution<float> unit(0.f, 1.f);
    const Vec3 centre = ctx.GetWorldPosition();
    const float half = 0.5f * static_cast<float>(blocks) * blockSize;
    const float inner = blockSize - kStreet;   // built part of a block
    const float footprint = 0.5f * inner - 1.f;
    const auto spawn = [&](const std::string& prefab, const Vec3& p, const Quat& r, const Vec3& s)
    {
        const engine::EntityID e = ctx.InstantiatePrefab(prefab, centre + p, r, s);
        return e;
    };

    for (int bz = 0; buildStatic && bz < blocks; ++bz)
        for (int bx = 0; bx < blocks; ++bx)
        {
            const float cx = (static_cast<float>(bx) + 0.5f) * blockSize - half;
            const float cz = (static_cast<float>(bz) + 0.5f) * blockSize - half;
            // Ground: a plate covering the block and half the streets around it.
            const float plate = blockSize / kPlateSize;
            if (spawn(groundPrefab, {cx, -0.1f, cz}, Quat::Identity(), {plate, 0.2f / kPlateHeight, plate}).IsValid())
                ++staticCount;
            for (int k = 0; k < 4; ++k)
            {
                const float ox = (k & 1) ? 0.25f * inner : -0.25f * inner;
                const float oz = (k & 2) ? 0.25f * inner : -0.25f * inner;
                // Mostly low houses, now and then a tower.
                const float u = unit(rng);
                const float height = 6.f + u * u * u * 54.f;
                const float s = footprint / kCubeSize;
                if (spawn(buildingPrefab, {cx + ox, 0.5f * height, cz + oz}, Quat::Identity(), {s, height / kCubeSize, s}).IsValid())
                    ++staticCount;
                const float px = (k & 1) ? 0.5f * inner + 1.f : -0.5f * inner - 1.f;
                const float pz = (k & 2) ? 0.5f * inner + 1.f : -0.5f * inner - 1.f;
                if (spawn(pillarPrefab, {cx + px, 0.f, cz + pz}, Quat::Identity(), {0.4f, 1.f, 0.4f}).IsValid())
                    ++staticCount;
            }
        }

    // Cars: on the streets between the blocks, half along x, half along z, one lane
    // per direction.
    std::uniform_int_distribution<int> street(0, blocks);
    cars.reserve(static_cast<size_t>(movers));
    for (int i = 0; i < movers; ++i)
    {
        Mover m;
        m.alongX = (i & 1) != 0;
        const bool forward = unit(rng) < 0.5f;
        m.lane = static_cast<float>(street(rng)) * blockSize - half + (forward ? 2.f : -2.f);
        m.at = (unit(rng) * 2.f - 1.f) * half;
        m.speed = (8.f + unit(rng) * 8.f) * (forward ? 1.f : -1.f);
        const float yaw = (m.alongX ? 90.f : 0.f) + (forward ? 0.f : 180.f);
        const Vec3 p = m.alongX ? Vec3{m.at, kCarLift, m.lane} : Vec3{m.lane, kCarLift, m.at};
        m.entity = spawn(moverPrefab, p, Quat::FromEulerDeg(0.f, yaw, 0.f), {kCarScale, kCarScale, kCarScale});
        if (m.entity.IsValid())
            cars.push_back(m);
    }
    spawnMs = MillisecondsSince(start);
}

void LevelSpawner::OnUpdate(engine::script::IScriptContext& ctx)
{
    const float dt = ctx.DeltaTime();
    const float half = 0.5f * static_cast<float>(blocks) * blockSize;
    const engine::math::Vec3 centre = ctx.GetWorldPosition();
    for (Mover& m : cars)
    {
        m.at += m.speed * dt;
        if (m.at > half) m.at -= 2.f * half;
        if (m.at < -half) m.at += 2.f * half;
        if (auto* transform = ctx.Get<engine::TransformComponent>(m.entity))
        {
            transform->localPosition = centre + (m.alongX ? engine::math::Vec3{m.at, kCarLift, m.lane}
                                                          : engine::math::Vec3{m.lane, kCarLift, m.at});
            transform->dirty = true;
            ++transform->localVersion;
        }
    }

    statTimer += ctx.UnscaledDeltaTime();
    ++statFrames;
    if (statTimer >= 0.5f)
    {
        shownFps = static_cast<float>(statFrames) / statTimer;
        shownFrameMs = 1000.f * statTimer / static_cast<float>(statFrames);
        statTimer = 0.f;
        statFrames = 0;
    }
    char text[256];
    std::snprintf(text, sizeof(text),
                  "Test level: %zu spawned static objects, %zu cars (spawned in %.0f ms)\n"
                  "%.1f fps   %.2f ms per frame",
                  staticCount, cars.size(), spawnMs, shownFps, shownFrameMs);
    ctx.DrawScreenText(text, 16.f, 16.f, 22.f);
}
