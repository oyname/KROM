// =============================================================================
// KROM Engine - examples/snake_2d.cpp
// ²Snake, the giDX2D example (Beispiele/Snake, (c) 2004 Halit Ogul, code and
// graphics of the author) on the Krom:: 2D wrapper (krom2d.h).
//
// giDX2D drew every picture each frame (drawimage). In KROM pictures are
// sprite entities: each screen creates its sprites once and shows or hides
// them; the field has one sprite per cell. The game runs in Krom::Run's frame
// callback as a small state machine instead of blocking loops.
//
// Arrows steer, P pauses, Escape goes back to the menu (in the menu: quits).
// --demo: steers by itself towards the food and ends after 12 seconds.
// =============================================================================
#include "krom2d.h"
#include "ExampleBackend.hpp"
#include "core/Debug.hpp"

#include <algorithm>
#include <cstring>
#include <deque>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

constexpr int kWidth = 600;
constexpr int kHeight = 480;
constexpr int BREITE = 20;
constexpr int HOEHE = 15;
constexpr int KACHEL = 30;
const char* const kScoreFile = "snake_score.dat";

enum class Feld { Leer, Wand, Schlange, Futter };

struct Punkt
{
    int x = 0;
    int y = 0;
    bool operator==(const Punkt& p) const { return x == p.x && y == p.y; }
};

// A picture with its top left as pivot (drawimage(x, y) in giDX2D), green as colour key.
LPSPRITE Picture(const char* file, bool colorKey)
{
    const std::string path = std::string("games/snake/") + file;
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

class Snake
{
public:
    explicit Snake(bool demo) : m_demo(demo) {}

    bool Init()
    {
        m_camera = Krom::Create2DCamera(kWidth, kHeight, Krom::STRETCH_FIT);
        Krom::DefineSortingLayer("Back");
        Krom::DefineSortingLayer("Default");
        Krom::DefineSortingLayer("Front");

        std::ifstream(kScoreFile) >> m_topScore;

        // Menu.
        const LPSPRITE titel = Picture("start.bmp", false);
        const char* items[3][2] = {{"game.bmp", "game_b.bmp"}, {"score.bmp", "score_b.bmp"}, {"exit.bmp", "exit_b.bmp"}};
        if (!titel.IsValid())
            return false;
        m_menu.push_back(Place(titel, 75, 80, "Default"));
        for (int i = 0; i < 3; ++i)
            for (int active = 0; active < 2; ++active)
            {
                const LPSPRITE picture = Picture(items[i][active], false);
                if (!picture.IsValid())
                    return false;
                m_item[i][active] = Place(picture, 245, 250 + i * 50, "Default");
            }

        // Game: background, one sprite per cell, game over on top.
        const LPSPRITE back = Picture("back.bmp", false);
        m_img = Picture("img.bmp", true);
        m_food = Picture("food.bmp", true);
        const LPSPRITE gameover = Picture("gameover.bmp", true);
        if (!back.IsValid() || !m_img.IsValid() || !m_food.IsValid() || !gameover.IsValid())
            return false;
        m_game.push_back(Place(back, 0, 0, "Back"));
        for (int x = 0; x < BREITE; ++x)
            for (int y = 0; y < HOEHE; ++y)
            {
                m_cell[x][y] = Place(m_img, x * KACHEL, y * KACHEL, "Default");
                Krom::SetVisible(m_cell[x][y], false);   // m_shown: empty
            }
        m_gameOver = Place(gameover, 200, 163, "Front");

        ShowMenu();
        if (m_demo)
            StartGame();
        return true;
    }

    void Tick(float dt)
    {
        m_clock += static_cast<unsigned long>(dt * 1000.f + 0.5f);
        switch (m_screen)
        {
        case Screen::Menu: MenuTick(); break;
        case Screen::TopScore: TopScoreTick(); break;
        case Screen::Play: PlayTick(); break;
        case Screen::GameOver: GameOverTick(); break;
        }
        if (m_demo && m_clock > 12000u)
        {
            engine::Debug::Log("snake_2d: demo over, score %d, level %d, length %zu", m_score, m_level, m_schlange.size());
            Krom::Quit();
        }
    }

private:
    enum class Screen { Menu, TopScore, Play, GameOver };
    enum { SPIEL, REKORD, ENDE, EINTRAEGE };

    // --- Screens ---------------------------------------------------------------
    void Show(const std::vector<LPENTITY>& list, bool visible)
    {
        for (LPENTITY e : list)
            Krom::SetVisible(e, visible);
    }

    void ShowMenu()
    {
        m_screen = Screen::Menu;
        Krom::CameraColor(m_camera, 67, 163, 116);
        Show(m_game, false);
        HideCells();
        Krom::SetVisible(m_gameOver, false);
        Show(m_menu, true);
        ShowItems(true);
    }

    void HideCells()
    {
        for (int x = 0; x < BREITE; ++x)
            for (int y = 0; y < HOEHE; ++y)
                if (m_shown[x][y] != Feld::Leer)
                {
                    m_shown[x][y] = Feld::Leer;
                    Krom::SetVisible(m_cell[x][y], false);
                }
    }

    void ShowItems(bool visible)
    {
        for (int i = 0; i < EINTRAEGE; ++i)
        {
            Krom::SetVisible(m_item[i][0], visible && i != m_auswahl);
            Krom::SetVisible(m_item[i][1], visible && i == m_auswahl);
        }
    }

    void ShowTopScore()
    {
        m_screen = Screen::TopScore;
        m_screenStart = m_clock;
        Show(m_menu, false);
        Show(m_game, false);
        HideCells();
        Krom::SetVisible(m_gameOver, false);
        ShowItems(false);
    }

    void Hud(const char* label, int value)
    {
        Krom::Text2D(10.f, 446.f, label, 16.f, 0, 0, 0);
        Krom::Text2D(10.f, 462.f, std::to_string(value).c_str(), 14.f, 0, 0, 0);
    }

    void MenuTick()
    {
        if (Krom::KeyHit(Krom::Key::Up))
            m_auswahl = (m_auswahl + EINTRAEGE - 1) % EINTRAEGE;
        if (Krom::KeyHit(Krom::Key::Down))
            m_auswahl = (m_auswahl + 1) % EINTRAEGE;
        ShowItems(true);
        Hud("SCORE", m_topScore);
        if (Krom::KeyHit(Krom::Key::Escape))
        {
            Krom::Quit();
            return;
        }
        if (!Krom::KeyHit(Krom::Key::Enter))
            return;
        if (m_auswahl == SPIEL)
            StartGame();
        else if (m_auswahl == REKORD)
            ShowTopScore();
        else
            Krom::Quit();
    }

    void TopScoreTick()
    {
        const std::string text = "TOP SCORE: " + std::to_string(m_topScore);
        Krom::Text2D(0.5f * (kWidth - Krom::TextWidth2D(text.c_str(), 22.f)), 206.f, text.c_str(), 22.f, 0, 0, 0);
        if (m_clock - m_screenStart >= 1500u)
            ShowMenu();
    }

    // --- Game (as CGame in giDX2D) --------------------------------------------
    void StartGame()
    {
        m_screen = Screen::Play;
        Show(m_menu, false);
        ShowItems(false);
        Show(m_game, true);
        Reset();
        m_pause = false;
        m_letzterSchritt = m_clock;
        Draw();
    }

    void Reset()
    {
        for (int x = 0; x < BREITE; ++x)
            for (int y = 0; y < HOEHE; ++y)
            {
                const bool rand = x == 0 || y == 0 || x == BREITE - 1 || y == HOEHE - 1;
                m_feld[x][y] = rand ? Feld::Wand : Feld::Leer;
            }
        m_schlange.clear();
        for (int x = 6; x <= 12; ++x)
        {
            m_schlange.push_back({x, 12});
            m_feld[x][12] = Feld::Schlange;
        }
        m_richtung = {1, 0};
        m_neueRichtung = m_richtung;
        m_wachsen = 0;
        m_score = 0;
        SetSpeed();
        SetFood();
    }

    void SetSpeed()
    {
        // Every five bites a level higher and a bit faster.
        m_level = m_score / (5 * 33) + 1;
        m_tempo = static_cast<unsigned long>(std::max(220 - 20 * m_level, 40));
    }

    bool SetFood()
    {
        std::vector<Punkt> frei;
        for (int x = 0; x < BREITE; ++x)
            for (int y = 0; y < HOEHE; ++y)
                if (m_feld[x][y] == Feld::Leer)
                    frei.push_back({x, y});
        if (frei.empty())
            return false;
        std::uniform_int_distribution<size_t> wahl(0, frei.size() - 1);
        m_futter = frei[wahl(m_zufall)];
        m_feld[m_futter.x][m_futter.y] = Feld::Futter;
        return true;
    }

    bool Step()
    {
        m_richtung = m_neueRichtung;
        const Punkt kopf{m_schlange.back().x + m_richtung.x, m_schlange.back().y + m_richtung.y};
        const Feld ziel = m_feld[kopf.x][kopf.y];
        if (ziel == Feld::Wand || ziel == Feld::Schlange)
            return false;
        m_schlange.push_back(kopf);
        m_feld[kopf.x][kopf.y] = Feld::Schlange;
        if (ziel == Feld::Futter)
        {
            m_score += 33;
            m_wachsen += 2;
            SetSpeed();
            if (!SetFood())
                return false;
        }
        if (m_wachsen > 0)
            m_wachsen--;
        else
        {
            const Punkt ende = m_schlange.front();
            m_schlange.pop_front();
            m_feld[ende.x][ende.y] = Feld::Leer;
        }
        return true;
    }

    // The cells show what the field holds; only changes touch the sprites.
    void Draw()
    {
        for (int x = 0; x < BREITE; ++x)
            for (int y = 0; y < HOEHE; ++y)
            {
                const Feld feld = m_feld[x][y];
                if (feld == m_shown[x][y])
                    continue;
                m_shown[x][y] = feld;
                Krom::SetVisible(m_cell[x][y], feld != Feld::Leer);
                if (feld != Feld::Leer)
                    Krom::SetSprite(m_cell[x][y], feld == Feld::Futter ? m_food : m_img);
            }
    }

    void DrawHud()
    {
        Krom::Text2D(10.f, 446.f, "SCORE", 16.f, 0, 0, 0);
        Krom::Text2D(200.f, 446.f, "Level", 16.f, 0, 0, 0);
        Krom::Text2D(10.f, 462.f, std::to_string(m_score).c_str(), 14.f, 0, 0, 0);
        Krom::Text2D(200.f, 462.f, std::to_string(m_level).c_str(), 14.f, 0, 0, 0);
    }

    // --demo: the free neighbour cell closest to the food, never straight back.
    void DemoSteer()
    {
        const Punkt kopf = m_schlange.back();
        const Punkt richtungen[4] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        int best = -1, bestDistance = 1 << 30;
        for (int i = 0; i < 4; ++i)
        {
            const Punkt r = richtungen[i];
            if (r.x == -m_richtung.x && r.y == -m_richtung.y)
                continue;
            const Feld ziel = m_feld[kopf.x + r.x][kopf.y + r.y];
            if (ziel == Feld::Wand || ziel == Feld::Schlange)
                continue;
            const int d = std::abs(kopf.x + r.x - m_futter.x) + std::abs(kopf.y + r.y - m_futter.y);
            if (d < bestDistance)
            {
                bestDistance = d;
                best = i;
            }
        }
        if (best >= 0)
            m_neueRichtung = richtungen[best];
    }

    void PlayTick()
    {
        // Turning back on the spot is not possible.
        if (Krom::KeyHit(Krom::Key::Right) && m_richtung.x == 0) m_neueRichtung = {1, 0};
        if (Krom::KeyHit(Krom::Key::Left) && m_richtung.x == 0) m_neueRichtung = {-1, 0};
        if (Krom::KeyHit(Krom::Key::Up) && m_richtung.y == 0) m_neueRichtung = {0, -1};
        if (Krom::KeyHit(Krom::Key::Down) && m_richtung.y == 0) m_neueRichtung = {0, 1};
        if (Krom::KeyHit(Krom::Key::P))
            m_pause = !m_pause;
        bool ende = Krom::KeyHit(Krom::Key::Escape);

        if (m_pause)
            m_letzterSchritt = m_clock;
        else if (!ende && m_clock - m_letzterSchritt >= m_tempo)
        {
            m_letzterSchritt = m_clock;
            if (m_demo)
                DemoSteer();
            ende = !Step();
        }
        Draw();
        DrawHud();
        if (ende)
        {
            m_screen = Screen::GameOver;
            m_screenStart = m_clock;
            Krom::SetVisible(m_gameOver, true);
        }
    }

    void GameOverTick()
    {
        DrawHud();
        if (m_clock - m_screenStart < 2500u)
            return;
        if (m_demo)
        {
            StartGame();
            return;
        }
        ShowMenu();
        if (m_score > m_topScore)
        {
            m_topScore = m_score;
            std::ofstream(kScoreFile) << m_topScore;
            ShowTopScore();
        }
    }

    bool m_demo = false;
    LPENTITY m_camera = NULL_LPENTITY;
    Screen m_screen = Screen::Menu;
    unsigned long m_clock = 0u;         // milliseconds since the start (timeGetTime)
    unsigned long m_screenStart = 0u;

    std::vector<LPENTITY> m_menu;
    LPENTITY m_item[EINTRAEGE][2]{};
    int m_auswahl = SPIEL;
    int m_topScore = 0;

    std::vector<LPENTITY> m_game;
    LPENTITY m_cell[BREITE][HOEHE]{};
    Feld m_shown[BREITE][HOEHE]{};      // what the cell sprites show now
    LPENTITY m_gameOver = NULL_LPENTITY;
    LPSPRITE m_img = NULL_SPRITE;
    LPSPRITE m_food = NULL_SPRITE;

    Feld m_feld[BREITE][HOEHE]{};
    std::deque<Punkt> m_schlange;       // the head is at the back
    Punkt m_richtung;                   // last step
    Punkt m_neueRichtung;               // wanted by the player
    Punkt m_futter;
    int m_wachsen = 0;
    int m_score = 0;
    int m_level = 1;
    unsigned long m_tempo = 0u;         // milliseconds per step
    unsigned long m_letzterSchritt = 0u;
    bool m_pause = false;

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

    if (!Krom::Graphics(ExampleRenderer(), kWidth * 2, kHeight * 2, "Snake"))
        return 1;
    // The pictures in their own colours: no tonemap curve (as 2D in Godot and Unity).
    Krom::SetTonemapping(engine::renderer::addons::forward::TonemapOperator::None);
    static Snake game(demo);
    if (!game.Init())
    {
        engine::Debug::LogError("snake_2d: the pictures in assets/games/snake are missing");
        return 1;
    }
    return Krom::Run([](float dt) { game.Tick(dt); });
}
