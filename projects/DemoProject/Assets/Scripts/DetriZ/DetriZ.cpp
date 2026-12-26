#include "DetriZ.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <string>

namespace {

constexpr int ARTEN = 7;
constexpr int QUADRAT = 3;                    // does not turn
constexpr int KACHEL = 24;                    // pixels of a cell
constexpr int FELD_X = 24, FELD_Y = 24;       // top left of the field
constexpr int VORSCHAU_X = 324, VORSCHAU_Y = 80;
constexpr float PIXEL_PRO_EINHEIT = 100.f;    // pixels per unit of the scene's Camera2D
constexpr unsigned long SCHNELL = 50;         // milliseconds per row with arrow down
constexpr unsigned long REIHEN_PAUSE = 100;   // full rows vanish one after the other
constexpr unsigned long ERSTE_PAUSE = 200;    // left/right held: wait first,
constexpr unsigned long WIEDERHOLEN = 50;     // then go on quickly
const char* const SCORE_DATEI = "detriz_score.dat";

using Block = std::array<std::array<bool, 3>, 3>;

constexpr std::array<Block, ARTEN> STEINE = {{
    {{{0, 1, 0}, {1, 1, 1}, {0, 0, 0}}},
    {{{0, 1, 0}, {0, 1, 0}, {1, 1, 0}}},
    {{{0, 1, 0}, {0, 1, 0}, {0, 1, 0}}},
    {{{1, 1, 0}, {1, 1, 0}, {0, 0, 0}}},
    {{{0, 1, 0}, {0, 1, 0}, {0, 1, 1}}},
    {{{0, 1, 0}, {1, 1, 0}, {1, 0, 0}}},
    {{{1, 0, 0}, {1, 1, 0}, {0, 1, 0}}},
}};

Block Gedreht(const Block& block)
{
    Block gedreht{};
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j)
            gedreht[i][j] = block[2 - j][i];
    return gedreht;
}

// A place in pixels of the 2D camera (y down) as a position of the scene.
engine::math::Vec3 Pixel(int x, int y)
{
    return {static_cast<float>(x) / PIXEL_PRO_EINHEIT, -static_cast<float>(y) / PIXEL_PRO_EINHEIT, 0.f};
}

engine::math::Vec4 Farbe(int r, int g, int b)
{
    return {static_cast<float>(r) / 255.f, static_cast<float>(g) / 255.f, static_cast<float>(b) / 255.f, 1.f};
}

} // namespace

void DetriZ::OnStart(engine::script::IScriptContext& ctx)
{
    m_titel = ctx.FindEntity("Titel");
    m_blinktext = ctx.FindEntity("Blinktext");
    m_spielBilder = {ctx.FindEntity("Hintergrund"), ctx.FindEntity("Vorschaurahmen"), ctx.FindEntity("Punktetafel")};
    m_feldMap = ctx.FindEntity("Feld");
    m_steinMap = ctx.FindEntity("Stein");
    m_vorschauMap = ctx.FindEntity("Vorschau");
    std::ifstream(SCORE_DATEI) >> m_topScore;

    // The maps come out of the scene as they were saved: start empty.
    for (int x = 0; x < kBreite; ++x)
        for (int y = 0; y < kHoehe; ++y)
        {
            ctx.SetTile2D(static_cast<uint32_t>(x), static_cast<uint32_t>(y), -1, m_feldMap);
            m_shown[x][y] = false;
        }
    for (engine::EntityID map : {m_steinMap, m_vorschauMap})
        ctx.FillTiles2D(0u, 0u, 2u, 2u, -1, map);
    m_steinShown = m_vorschauShown = Block{};

    ShowMenu(ctx);
    if (demo)
        StartGame(ctx);
}

void DetriZ::OnUpdate(engine::script::IScriptContext& ctx)
{
    m_clock += static_cast<unsigned long>(ctx.DeltaTime() * 1000.f + 0.5f);
    if (m_screen == Screen::Menu)
        MenuTick(ctx);
    else
        PlayTick(ctx);
}

// --- Menu ------------------------------------------------------------------------

void DetriZ::ShowMenu(engine::script::IScriptContext& ctx)
{
    m_screen = Screen::Menu;
    for (engine::EntityID e : m_spielBilder)
        ctx.SetSpriteVisible(false, e);
    ShowField(ctx, false);
    ShowBlock(ctx, m_steinMap, m_steinShown, {});
    ShowBlock(ctx, m_vorschauMap, m_vorschauShown, {});
    ctx.SetSpriteVisible(true, m_titel);
    ctx.SetSpriteVisible(true, m_blinktext);
}

void DetriZ::MenuTick(engine::script::IScriptContext& ctx)
{
    // The text blinks every half second.
    ctx.SetSpriteVisible(m_clock / 500u % 2u == 0u, m_blinktext);
    const std::string score = "- " + std::to_string(m_topScore) + " -";
    const float breite = ctx.MeasureText2D(score, 30.f).x;
    ctx.DrawText2D(score, 0.5f * (440.f - breite), 296.f, 30.f, Farbe(252, 252, 124));
    if (ctx.KeyHit(Krom::Key::Escape))
        ctx.QuitGame();
    else if (ctx.KeyHit(Krom::Key::Space))
        StartGame(ctx);
}

// --- Game ------------------------------------------------------------------------

void DetriZ::StartGame(engine::script::IScriptContext& ctx)
{
    m_screen = Screen::Play;
    ctx.SetSpriteVisible(false, m_titel);
    ctx.SetSpriteVisible(false, m_blinktext);
    for (engine::EntityID e : m_spielBilder)
        ctx.SetSpriteVisible(true, e);
    Reset();
    m_pause = false;
    m_gelandet = false;
    m_letzterFall = m_clock;
    m_wiederholung = 0u;
}

void DetriZ::SaveTopScore()
{
    if (demo || m_score <= m_topScore)   // the demo plays for nobody's record
        return;
    m_topScore = m_score;
    std::ofstream(SCORE_DATEI) << m_topScore;
}

void DetriZ::Reset()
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

void DetriZ::SetSpeed()
{
    m_level = m_score / 500 + 1;
    m_tempo = static_cast<unsigned long>(std::max<int>(520 - 20 * m_level, static_cast<int>(SCHNELL)));
}

void DetriZ::NextBlock()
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

bool DetriZ::Fits(const Block& block, int x, int y) const
{
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
        {
            if (!block[static_cast<size_t>(i)][static_cast<size_t>(j)])
                continue;
            if (x + j < 0 || x + j >= kBreite || y + i >= kHoehe || m_feld[x + j][y + i])
                return false;
        }
    return true;
}

void DetriZ::Shift(int dx)
{
    if (Fits(m_block, m_x + dx, m_y))
        m_x += dx;
}

void DetriZ::Turn()
{
    if (m_art == QUADRAT)
        return;
    const Block gedreht = Gedreht(m_block);
    if (Fits(gedreht, m_x, m_y))
        m_block = gedreht;
}

void DetriZ::Fall(bool schnell)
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

bool DetriZ::ClearRow()
{
    for (int y = kHoehe - 1; y >= 0; --y)
    {
        bool voll = true;
        for (int x = 0; x < kBreite; ++x)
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

void DetriZ::AddRows()
{
    constexpr int PUNKTE[] = {0, 50, 100, 200, 400};
    m_score += PUNKTE[std::min(m_reihen, 4)];
    m_reihen = 0;
    SetSpeed();
}

// --- Drawing ---------------------------------------------------------------------

void DetriZ::ShowField(engine::script::IScriptContext& ctx, bool visible)
{
    for (int x = 0; x < kBreite; ++x)
        for (int y = 0; y < kHoehe; ++y)
        {
            const bool on = visible && m_feld[x][y];
            if (on == m_shown[x][y])
                continue;
            m_shown[x][y] = on;
            ctx.SetTile2D(static_cast<uint32_t>(x), static_cast<uint32_t>(y), on ? 0 : -1, m_feldMap);
        }
}

void DetriZ::ShowBlock(engine::script::IScriptContext& ctx, engine::EntityID map, Block& shown, const Block& block)
{
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j)
            if (shown[i][j] != block[i][j])
            {
                shown[i][j] = block[i][j];
                ctx.SetTile2D(static_cast<uint32_t>(j), static_cast<uint32_t>(i), block[i][j] ? 0 : -1, map);
            }
}

void DetriZ::Draw(engine::script::IScriptContext& ctx)
{
    ShowField(ctx, true);
    ShowBlock(ctx, m_steinMap, m_steinShown, m_block);
    if (m_x != m_steinX || m_y != m_steinY)
    {
        m_steinX = m_x;
        m_steinY = m_y;
        ctx.SetPosition(Pixel(FELD_X + m_x * KACHEL, FELD_Y + m_y * KACHEL), m_steinMap);
    }
    ShowBlock(ctx, m_vorschauMap, m_vorschauShown, STEINE[static_cast<size_t>(m_naechste)]);
    const engine::math::Vec4 dunkel = Farbe(60, 60, 28);
    ctx.DrawText2D("SCORE:", 310.f, 218.f, 26.f, dunkel);
    ctx.DrawText2D("LEVEL:", 310.f, 278.f, 26.f, dunkel);
    ctx.DrawText2D(std::to_string(m_score), 310.f, 248.f, 22.f, dunkel);
    ctx.DrawText2D(std::to_string(m_level), 310.f, 308.f, 22.f, dunkel);
    if (m_pause)
        ctx.DrawText2D("PAUSE", 310.f, 340.f, 26.f, dunkel);
}

// demo: a column and a turn per block, picked once; the lowest landing wins.
void DetriZ::DemoPlay(bool& links, bool& rechts, bool& hoch)
{
    if (m_block == Block{})
        return;
    if (m_demoTarget < 0)
    {
        int bestScore = -1000;
        Block probe = m_block;
        for (int turns = 0; turns < 4; ++turns)
        {
            for (int x = -2; x < kBreite; ++x)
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
            probe = Gedreht(probe);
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

void DetriZ::PlayTick(engine::script::IScriptContext& ctx)
{
    if (m_gameOver || ctx.KeyHit(Krom::Key::Escape))
    {
        SaveTopScore();
        if (demo)
            StartGame(ctx);
        else
            ShowMenu(ctx);
        return;
    }
    Draw(ctx);
    if (ctx.KeyHit(Krom::Key::P))
        m_pause = !m_pause;

    // Always asked, so a press during the pause does not act later.
    bool rechts = ctx.KeyHit(Krom::Key::Right);
    bool links = ctx.KeyHit(Krom::Key::Left);
    bool hoch = ctx.KeyHit(Krom::Key::Up);
    const bool leer = ctx.KeyHit(Krom::Key::Space);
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
    if (demo)
        DemoPlay(links, rechts, hoch);

    if (rechts || links)
    {
        Shift(rechts ? 1 : -1);
        m_wiederholung = m_clock + ERSTE_PAUSE;
    }
    else if (ctx.KeyDown(Krom::Key::Right) != ctx.KeyDown(Krom::Key::Left) &&
             static_cast<long>(m_clock - m_wiederholung) >= 0)
    {
        Shift(ctx.KeyDown(Krom::Key::Right) ? 1 : -1);
        m_wiederholung = m_clock + WIEDERHOLEN;
    }
    if (hoch || leer)
        Turn();

    const bool schnell = ctx.KeyDown(Krom::Key::Down) || (demo && m_demoTurns == 0 && m_x == m_demoTarget);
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
