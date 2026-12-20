#pragma once
#include "krom.h"
#include "StressSpin.hpp"

#include <string>
#include <vector>

// Single prefab: original random ECS stress test. Second prefab: staggered
// rows along -Z. Start still for comparable captures. 1/2/3 select animation.
class StressSpawner final : public engine::script::ComponentScript
{
public:
    KROM_PREFAB std::string cubePrefab = "Prefabs/StressCube.prefab";
    KROM_PREFAB std::string secondPrefab = "";
    int variedModels = 0;
    int count = 5000;
    engine::math::Vec3 areaSize{ 120.f, 40.f, 120.f };
    int seed = 1;

    void OnStart(engine::script::IScriptContext& ctx) override;
    void OnUpdate(engine::script::IScriptContext& ctx) override;

private:
    std::vector<engine::EntityID> objects;
    std::vector<stresstest::Spin> spins;
    int varied = 0;
    float spawnMs = 0.f;
    float loopMs = 0.f;
    float statTimer = 0.f;
    int statFrames = 0;
    float shownFps = 0.f;
    float shownFrameMs = 0.f;
};
