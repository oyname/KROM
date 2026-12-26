// =============================================================================
// KROM Engine - examples/detriz_2d.cpp
// DetriZ, the giDX2D example (Beispiele/DetriZ, (c) 2004 Halit Ogul, code and
// graphics of the author) on the Krom:: 2D wrapper (krom2d.h).
//
// As in snake_2d.cpp the pictures are sprite entities that are shown and
// hidden; the field, the falling block and the preview have one sprite per
// cell. The game is a state machine in Krom::Run's frame callback.
//
// Left/Right shift (held: repeat), Up or Space turns, Down drops faster,
// P pauses, Escape goes back to the menu (in the menu: quits); Space starts.
// --demo: plays by itself and ends after 12 seconds.
// =============================================================================
#include "krom2d.h"
#include "ExampleBackend.hpp"
#include "core/Debug.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

constexpr int kWidth = 440;
constexpr int kHeight = 480;
constexpr int BREITE = 10;
constexpr int HOEHE = 18;
constexpr int KACHEL = 24;
const char* const kScoreFile = "detriz_score.dat";

constexpr int ARTEN = 7;
constexpr int QUADRAT = 3;                 // does not turn
constexpr unsigned long SCHNELL = 50;      // milliseconds per row with arrow down
constexpr unsigned long REIHEN_PAUSE = 100;  // full rows vanish one after the other
constexpr unsigned long ERSTE_PAUSE = 200;   // left/right held: wait first,
constexpr unsigned long WIEDERHOLEN = 50;    // then go on quickly

using Block = std::array<std::array<bool, 3>, 3>;   // [row][column]

constexpr std::array<Block, ARTEN> STEINE = {{
    {{{0, 1, 0}, {1, 1, 1}, {0, 0, 0}}},
    {{{0, 1, 0}, {0, 1, 0}, {1, 1, 0}}},
    {{{0, 1, 0}, {0, 1, 0}, {0, 1, 0}}},
    {{{1, 1, 0}, {1, 1, 0}, {0, 0, 0}}},
    {{{0, 1, 0}, {0, 1, 0}, {0, 1, 1}}},
    {{{0, 1, 0}, {1, 1, 0}, {1, 0, 0}}},
    {{{1, 0, 0}, {1, 1, 0}, {0, 1, 0}}},
}};

LPSPRITE Picture(const char* file, bool colorKey)
{
    const std::string path = std::string("games/detriz/") + file;
    const LPSPRITE sprite = Krom::LoadSprite(path.c_str());
    if (!sprite.IsValid())
        return sprite;
    Krom::SpritePivot(sprite, 0.f, 0.f);
    if (colorKey)
        Krom::SpriteColorKey(sprite, 0, 255, 0);
    return sprite;
}

LPENTITY Place(LPSPRITE sprite, int x, int y, const char* layer, int order = 0)
{
    const LPENTITY e = Krom::CreateSprite(sprite, static_cast<float>(x), static_cast<float>(y));
    Krom::SpriteOrder(e, layer, order);
    return e;
}

// Nine sprites that show a 3 x 3 block at a place.
struct BlockSprites
{
    std::array<LPENTITY, 9> cells{};
    void Create(LPSPRITE picture)
    {
        for (LPENTITY& e : cells)
        {
            e = Place(picture, 0, 0, "Front");
            Krom::SetVisible(e, false);
        }
    }
    void Show(const Block& block, int x, int y, bool visible)
    {
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
            {
                const LPENTITY e = cells[static_cast<size_t>(i * 3 + j)];
                const bool on = visible && block[static_cast<size_t>(i)][static_cast<size_t>(j)];
                Krom::SetVisible(e, on);
                if (on)
                    Krom::PositionSprite(e, static_cast<float>(x + j * KACHEL), static_cast<float>(y + i * KACHEL));
            }
    }
};

class DetriZ
{
public:
    explicit DetriZ(bool demo) : m_demo(demo) {}

    bool Init()
    {
        m_camera = Krom::Create2DCamera(kWidth, kHeight, Krom::STRETCH_FIT);
        Krom::CameraColor(m_camera, 60, 60, 28);
        Krom::DefineSortingLayer("Back");
        Krom::DefineSortingLayer("Default");
        Krom::DefineSortingLayer("Front");

        std::ifstream(kScoreFile) >> m_topScore;

        const LPSPRITE titel = Picture("menue.bmp", false);
        const LPSPRITE text = Picture("text.bmp", false);
        const LPSPRITE back = Picture("backgr.bmp", false);
        const LPSPRITE backSml = Picture("backsml.bmp", false);
        const LPSPRITE backText = Picture("backtext.bmp", false);
        const LPSPRITE block = Picture("block.bmp", true);
        if (!titel.IsValid() || !text.IsValid() || !back.IsValid() || !backSml.IsValid() || !backText.IsValid() ||
            !block.IsValid())
            return false;

        m_menu.push_back(Place(titel, 25, 10, "Default"));
        m_blink = Place(text, 25, 403, "Default");

        m_game.push_back(Place(back, 20, 20, "Back"));
        m_game.push_back(Place(backSml, 300, 55, "Back"));
        m_game.push_back(Place(backText, 300, 210, "Back"));
        for (int x = 0; x < BREITE; ++x)
            for (int y = 0; y < HOEHE; ++y)
            {
                m_cell[x][y] = Place(block, 24 + x * KACHEL, 24 + y * KACHEL, "Default");
                Krom::SetVisible(m_cell[x][y], false);
            }
        m_falling.Create(block);
        m_preview.Create(block);

        ShowMenu();
        if (m_demo)
            StartGame();
        return true;
    }

    void Tick(float dt)
    {
        m_clock += static_cast<unsigned long>(dt * 1000.f + 0.5f);
        if (m_screen == Screen::Menu)
            MenuTick();
        else
            PlayTick();
        if (m_demo && m_clock > 12000u)
        {
            engine::Debug::Log("detriz_2d: demo over, score %d, level %d, games %d", m_score, m_level, m_games);
            Krom::Quit();
        }
    }

private:
    enum class Screen { Menu, Play };

    // --- Menu (as CMenue) ------------------------------------------------------
    void ShowMenu()
    {
        m_screen = Screen::Menu;
        for (LPENTITY e : m_game)
            Krom::SetVisible(e, false);
        SetField(false);
        m_falling.Show({}, 0, 0, false);
        m_preview.Show({}, 0, 0, false);
        for (LPENTITY e : m_menu)
            Krom::SetVisible(e, true);
    }

    void MenuTick()
    {
        // The text blinks every half second.
        Krom::SetVisible(m_blink, m_clock / 500u % 2u == 0u);
        const std::string score = "- " + std::to_string(m_topScore) + " -";
        Krom::Text2D(0.5f * (kWidth - Krom::TextWidth2D(score.c_str(), 30.f)), 296.f, score.c_str(), 30.f, 252, 252, 124);
        if (Krom::KeyHit(Krom::Key::Escape))
            Krom::Quit();
        else if (Krom::KeyHit(Krom::Key::Space))
            StartGame();
    }

    // --- Game (as CGame) -------------------------------------------------------
    void StartGame()
    {
        m_screen = Screen::Play;
        for (LPENTITY e : m_menu)
            Krom::SetVisible(e, false);
        Krom::SetVisible(m_blink, false);
        for (LPENTITY e : m_game)
            Krom::SetVisible(e, true);
        Reset();
        m_pause = false;
        m_gelandet = false;
        m_letzterFall = m_clock;
        m_wiederholung = 0u;
        ++m_games;
    }

    void Reset()
    {
        for (auto& spalte : m_feld)
            std::fill(std::begin(spalte), std::end(spalte), false);
        m_gameOver = false;
        m_reihen = 0;
        m_score = 0;
        SetSpeed();
        m_naechste = std::uniform_int_distribution<int>(0, ARTEN - 1)(m_zufall);
        NextBlock();
    }

    void SetSpeed()
    {
        m_level = m_score / 500 + 1;
        m_tempo = static_cast<unsigned long>(std::max<int>(520 - 20 * m_level, static_cast<int>(SCHNELL)));
    }

    void NextBlock()
    {
        m_art = m_naechste;
        m_block = STEINE[static_cast<size_t>(m_art)];
        m_naechste = std::uniform_int_distribution<int>(0, ARTEN - 1)(m_zufall);
        m_x = 4;
        m_y = 0;
        // No room left for the new block.
        m_gameOver = !Fits(m_block, m_x, m_y);
        m_demoTarget = -1;
    }

    bool Fits(const Block& block, int x, int y) const
    {
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
            {
                if (!block[static_cast<size_t>(i)][static_cast<size_t>(j)])
                    continue;
                if (x + j < 0 || x + j >= BREITE || y + i >= HOEHE || m_feld[x + j][y + i])
                    return false;
            }
        return true;
    }

    void Shift(int dx)
    {
        if (Fits(m_block, m_x + dx, m_y))
            m_x += dx;
    }

    void Turn()
    {
        if (m_art == QUADRAT)
            return;
        Block gedreht{};
        for (size_t i = 0; i < 3; ++i)
            for (size_t j = 0; j < 3; ++j)
                gedreht[i][j] = m_block[2 - j][i];
        if (Fits(gedreht, m_x, m_y))
            m_block = gedreht;
    }

    void Fall(bool schnell)
    {
        // Extra points when the player speeds the block up.
        if (schnell)
            m_score++;
        if (Fits(m_block, m_x, m_y + 1))
        {
            m_y++;
            return;
        }
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                if (m_block[static_cast<size_t>(i)][static_cast<size_t>(j)])
                    m_feld[m_x + j][m_y + i] = true;
        m_block = {};   // the next block comes when the full rows are gone
    }

    bool ClearRow()
    {
        for (int y = HOEHE - 1; y >= 0; --y)
        {
            bool voll = true;
            for (int x = 0; x < BREITE; ++x)
                voll = voll && m_feld[x][y];
            if (!voll)
                continue;
            // Everything above slides one row down.
            for (auto& spalte : m_feld)
            {
                for (int i = y; i > 0; --i)
                    spalte[i] = spalte[i - 1];
                spalte[0] = false;
            }
            m_reihen++;
            return true;
        }
        return false;
    }

    void AddRows()
    {
        constexpr int PUNKTE[] = {0, 50, 100, 200, 400};
        m_score += PUNKTE[std::min(m_reihen, 4)];
        m_reihen = 0;
        SetSpeed();
    }

    // Only changed cells touch the sprites.
    void SetField(bool visible)
    {
        for (int x = 0; x < BREITE; ++x)
            for (int y = 0; y < HOEHE; ++y)
            {
                const bool on = visible && m_feld[x][y];
                if (on != m_shown[x][y])
                {
                    m_shown[x][y] = on;
                    Krom::SetVisible(m_cell[x][y], on);
                }
            }
    }

    void Draw()
    {
        SetField(true);
        m_falling.Show(m_block, 24 + m_x * KACHEL, 24 + m_y * KACHEL, true);
        m_preview.Show(STEINE[static_cast<size_t>(m_naechste)], 324, 80, true);
        Krom::Text2D(310.f, 218.f, "SCORE:", 26.f, 60, 60, 28);
        Krom::Text2D(310.f, 278.f, "LEVEL:", 26.f, 60, 60, 28);
        Krom::Text2D(310.f, 248.f, std::to_string(m_score).c_str(), 22.f, 60, 60, 28);
        Krom::Text2D(310.f, 308.f, std::to_string(m_level).c_str(), 22.f, 60, 60, 28);
    }

    // --demo: a column and a turn per block, picked once; the lowest landing wins.
    void DemoPlay(bool& links, bool& rechts, bool& hoch)
    {
        if (m_block == Block{})
            return;
        if (m_demoTarget < 0)
        {
            int bestScore = -1000;
            Block probe = m_block;
            for (int turns = 0; turns < 4; ++turns)
            {
                for (int x = -2; x < BREITE; ++x)
                {
                    if (!Fits(probe, x, m_y))
                        continue;
                    int y = m_y;
                    while (Fits(probe, x, y + 1))
                        ++y;
                    const int value = y * 4 - std::abs(x - 4) - turns;
                    if (value > bestScore)
                    {
                        bestScore = value;
                        m_demoTarget = x;
                        m_demoTurns = turns;
                    }
                }
                Block gedreht{};
                for (size_t i = 0; i < 3; ++i)
                    for (size_t j = 0; j < 3; ++j)
                        gedreht[i][j] = probe[2 - j][i];
                probe = gedreht;
            }
        }
        if (m_demoTurns > 0 && m_clock % 100u < 20u)
        {
            hoch = true;
            --m_demoTurns;
        }
        else if (m_demoTurns == 0 && m_demoTarget >= 0)
        {
            links = m_x > m_demoTarget;
            rechts = m_x < m_demoTarget;
        }
    }

    void PlayTick()
    {
        if (m_gameOver || Krom::KeyHit(Krom::Key::Escape))
        {
            if (m_score > m_topScore)
            {
                m_topScore = m_score;
                std::ofstream(kScoreFile) << m_topScore;
            }
            if (m_demo)
                StartGame();
            else
                ShowMenu();
            return;
        }
        Draw();
        if (Krom::KeyHit(Krom::Key::P))
            m_pause = !m_pause;

        // Always asked, so a press during the pause does not act later.
        bool rechts = Krom::KeyHit(Krom::Key::Right);
        bool links = Krom::KeyHit(Krom::Key::Left);
        bool hoch = Krom::KeyHit(Krom::Key::Up);
        const bool leer = Krom::KeyHit(Krom::Key::Space);
        if (m_pause)
        {
            m_letzterFall = m_clock;
            return;
        }
        if (m_gelandet)
        {
            if (m_clock - m_letzterFall < REIHEN_PAUSE)
                return;
            m_letzterFall = m_clock;
            if (!ClearRow())
            {
                AddRows();
                NextBlock();
                m_gelandet = false;
            }
            return;
        }
        if (m_demo)
            DemoPlay(links, rechts, hoch);

        if (rechts || links)
        {
            Shift(rechts ? 1 : -1);
            m_wiederholung = m_clock + ERSTE_PAUSE;
        }
        else if (Krom::KeyDown(Krom::Key::Right) != Krom::KeyDown(Krom::Key::Left) &&
                 static_cast<long>(m_clock - m_wiederholung) >= 0)
        {
            Shift(Krom::KeyDown(Krom::Key::Right) ? 1 : -1);
            m_wiederholung = m_clock + WIEDERHOLEN;
        }
        if (hoch || leer)
            Turn();

        const bool schnell = Krom::KeyDown(Krom::Key::Down) || (m_demo && m_demoTurns == 0 && m_x == m_demoTarget);
        if (m_clock - m_letzterFall >= (schnell ? SCHNELL : m_tempo))
        {
            m_letzterFall = m_clock;
            Fall(schnell);
            m_gelandet = m_block == Block{};
            if (m_gelandet && !ClearRow())
            {
                // No full row, go on at once.
                AddRows();
                NextBlock();
                m_gelandet = false;
            }
        }
    }

    bool m_demo = false;
    int m_demoTarget = -1;
    int m_demoTurns = 0;
    int m_games = 0;
    LPENTITY m_camera = NULL_LPENTITY;
    Screen m_screen = Screen::Menu;
    unsigned long m_clock = 0u;

    std::vector<LPENTITY> m_menu;
    LPENTITY m_blink = NULL_LPENTITY;
    int m_topScore = 0;

    std::vector<LPENTITY> m_game;
    LPENTITY m_cell[BREITE][HOEHE]{};
    bool m_shown[BREITE][HOEHE]{};
    BlockSprites m_falling;
    BlockSprites m_preview;

    bool m_feld[BREITE][HOEHE]{};   // only the blocks that lie
    Block m_block{};                // the falling block
    int m_x = 0;
    int m_y = 0;
    int m_art = 0;
    int m_naechste = 0;
    bool m_gameOver = false;
    bool m_pause = false;
    bool m_gelandet = false;        // clear full rows, then the next block comes
    unsigned long m_letzterFall = 0u;
    unsigned long m_wiederholung = 0u;   // when left/right shifts again

    int m_reihen = 0;               // rows just cleared
    int m_score = 0;
    int m_level = 1;
    unsigned long m_tempo = 0u;     // milliseconds per row

    std::mt19937 m_zufall{std::random_device{}()};
};

} // namespace

int main(int argc, char** argv)
{
    engine::Debug::ResetMinLevelForBuild();
    Krom::SetAssetRoot("assets");
    bool demo = false;
    for (int i = 1; i < argc; ++i)
        demo |= std::strcmp(argv[i], "--demo") == 0;

    if (!Krom::Graphics(ExampleRenderer(), kWidth * 2, kHeight * 2, "DetriZ"))
        return 1;
    // The pictures in their own colours: no tonemap curve (as 2D in Godot and Unity).
    Krom::SetTonemapping(engine::renderer::addons::forward::TonemapOperator::None);
    static DetriZ game(demo);
    if (!game.Init())
    {
        engine::Debug::LogError("detriz_2d: the pictures in assets/games/detriz are missing");
        return 1;
    }
    return Krom::Run([](float dt) { game.Tick(dt); });
}
