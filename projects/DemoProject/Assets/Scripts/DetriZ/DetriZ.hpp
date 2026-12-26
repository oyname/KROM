#pragma once
#include "krom.h"

#include <array>
#include <random>

// DetriZ, the giDX2D example (c) 2004 Halit Ogul, as a scene of the editor: the
// pictures and the playing field are objects of the scene "DetriZ" (sprites and
// tilemaps), this script is the game. It sits at the object "Spiel" and finds the
// others by name:
//   Titel, Blinktext                     the menu
//   Hintergrund, Vorschaurahmen, Punktetafel   the pictures of the game
//   Feld (10 x 18), Stein (3 x 3), Vorschau (3 x 3)   tilemaps with block.sprite
//
// Left/Right shift (held: repeat), Up or Space turns, Down drops faster,
// P pauses, Escape goes back to the menu (in the menu: ends Play); Space starts.
class DetriZ final : public engine::script::ComponentScript
{
public:
    // The game plays by itself (to watch it, or to test the scene).
    bool demo = false;

    void OnStart(engine::script::IScriptContext& ctx) override;
    void OnUpdate(engine::script::IScriptContext& ctx) override;

private:
    static constexpr int kBreite = 10;
    static constexpr int kHoehe = 18;
    using Block = std::array<std::array<bool, 3>, 3>;   // [row][column]

    enum class Screen { Menu, Play };

    void ShowMenu(engine::script::IScriptContext& ctx);
    void MenuTick(engine::script::IScriptContext& ctx);
    void StartGame(engine::script::IScriptContext& ctx);
    void PlayTick(engine::script::IScriptContext& ctx);
    void SaveTopScore();

    void Reset();
    void SetSpeed();
    void NextBlock();
    [[nodiscard]] bool Fits(const Block& block, int x, int y) const;
    void Shift(int dx);
    void Turn();
    void Fall(bool schnell);
    bool ClearRow();
    void AddRows();
    void DemoPlay(bool& links, bool& rechts, bool& hoch);

    // Drawing: the field and the two 3 x 3 maps; only changed cells are written.
    void ShowField(engine::script::IScriptContext& ctx, bool visible);
    void ShowBlock(engine::script::IScriptContext& ctx, engine::EntityID map, Block& shown, const Block& block);
    void Draw(engine::script::IScriptContext& ctx);

    engine::EntityID m_titel{}, m_blinktext{};
    std::array<engine::EntityID, 3> m_spielBilder{};
    engine::EntityID m_feldMap{}, m_steinMap{}, m_vorschauMap{};

    Screen m_screen = Screen::Menu;
    unsigned long m_clock = 0u;   // milliseconds of play
    int m_topScore = 0;

    bool m_feld[kBreite][kHoehe]{};    // the blocks that lie
    bool m_shown[kBreite][kHoehe]{};   // what the map "Feld" shows
    Block m_steinShown{};
    Block m_vorschauShown{};
    int m_steinX = -1000, m_steinY = -1000;

    Block m_block{};   // the falling block
    int m_x = 0;
    int m_y = 0;
    int m_art = 0;
    int m_naechste = 0;
    bool m_gameOver = false;
    bool m_pause = false;
    bool m_gelandet = false;   // clear full rows, then the next block comes
    unsigned long m_letzterFall = 0u;
    unsigned long m_wiederholung = 0u;   // when left/right shifts again

    int m_reihen = 0;   // rows just cleared
    int m_score = 0;
    int m_level = 1;
    unsigned long m_tempo = 0u;   // milliseconds per row

    int m_demoTarget = -1;
    int m_demoTurns = 0;
    std::mt19937 m_zufall{std::random_device{}()};
};
