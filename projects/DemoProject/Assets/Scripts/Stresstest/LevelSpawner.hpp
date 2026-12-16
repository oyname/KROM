#pragma once
#include "krom.h"

#include <string>
#include <vector>

// A test level closer to a real game than StressSpawner: a city grid of
// `blocks` x `blocks` blocks, each with four buildings of random height, four
// pillars at its corners (street lamps) and a ground plate, all static, plus
// `movers` cars driving along the streets, moved by this one script (as a
// traffic system would). Shows the frame time on screen.
// With buildStatic = false only the cars are spawned: the Stadt scene stores
// the buildings as placed objects, like a level built in the editor.
class LevelSpawner final : public engine::script::ComponentScript
{
public:
    KROM_PREFAB std::string buildingPrefab = "Prefabs/cubue2.prefab";
    KROM_PREFAB std::string pillarPrefab = "Prefabs/saeule.prefab";
    KROM_PREFAB std::string groundPrefab = "Prefabs/plate.prefab";
    KROM_PREFAB std::string moverPrefab = "Prefabs/car.prefab";
    int blocks = 24;
    float blockSize = 24.f;   // street to street (m)
    int movers = 80;
    int seed = 1;
    bool buildStatic = true;

    void OnStart(engine::script::IScriptContext& ctx) override;
    void OnUpdate(engine::script::IScriptContext& ctx) override;

private:
    struct Mover
    {
        engine::EntityID entity;
        bool alongX = false;
        float lane = 0.f;     // fixed coordinate across the street
        float at = 0.f;       // position along the street
        float speed = 0.f;    // m/s, sign = direction
    };
    std::vector<Mover> cars;
    size_t staticCount = 0u;
    float spawnMs = 0.f;
    float statTimer = 0.f;
    int statFrames = 0;
    float shownFps = 0.f;
    float shownFrameMs = 0.f;
};
