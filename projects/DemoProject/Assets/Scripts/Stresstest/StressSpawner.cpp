#include "StressSpawner.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>

namespace {

float MillisecondsSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

} // namespace

void StressSpawner::OnStart(engine::script::IScriptContext& ctx)
{
    const bool paired = !secondPrefab.empty();
    stresstest::g_mode = paired ? stresstest::Stopped : stresstest::PerScript;
    varied = 0;
    objects.clear();
    spins.clear();
    if (cubePrefab.empty() || count <= 0)
        return;

    const auto start = std::chrono::steady_clock::now();
    objects.reserve(static_cast<size_t>(count));
    spins.reserve(static_cast<size_t>(count));

    std::mt19937 rng(static_cast<uint32_t>(seed));
    std::uniform_real_distribution<float> unit(-0.5f, 0.5f);
    std::uniform_real_distribution<float> angle(0.f, 360.f);
    std::uniform_real_distribution<float> size(0.5f, 1.5f);

    const engine::math::Vec3 centre = ctx.GetWorldPosition();
    constexpr int columns = 10;
    constexpr int rowSize = columns * 2;
    const int rows = 1 + (count - 1) / rowSize;
    for (int i = 0; i < count; ++i)
    {
        if (paired)
        {
            const int row = i / rowSize;
            const int column = (i / 2) % columns;
            const bool second = (i % 2) != 0;
            const float depth = static_cast<float>(row) / static_cast<float>(std::max(1, rows - 1));
            const float side = column < columns / 2 ? 1.f : -1.f;
            // Spread the rows into five tiers. Offset the next bank so both
            // exposed and partially occluded surfaces remain in the frustum.
            const float distance = 10.f + depth * areaSize.z;
            const float x = (static_cast<float>(column) + 0.5f + 0.35f * (row % 2) - columns * 0.5f)
                          * (areaSize.x + depth * areaSize.z * 1.65f) / columns;
            const float tier = static_cast<float>(row % 5) * 0.25f;
            const float y = (second ? -1.f : 1.f) * (1.65f + depth * areaSize.y +
                             distance * (0.34f * tier + unit(rng) * 0.035f));
            const engine::math::Vec3 pos{centre.x + x, centre.y + y, centre.z - distance};
            const auto rot = engine::math::Quat::FromEulerDeg(0.f, side * (26.f + unit(rng) * 16.f), 0.f);
            const auto entity = ctx.InstantiatePrefab(second ? secondPrefab : cubePrefab, pos, rot);
            if (!entity.IsValid())
                break;
            objects.push_back(entity);
            spins.push_back(stresstest::SpinFor(entity));

            // Vary the finish in the foreground. Distant rows share their
            // original materials so the renderer can still batch them.
            const float offset = second ? 0.45f : 0.01f;
            const engine::math::Vec2 uv{unit(rng) * offset, unit(rng) * offset};
            if (i < variedModels)
            {
                const auto model = ctx.FindChild("Model", entity);
                if (model.IsValid() && ctx.SetMaterialUV(model, {1.f, 1.f}, uv))
                    ++varied;
            }
            continue;
        }
        const engine::math::Vec3 position{
            centre.x + unit(rng) * areaSize.x,
            centre.y + unit(rng) * areaSize.y,
            centre.z + unit(rng) * areaSize.z};
        const engine::math::Quat rotation =
            engine::math::Quat::FromEulerDeg(angle(rng), angle(rng), angle(rng));
        const float scale = size(rng);

        const engine::EntityID cube = ctx.InstantiatePrefab(cubePrefab, position, rotation, {scale, scale, scale});
        if (!cube.IsValid())
            break;   // prefab missing: the engine has logged it, do not repeat 5000 times
        objects.push_back(cube);
        spins.push_back(stresstest::SpinFor(cube));
    }
    spawnMs = MillisecondsSince(start);
}

void StressSpawner::OnUpdate(engine::script::IScriptContext& ctx)
{
    using Krom::Key;
    if (ctx.KeyHit(Key::Num1)) stresstest::g_mode = stresstest::PerScript;
    if (ctx.KeyHit(Key::Num2)) stresstest::g_mode = stresstest::SingleLoop;
    if (ctx.KeyHit(Key::Num3)) stresstest::g_mode = stresstest::Stopped;

    loopMs = 0.f;
    if (stresstest::g_mode == stresstest::SingleLoop)
    {
        const auto start = std::chrono::steady_clock::now();
        const float dt = ctx.DeltaTime();
        for (size_t i = 0; i < objects.size(); ++i)
        {
            if (auto* transform = ctx.Get<engine::TransformComponent>(objects[i]))
                stresstest::Turn(*transform, spins[i], dt);
        }
        loopMs = MillisecondsSince(start);
    }

    // Real time, averaged over half a second, so the numbers stay readable.
    statTimer += ctx.UnscaledDeltaTime();
    ++statFrames;
    if (statTimer >= 0.5f)
    {
        shownFps = static_cast<float>(statFrames) / statTimer;
        shownFrameMs = 1000.f * statTimer / static_cast<float>(statFrames);
        statTimer = 0.f;
        statFrames = 0;
    }

    if (!secondPrefab.empty())
    {
        char label[180];
        std::snprintf(label, sizeof(label),
                      "%zu Dragon   %zu Car   |   %d UV variants\n1 Scripts    2 Loop    3 Still   [%d]",
                      (objects.size() + 1) / 2, objects.size() / 2, varied, static_cast<int>(stresstest::g_mode) + 1);
        ctx.DrawScreenText(label, 17.f, 113.f, 18.f, {0.f, 0.f, 0.f, 0.95f});
        ctx.DrawScreenText(label, 16.f, 112.f, 18.f);
        return;
    }
    const char* modeName =
        stresstest::g_mode == stresstest::PerScript  ? "1: one script per cube" :
        stresstest::g_mode == stresstest::SingleLoop ? "2: one loop in the spawner" :
                                                       "3: nothing turns";
    char text[320];
    std::snprintf(text, sizeof(text),
                  "Stress test: %zu objects (spawned in %.0f ms)\n"
                  "%.1f fps   %.2f ms per frame\n"
                  "Mode %s\n"
                  "Loop time %.3f ms\n"
                  "Keys 1 / 2 / 3 switch the mode",
                  objects.size(), spawnMs, shownFps, shownFrameMs, modeName, loopMs);
    ctx.DrawScreenText(text, 16.f, 112.f, 22.f);
}
